#include "peripheral/plus3_floppy.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>

#include "core/log.h"
#include "core/saveable.h"

namespace fs = std::filesystem;

void Plus3Floppy::set_motor(bool on, uint64_t master)
{
    const upd765::Clock now = clock_of(master);
    if (on == motor()) return;
    fdc_.run_until(now);   // the chip sees the past as it was before the drives change
    for (auto& d : drives_) d.set_motor(on, now);
}

void Plus3Floppy::rebase(uint64_t old_master, uint64_t new_master)
{
    fdc_.rebase(clock_of(old_master), clock_of(new_master));
    for (auto& d : drives_) d.rebase(clock_of(old_master), clock_of(new_master));
}

bool Plus3Floppy::read_image_file(const std::string& path, std::vector<uint8_t>& out, std::string& why)
{
    out.clear();
    try {
        std::error_code ec;
        const fs::path p = fs::u8path(path);
        const auto st = fs::status(p, ec);
        if (ec || !fs::exists(st)) { why = "no such file"; return false; }
        if (!fs::is_regular_file(st)) { why = "not a file"; return false; }
        const auto size = fs::file_size(p, ec);
        if (ec) { why = "cannot read the file"; return false; }
        if (size > upd765::kMaxImageBytes) {
            why = upd765::text(upd765::ImageError::TooLarge);
            return false;
        }
        std::ifstream f(p, std::ios::binary);
        out.resize(static_cast<std::size_t>(size));
        if (!f || (size && !f.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(size)))) {
            why = "cannot read the file";
            return false;
        }
        return true;
    } catch (const std::exception& e) {
        why = e.what();
        return false;
    }
}

bool Plus3Floppy::holds_file(int d, const std::string& path) const
{
    if (!present(d) || media_[d].path.empty() || !media_[d].archive.empty()) return false;
    try {
        std::error_code ec;
        return fs::equivalent(fs::u8path(media_[d].path), fs::u8path(path), ec) && !ec;
    } catch (const std::exception&) {
        return false;
    }
}

bool Plus3Floppy::insert_image(int d, const std::vector<uint8_t>& bytes, const FloppyMedium& medium,
                               uint64_t master, std::string& why, std::vector<std::string>& notes)
{
    try {
        // The documented Speedlock layout with one stored copy gets weak bytes (the owner's
        // choice); the library notes it, and every other image stays as stored.
        upd765::ReadOptions opt;
        opt.speedlock_weak = true;
        upd765::ReadResult r = upd765::read_dsk(bytes.data(), bytes.size(), opt);
        if (!r.disk) {
            why = upd765::text(r.error);
            return false;
        }
        for (const upd765::Note& n : r.notes) {
            notes.push_back(std::string(upd765::text(n.what)) + " (cylinder " +
                            std::to_string(n.cylinder) + ", side " + std::to_string(n.head) +
                            ", sector " + std::to_string(n.sector) + ")");
        }
        insert_disk(d, std::move(*r.disk), medium, master);
        return true;
    } catch (const std::bad_alloc&) {
        why = "not enough memory";
        return false;
    }
}

void Plus3Floppy::insert_disk(int d, upd765::Disk disk, const FloppyMedium& medium, uint64_t master)
{
    fdc_.run_until(clock_of(master));
    log_drop(d);
    disk.write_protected = medium.read_only;
    drives_[d].insert(std::move(disk), clock_of(master));
    media_[d] = medium;
}

void Plus3Floppy::eject(int d, uint64_t master)
{
    fdc_.run_until(clock_of(master));
    log_drop(d);
    drives_[d].eject(clock_of(master));
    media_[d] = FloppyMedium{};
}

// The one place a changed disk can leave a drive; at exit, floppy_at_exit() reports the rest.
void Plus3Floppy::log_drop(int d) const
{
    if (modified(d))
        Log::emulator()->warn("floppy {}: the unsaved changes to '{}' were discarded", d ? 'B' : 'A',
                              media_[d].path);
}

void Plus3Floppy::set_write_protect(int d, bool on)
{
    media_[d].read_only = on;
    if (drives_[d].disk()) drives_[d].disk()->write_protected = on;
}

bool Plus3Floppy::write_file(int d, const std::string& path, std::string& why, std::string* format_note,
                             std::vector<uint8_t>* written)
{
    upd765::Disk* disk = drives_[d].disk();
    if (!disk) { why = "the drive is empty"; return false; }
    try {
        upd765::Format want = disk->source_format();
        upd765::WriteResult r = upd765::write_dsk(*disk, want);
        if (r.error == upd765::ImageError::BadGeometry && want != upd765::Format::Edsk) {
            want = upd765::Format::Edsk;
            r = upd765::write_dsk(*disk, want);
            if (r.error == upd765::ImageError::None && format_note)
                *format_note = "the disk no longer fits the DSK format: written as an extended DSK";
        }
        if (r.error != upd765::ImageError::None) { why = upd765::text(r.error); return false; }

        std::error_code ec;
        fs::path target = fs::u8path(path);
        if (fs::is_symlink(fs::symlink_status(target, ec))) {   // write the file, keep the link
            const fs::path real = fs::canonical(target, ec);
            if (!ec) target = real;
        }
        const auto st = fs::status(target, ec);
        const bool exists = !ec && fs::exists(st);
        if (exists && !fs::is_regular_file(st)) { why = "not a file"; return false; }
        if (exists && (st.permissions() & fs::perms::owner_write) == fs::perms::none) {
            why = "the file is read-only";
            return false;
        }
        fs::path part;
        for (int n = 0;; ++n) {
            part = target;
            part += fs::u8path(".jnext-part" + std::to_string(n));
            if (!fs::exists(fs::symlink_status(part, ec))) break;
            if (n == 99) { why = "cannot make a temporary file"; return false; }
        }
        {
            std::ofstream out(part, std::ios::binary | std::ios::trunc);
            if (out) out.write(reinterpret_cast<const char*>(r.bytes.data()),
                               static_cast<std::streamsize>(r.bytes.size()));
            out.flush();
            out.close();
            if (!out) {
                fs::remove(part, ec);
                why = "cannot write the file";
                return false;
            }
        }
        if (exists) fs::permissions(part, st.permissions(), ec);
        fs::rename(part, target, ec);
        if (ec) {
            why = "cannot replace the file: " + ec.message();
            fs::remove(part, ec);
            return false;
        }
        disk->mark_saved();
        if (written) *written = std::move(r.bytes);
        return true;
    } catch (const std::exception& e) {
        why = e.what();
        return false;
    }
}

bool Plus3Floppy::save(int d, std::string& why, std::string* format_note, std::vector<uint8_t>* written)
{
    if (!present(d)) { why = "the drive is empty"; return false; }
    if (!media_[d].archive.empty()) {
        why = "the disk was taken from an archive: use Save As";
        return false;
    }
    if (media_[d].path.empty()) { why = "the disk has no file: use Save As"; return false; }
    return write_file(d, media_[d].path, why, format_note, written);
}

bool Plus3Floppy::save_as(int d, const std::string& path, std::string& why, std::string* format_note,
                          std::vector<uint8_t>* written)
{
    if (holds_file(1 - d, path)) { why = "that file is in the other drive"; return false; }
    if (!write_file(d, path, why, format_note, written)) return false;
    media_[d].path = path;
    media_[d].archive.clear();
    media_[d].member.clear();
    return true;
}

std::array<uint8_t, upd765::Controller::kStateSize> Plus3Floppy::controller_state() const
{
    std::array<uint8_t, upd765::Controller::kStateSize> a{};
    uint8_t buf[upd765::Controller::kStateSize];
    fdc_.save(buf);
    std::copy(std::begin(buf), std::end(buf), a.begin());
    return a;
}

std::array<uint8_t, upd765::Drive::kStateSize> Plus3Floppy::drive_state(int d) const
{
    std::array<uint8_t, upd765::Drive::kStateSize> a{};
    uint8_t buf[upd765::Drive::kStateSize];
    drive(d).save(buf);
    std::copy(std::begin(buf), std::end(buf), a.begin());
    return a;
}

void Plus3Floppy::save_state(StateWriter& w) const
{
    w.write_u8(1);
    const auto c = controller_state();
    w.write_bytes(c.data(), c.size());
    for (int d = 0; d < kDrives; ++d) {
        const auto s = drive_state(d);
        w.write_bytes(s.data(), s.size());
    }
}

void Plus3Floppy::save_detached_state(StateWriter& w)
{
    const std::array<uint8_t, kStateSize> zero{};
    w.write_bytes(zero.data(), zero.size());
}

bool Plus3Floppy::load_state(StateReader& r)
{
    std::array<uint8_t, kStateSize> block{};
    r.read_bytes(block.data(), block.size());
    if (block[0] != 1) return false;
    const uint8_t* p = block.data() + 1;
    if (!fdc_.load(p, upd765::Controller::kStateSize)) return false;
    p += upd765::Controller::kStateSize;
    bool ok = true;
    for (auto& d : drives_) {
        ok = d.load(p, upd765::Drive::kStateSize) && ok;
        p += upd765::Drive::kStateSize;
    }
    return ok;
}
