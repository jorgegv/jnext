// The emulator's side of the +3 floppy interface (GH #657): the three ports' gate, the motor latch,
// the bus-on CPU speed and the disks the frontends put in. The controller and drives are
// src/peripheral/plus3_floppy.*.

#include "core/emulator.h"
#include "peripheral/plus3_floppy.h"

#include "core/log.h"
#include "core/program_archive.h"
#include "core/sha256.h"
#include "save/jns_container.h"
#include "save/zip_archive.h"

#include "third_party/nlohmann-json/nlohmann/json.hpp"

#include <charconv>
#include <filesystem>

namespace {

constexpr const char* kFdcMember = "state/fdc.json";

std::string hex_of(const uint8_t* p, std::size_t n)
{
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string s;
    s.reserve(2 * n);
    for (std::size_t i = 0; i < n; ++i) {
        s += kDigits[p[i] >> 4];
        s += kDigits[p[i] & 15];
    }
    return s;
}

// False unless `j[key]` is a string of exactly N bytes in lower-case hex.
template <std::size_t N>
bool hex_member(const nlohmann::json& j, const char* key, std::array<uint8_t, N>& out)
{
    if (!j.contains(key) || !j.at(key).is_string()) return false;
    const std::string& s = j.at(key).get_ref<const std::string&>();
    if (s.size() != 2 * N) return false;
    for (std::size_t i = 0; i < N; ++i) {
        const auto r = std::from_chars(s.data() + 2 * i, s.data() + 2 * i + 2, out[i], 16);
        if (r.ec != std::errc{} || r.ptr != s.data() + 2 * i + 2) return false;
    }
    return true;
}

}  // namespace

// zxnext.vhd:1693-1695 strobe on nr_81_expbus_fdc; zxnext_top_issue5.vhd:2152-2154 hold the three
// pins inactive while the bus is off. The RESET pin held by NR 0x02 bit 7 (top5:882) keeps the chip
// in reset, so nothing reaches it (our choice of what a held chip answers: nothing).
bool Emulator::floppy_bus_live_() const
{
    return floppy_ && (nr_81_ & 0x08) != 0 && nmi_source_.expbus_eff_en() && !nr_02_bus_reset_;
}

// The drive side of the strobe: A12 picks the status (0x2FFD) or data (0x3FFD) register, as the +3
// wires it. With NR 0x80 bit 5 the CPU reads 0xFF (zxnext.vhd:1872-1877), but the strobe happens,
// so the controller loses the byte.
uint8_t Emulator::floppy_port_read_(uint16_t port)
{
    if (!floppy_bus_live_()) return 0xFF;
    const uint64_t t = floppy_now_();
    const uint8_t v = (port & 0x1000) ? floppy_->read_data(t) : floppy_->read_status(t);
    return (nextreg_.cached(0x80) & 0x20) ? 0xFF : v;
}

void Emulator::floppy_port_write_(uint8_t v)
{
    if (floppy_bus_live_()) floppy_->write_data(v, floppy_now_());
}

// port_1ffd_mtr_n reaches the drive only while the bus is on (top5:2152).
void Emulator::update_floppy_motor_()
{
    if (floppy_) floppy_->set_motor(port_1ffd_motor_ && nmi_source_.expbus_eff_en(), floppy_now_());
}

CpuSpeed Emulator::expbus_cpu_speed_(uint8_t nr07, bool bus_on)
{
    // zxnext.vhd:5816-5820: cpu_speed = expbus_speed while expbus_en, and nr_81_expbus_speed is
    // hard-wired "00" (:5496). NR 0x07 keeps its value and takes effect again when the bus is off.
    return bus_on ? CpuSpeed::MHZ_3_5 : static_cast<CpuSpeed>(nr07 & 0x03);
}

// ── The disks ──────────────────────────────────────────────────────────────

bool Emulator::floppy_insert_at_(int d, const std::string& path, bool read_only, uint64_t master,
                                 std::string& why)
{
    why.clear();
    if (!floppy_) { why = "the +3 floppy interface is not attached"; return false; }
    if (d < 0 || d >= Plus3Floppy::kDrives) { why = "no such drive"; return false; }
    if (floppy_->holds_file(1 - d, path)) { why = "that file is in the other drive"; return false; }
    std::vector<uint8_t> bytes;
    if (!Plus3Floppy::read_image_file(path, bytes, why)) return false;

    FloppyMedium m;
    std::error_code ec;
    const auto abs = std::filesystem::absolute(std::filesystem::u8path(path), ec);
    m.path = ec ? path : abs.u8string();
    m.sha256 = sdcard::sha256_hex(bytes);
    m.read_only = read_only;
    program_archive::extracted_from(path, m.archive, m.member);   // a disk from a .zip
    std::vector<std::string> notes;
    if (!floppy_->insert_image(d, bytes, m, master, why, notes)) return false;
    for (const std::string& n : notes)
        Log::emulator()->warn("floppy {}: '{}': {}", d ? 'B' : 'A', m.path, n);
    Log::emulator()->info("floppy {}: inserted '{}'{}", d ? 'B' : 'A', m.path,
                          read_only ? " (write protected)" : "");
    return true;
}

bool Emulator::floppy_insert(int d, const std::string& path, bool read_only, std::string& why)
{
    if (!floppy_insert_at_(d, path, read_only, floppy_now_(), why)) return false;
    if (rewind_buffer_) rewind_buffer_->clear();   // the disks are not rewound
    return true;
}

void Emulator::floppy_eject(int d)
{
    if (!floppy_ || d < 0 || d >= Plus3Floppy::kDrives) return;
    floppy_->eject(d, floppy_now_());
    if (rewind_buffer_) rewind_buffer_->clear();
}

void Emulator::floppy_set_write_protect(int d, bool on)
{
    if (floppy_ && d >= 0 && d < Plus3Floppy::kDrives) floppy_->set_write_protect(d, on);
}

bool Emulator::floppy_file_changed(int d) const
{
    if (!floppy_ || d < 0 || d >= Plus3Floppy::kDrives || !floppy_->present(d)) return false;
    const FloppyMedium& m = floppy_->medium(d);
    if (m.path.empty() || !m.archive.empty()) return false;
    std::error_code ec;
    // A file that has gone is written again: there is nothing of anybody's to overwrite.
    if (!std::filesystem::exists(std::filesystem::u8path(m.path), ec) && !ec) return false;
    std::vector<uint8_t> bytes;
    std::string why;
    return !Plus3Floppy::read_image_file(m.path, bytes, why) || sdcard::sha256_hex(bytes) != m.sha256;
}

bool Emulator::floppy_save_impl_(int d, const std::string* path, std::string& why)
{
    why.clear();
    if (!floppy_ || d < 0 || d >= Plus3Floppy::kDrives) { why = "no such drive"; return false; }
    // Save writes back only over the bytes that were read (or last written); Save As names its
    // file itself.
    if (!path && floppy_file_changed(d)) {
        why = "'" + floppy_->medium(d).path +
              "' is not the file that was read any more (use Save As)";
        return false;
    }
    std::string note;
    std::vector<uint8_t> written;
    const bool ok = path ? floppy_->save_as(d, *path, why, &note, &written)
                         : floppy_->save(d, why, &note, &written);
    if (!ok) return false;
    floppy_->set_sha256(d, sdcard::sha256_hex(written));
    if (!note.empty()) Log::emulator()->warn("floppy {}: {}", d ? 'B' : 'A', note);
    Log::emulator()->info("floppy {}: saved '{}'", d ? 'B' : 'A', floppy_->medium(d).path);
    return true;
}

bool Emulator::floppy_save(int d, std::string& why) { return floppy_save_impl_(d, nullptr, why); }

bool Emulator::floppy_save_as(int d, const std::string& path, std::string& why)
{
    return floppy_save_impl_(d, &path, why);
}

bool Emulator::load_dsk(const std::string& path)
{
    if (!floppy_) {
        Log::emulator()->error(
            "'{}' is a +3 floppy disk image, and no +3 floppy interface is attached: it needs the "
            "KS3 board and the interface (--board issue5 --floppy, or Preferences > Startup)",
            path);
        return false;
    }
    std::string why;
    if (!floppy_insert(0, path, config_.floppy_readonly[0], why)) {
        Log::emulator()->error("load: '{}': {}", path, why);
        return false;
    }
    // The +3 menu's first entry, "Loader", boots drive A: press ENTER there, as for a tape.
    if (config_.type == MachineType::ZX_PLUS3)
        phantom_typist_.arm(config_.type, /*needs_code=*/false);
    return true;
}

void Emulator::floppy_release() { config_.floppy_attached = false; }

std::unique_ptr<Plus3Floppy> Emulator::take_floppy()
{
    if (floppy_) {
        floppy_->set_motor(false, clock_.get());
        floppy_->rebase(clock_.get(), 0);   // the new machine's clock starts at 0
        floppy_->reset(0);
    }
    return std::move(floppy_);
}

// A hard init: host state (the drives and their disks) stays, the chip is reset and the clock it
// is timed by restarts.
void Emulator::init_floppy_(const EmulatorConfig& cfg, uint64_t old_clock)
{
    if (!cfg.floppy_attached || cfg.board != Board::Issue5) {
        if (floppy_) {
            for (int d = 0; d < Plus3Floppy::kDrives; ++d) floppy_->eject(d, old_clock);
        }
        floppy_.reset();
        return;
    }
    if (floppy_) {
        floppy_->set_motor(false, old_clock);
        floppy_->rebase(old_clock, clock_.get());
        floppy_->reset(clock_.get());
        return;
    }
    floppy_ = std::make_unique<Plus3Floppy>();
    for (int d = 0; d < Plus3Floppy::kDrives; ++d) {
        if (cfg.floppy_disk[d].empty()) continue;
        std::string why;
        if (!floppy_insert_at_(d, cfg.floppy_disk[d], cfg.floppy_readonly[d], clock_.get(), why))
            Log::emulator()->warn("floppy {}: '{}' was not inserted: {}", d ? 'B' : 'A',
                                  cfg.floppy_disk[d], why);
    }
}

// state/fdc.json: the chip and the drive mechanics, with the master cycle they were taken at; and
// the contents of every disk that no file holds as it is now.
bool Emulator::save_jns_floppy_(jnext::jns::SnapshotWriter& w, std::string& why)
{
    nlohmann::json j;
    j["now"] = std::to_string(clock_.get());
    j["nr81_fdc"] = (nr_81_ & 0x08) != 0;
    const auto c = floppy_->controller_state();
    j["controller"] = hex_of(c.data(), c.size());
    for (int d = 0; d < Plus3Floppy::kDrives; ++d) {
        const auto s = floppy_->drive_state(d);
        j[d == 0 ? "drive_a" : "drive_b"] = hex_of(s.data(), s.size());
    }
    if (!w.add_subsystem("fdc", j.dump(2) + "\n", why)) return false;
    for (int d = 0; d < Plus3Floppy::kDrives; ++d) {
        if (!floppy_->present(d) || (!floppy_->modified(d) && !floppy_->medium(d).path.empty()))
            continue;
        const std::vector<uint8_t> bytes = floppy_->disk(d)->save_state();
        if (!w.add_blob(d == 0 ? "mem/floppy_a.bin" : "mem/floppy_b.bin", bytes.data(), bytes.size(),
                        why))
            return false;
    }
    return true;
}

// The file's machine wins, as for the RAM: a snapshot taken with the interface attaches it on an
// issue 5 board. Every problem is a warning; the disk or the chip concerned is then left empty or
// reset, never half restored.
void Emulator::load_jns_floppy_(const jnext::zip::Reader& zip, const jnext::jns::Manifest& m,
                                uint64_t old_clock, jnext::JnsLoadReport& report)
{
    auto warn = [&report](const std::string& what) { report.warnings.push_back(what); };
    const bool saved = zip.has(kFdcMember);
    if (saved && !floppy_) {
        if (config_.board != Board::Issue5) {
            warn("the snapshot was taken with the +3 floppy interface, which needs the KS3 board "
                 "(--board issue5); it was not restored");
            return;
        }
        floppy_ = std::make_unique<Plus3Floppy>();
        config_.floppy_attached = true;
    }
    if (!floppy_) return;
    const uint64_t now = clock_.get();
    // The restore moved the machine's clock under the chip and the drives.
    floppy_->set_motor(false, old_clock);
    floppy_->rebase(old_clock, now);
    auto fresh_chip = [this, now] {
        floppy_->set_motor(false, now);
        floppy_->reset(now);
    };
    if (!saved) {   // an older file, or one taken without the interface
        fresh_chip();
        update_floppy_motor_();
        return;
    }

    // The disks first: a drive's state is that of a drive with its disk in.
    for (int d = 0; d < Plus3Floppy::kDrives; ++d) {
        const char letter = d == 0 ? 'A' : 'B';
        const jnext::jns::FloppyInfo& f = m.floppy[d];
        floppy_->eject(d, now);
        if (!f.present) continue;
        FloppyMedium medium;
        medium.path      = f.path;
        medium.archive   = f.archive;
        medium.member    = f.member;
        medium.sha256    = f.sha256;
        medium.read_only = f.write_protected;
        const std::string blob = d == 0 ? "mem/floppy_a.bin" : "mem/floppy_b.bin";
        std::string why;
        if (zip.has(blob)) {
            std::vector<uint8_t> bytes;
            std::optional<upd765::Disk> disk;
            if (zip.read(blob, bytes, why))
                disk = upd765::Disk::load_state(bytes.data(), bytes.size());
            if (!disk) {
                warn(std::string("floppy ") + letter + ": " + blob +
                     " is not a saved disk; the drive is empty");
                continue;
            }
            floppy_->insert_disk(d, std::move(*disk), medium, now);
            continue;
        }
        std::string file = f.path;
        if (!f.archive.empty()) {
            program_archive::ProgramArchive archive;
            if (!archive.open(f.archive, why) || !archive.extract(f.member, file, why)) {
                warn(std::string("floppy ") + letter + ": '" + f.path + "' could not be extracted (" +
                     why + "); the drive is empty");
                continue;
            }
        }
        std::vector<uint8_t> bytes;
        std::vector<std::string> notes;
        if (!Plus3Floppy::read_image_file(file, bytes, why)) {
            warn(std::string("floppy ") + letter + ": '" + f.path + "': " + why +
                 "; the drive is empty");
        } else if (sdcard::sha256_hex(bytes) != f.sha256) {
            warn(std::string("floppy ") + letter + ": '" + f.path +
                 "' has changed since the snapshot was saved; the drive is empty");
        } else if (!floppy_->insert_image(d, bytes, medium, now, why, notes)) {
            warn(std::string("floppy ") + letter + ": '" + f.path + "': " + why +
                 "; the drive is empty");
        }
    }

    std::string text, why;
    bool ok = zip.read_text(kFdcMember, text, why);
    const nlohmann::json j = nlohmann::json::parse(ok ? text : std::string(), nullptr, false);
    std::array<uint8_t, upd765::Controller::kStateSize> chip{};
    std::array<uint8_t, upd765::Drive::kStateSize> drive[Plus3Floppy::kDrives]{};
    uint64_t then = 0;
    ok = ok && j.is_object() && j.contains("now") && j.at("now").is_string();
    if (ok) {
        const std::string& s = j.at("now").get_ref<const std::string&>();
        const auto r = std::from_chars(s.data(), s.data() + s.size(), then);
        ok = r.ec == std::errc{} && r.ptr == s.data() + s.size();
    }
    ok = ok && hex_member(j, "controller", chip) && hex_member(j, "drive_a", drive[0]) &&
         hex_member(j, "drive_b", drive[1]) && floppy_->load_controller_state(chip.data(), chip.size()) &&
         floppy_->load_drive_state(0, drive[0].data(), drive[0].size()) &&
         floppy_->load_drive_state(1, drive[1].data(), drive[1].size());
    if (ok) {
        floppy_->rebase(then, now);
        // NR 0x81 bit 3 is not in the .jns NextREG state: the program's choice travels here.
        if (j.contains("nr81_fdc") && j.at("nr81_fdc").is_boolean())
            nr_81_ = static_cast<uint8_t>((nr_81_ & ~0x08) | (j.at("nr81_fdc").get<bool>() ? 0x08 : 0));
        update_floppy_motor_();
    } else {
        warn("the saved floppy controller state is not valid; the controller is reset");
        fresh_chip();
        update_floppy_motor_();
    }
}

void Emulator::carry_floppy(std::unique_ptr<Plus3Floppy> floppy) { floppy_ = std::move(floppy); }
