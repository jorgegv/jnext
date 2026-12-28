// Instant boot (GH #643): a plain Next start restores a recording of the firmware boot,
// taken at the firmware's handover to NextZXOS, and runs the rest live.
//
// No VHDL oracle: the recording is a jnext-internal mechanism (as the warm start's rows say).
// The oracles are (1) the real boot: an instant boot must leave the machine byte-identical
// to a normal boot at the same machine frame (the state stream is the comparison, so any
// divergence names a subsystem); (2) the VHDL events that define the capture point: the
// NR 0x02 bit 0 soft reset (zxnext.vhd:6370) made once NR 0x03 config mode is clear
// (zxnext.vhd:1102, 5147-5151); (3) the plan's key: the firmware's read set, the power-on
// machine and the card size, and nothing else.
//
//   IB-EQ-01   an instant boot that records is byte-identical to a normal boot at frame 900
//   IB-EQ-02   one restored from the cache file is too
//   IB-EQ-03   editing a sector the firmware never read keeps the cache valid, and still equals
//              a normal boot of the edited card
//   IB-CAP-01  the capture is the frame boundary right after the soft reset, config mode clear
//   IB-CAP-02  the frame counter is not rebased
//   IB-RTC-01  a live RTC different from the recorder's pin is what the restored machine has
//   IB-KEY-01..08  what does and does not invalidate the recording
//   IB-REC-01..08  the read set, the cache file's name, a card the firmware cannot boot, the
//                  guards (a write, the second card), --warm-start-regenerate, the experimental
//                  core's file and a handover that is not NextZXOS
//   IB-FILE-01..08 hostile and old cache files
//   IB-RES-01  a restore that is not NextZXOS falls back to a normal boot
//   IBT-01..08 the launch decision table and fast boot's window after a restore
//
// The card is the run's SD clone (JNEXT_TEST_SD_IMAGE), mounted READ-ONLY, so the shared
// clone is never written; the changes a row needs are made through a write journal
// (--sdcard-writes), which the guest sees and the image never does. The RTC is pinned and the
// config directory is private.
//
// Output follows the project-wide line:
//   Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d

#include "core/emulator.h"
#include "core/emulator_config.h"
#include "core/log.h"
#include "core/saveable.h"
#include "core/warm_start_cache.h"
#include "peripheral/sd_card.h"
#include "peripheral/sd_write_journal.h"
#include "platform/instant_boot.h"

#include <spdlog/sinks/ringbuffer_sink.h>

#include <algorithm>
#include <array>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <fstream>
#include <string>
#include <vector>

#include "../row_id.h"
#include "../test_portable.h"
#include "../test_sd_image.h"

namespace {

namespace fs  = std::filesystem;
namespace swj = sd_write_journal;

int g_pass = 0, g_fail = 0, g_total = 0;

void check(const char* id, const char* desc, bool cond, const std::string& detail = {}) {
    report_row_id(id);
    ++g_total;
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("  FAIL %s: %s", id, desc);
        if (!detail.empty()) std::printf(" [%s]", detail.c_str());
        std::printf("\n");
    }
}

std::string det(const char* f, ...) {
    char buf[480];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(buf, sizeof(buf), f, ap);
    va_end(ap);
    return buf;
}

struct LogTap {
    std::shared_ptr<spdlog::logger>                    log;
    std::shared_ptr<spdlog::sinks::ringbuffer_sink_mt> ring;
    spdlog::level::level_enum                          saved;
    explicit LogTap(std::shared_ptr<spdlog::logger> l)
        : log(std::move(l)),
          ring(std::make_shared<spdlog::sinks::ringbuffer_sink_mt>(4096)),
          saved(log->level()) {
        log->sinks().push_back(ring);
        log->set_level(spdlog::level::info);
    }
    ~LogTap() { log->set_level(saved); log->sinks().pop_back(); }
    int count(const char* needle) const {
        int n = 0;
        for (const auto& line : ring->last_formatted())
            if (line.find(needle) != std::string::npos) ++n;
        return n;
    }
};

/// The pinned recorder clock (Emulator::warm_start_boot_config): 2026-07-10 08:55:00.
void pin_default_rtc(EmulatorConfig& c) {
    c.rtc_fixed = true;
    c.rtc_fixed_tm = std::tm{};
    c.rtc_fixed_tm.tm_year = 126;
    c.rtc_fixed_tm.tm_mon  = 6;
    c.rtc_fixed_tm.tm_mday = 10;
    c.rtc_fixed_tm.tm_hour = 8;
    c.rtc_fixed_tm.tm_min  = 55;
    c.rtc_fixed_tm.tm_wday = 5;
}

EmulatorConfig card_config(const std::string& card, bool regenerate = false) {
    EmulatorConfig c;
    c.type = MachineType::ZXN_ISSUE2;
    c.rewind_buffer_frames = 0;
    c.sd_card_image = card;
    c.sd_card_readonly = true;
    c.warm_start_regenerate = regenerate;
    pin_default_rtc(c);
    return c;
}

std::vector<uint8_t> stream(const Emulator& e) {
    StateWriter measure;
    e.save_state(measure);
    std::vector<uint8_t> out(measure.position(), 0);
    StateWriter w(out.data(), out.size());
    e.save_state(w);
    return out;
}

void run_to(Emulator& e, uint32_t frame) {
    while (e.frame_num() < frame) e.run_frame();
}

/// The first byte at which two streams differ, or -1.
long first_diff(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    if (a.size() != b.size()) return -2;
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i] != b[i]) return static_cast<long>(i);
    return -1;
}

constexpr uint32_t kCompareFrame = 900;   // the welcome screen is complete at 577; AUTOEXEC.1ST is loaded by 558

int64_t mtime_of(const std::string& p) {
    std::error_code ec;
    return static_cast<int64_t>(fs::last_write_time(p, ec).time_since_epoch().count());
}

/// Bind a write journal to `card` and give each sector of `edits` new content: its first byte
/// xor 0xFF (the guest reads the changed sector, the image is untouched).
bool journal_edit(const std::string& card, const std::string& jfile,
                  const std::vector<uint32_t>& edits, bool same_bytes = false) {
    std::error_code ec;
    swj::Binding b;
    b.bytes = fs::file_size(card, ec);
    b.mtime = mtime_of(card);
    std::string why;
    if (!swj::bind(card, jfile, b, true, why)) return false;
    auto j = swj::for_image(card);
    if (!j) return false;
    auto probe_heap = std::make_unique<Emulator>(); Emulator& probe = *probe_heap;
    EmulatorConfig pc = card_config(card);
    if (!probe.init(pc)) return false;
    for (uint32_t s : edits) {
        uint8_t sec[512];
        if (!probe.sd_card().read_guest_sector(s, sec)) return false;
        if (!same_bytes) sec[100] ^= 0xFF;
        if (!j->commit(s, sec)) return false;
    }
    return true;
}

void journal_drop(const std::string& card, const std::string& jfile) {
    swj::forget_image(card);
    std::error_code ec;
    fs::remove(jfile, ec);
}

bool in_runs(const std::vector<std::pair<uint32_t, uint32_t>>& runs, uint32_t s) {
    for (const auto& r : runs)
        if (s >= r.first && s < r.first + r.second) return true;
    return false;
}

/// One CMD0..CMD58 bring-up then `cmd` of `arg` on `sd`; returns R1.
uint8_t sd_cmd(SdCardDevice& sd, uint8_t c, uint32_t arg) {
    sd.receive(0x40 | c);
    sd.receive(static_cast<uint8_t>(arg >> 24));
    sd.receive(static_cast<uint8_t>(arg >> 16));
    sd.receive(static_cast<uint8_t>(arg >> 8));
    sd.receive(static_cast<uint8_t>(arg));
    sd.receive(0x95);
    uint8_t r = 0xFF;
    for (int i = 0; i < 16 && r == 0xFF; ++i) r = sd.send();
    return r;
}

void sd_bring_up(SdCardDevice& sd) {
    sd.reset();
    sd_cmd(sd, 0, 0); sd_cmd(sd, 8, 0x1AA); sd_cmd(sd, 55, 0); sd_cmd(sd, 41, 0x40000000); sd_cmd(sd, 58, 0);
}

/// One CMD24 of `sector` through `sd`.
bool sd_write_block(SdCardDevice& sd, uint32_t sector) {
    sd_bring_up(sd);
    const uint8_t r1 = sd_cmd(sd, 24, sector);
    sd.receive(0xFE);
    for (int i = 0; i < 512; ++i) sd.receive(0);
    sd.receive(0xFF);
    sd.receive(0xFF);
    bool accepted = false;
    for (int i = 0; i < 32; ++i)
        if (sd.send() == 0x05) { accepted = true; break; }
    sd.deselect();
    return r1 == 0x00 && accepted;
}

std::vector<uint8_t> read_file(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

void write_file(const std::string& p, const std::vector<uint8_t>& b) {
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
}

void put32(std::vector<uint8_t>& b, size_t off, uint32_t v) {
    for (int i = 0; i < 4; ++i) b[off + static_cast<size_t>(i)] = static_cast<uint8_t>(v >> (8 * i));
}
void put64(std::vector<uint8_t>& b, size_t off, uint64_t v) {
    for (int i = 0; i < 8; ++i) b[off + static_cast<size_t>(i)] = static_cast<uint8_t>(v >> (8 * i));
}

}  // namespace

int main() {
    const std::string card = test_sd_image_path();
    std::error_code ec;
    if (!fs::exists(card, ec)) {
        std::printf("FATAL: SD image %s not found\n", card.c_str());
        return 2;
    }
    const std::string dir = (fs::temp_directory_path() / ("jnext_ib_" + jtp::process_id_string())).string();
    fs::create_directories(dir, ec);
    jtp::set_env("JNEXT_CONFIG_DIR", dir.c_str());
    const std::string jfile = dir + "/ib.jsdw";
    const uint8_t kNext = static_cast<uint8_t>(MachineType::ZXN_ISSUE2);
    warm_start::Identity cid;
    cid.boot = true;
    cid.machine_type = kNext;
    const std::string cache = warm_start::cache_path(cid);

    std::printf("Instant boot (GH #643)\n\n");

    // The reference: a normal boot of the recorder's own config, run to the comparison frame.
    std::vector<uint8_t> normal900;
    {
        auto a_heap = std::make_unique<Emulator>(); Emulator& a = *a_heap;
        a.init(Emulator::warm_start_boot_config(card_config(card)));
        run_to(a, kCompareFrame);
        normal900 = stream(a);
    }

    // ── IB-EQ-01 / IB-CAP-01 / IB-CAP-02 ─────────────────────────────
    std::vector<std::pair<uint32_t, uint32_t>> runs;
    uint32_t recorded_frames = 0, hook_frame = 0, hook_prev_frame_num = 0;
    bool hook_clear = false, hook_first_seen_once = true, hook_prev_not_seen = true;
    {
        bool seen_before = false;
        Emulator::set_instant_boot_recorder_hook_for_test([&](Emulator& rec, uint32_t frames) {
            if (rec.boot_handover_seen() && !seen_before) {
                seen_before = true;
                hook_frame = frames;
                hook_clear = !rec.nextreg().nr_03_config_mode();
                hook_prev_frame_num = rec.frame_num();
            } else if (rec.boot_handover_seen() && seen_before) {
                hook_first_seen_once = false;   // the loop must stop at the first frame
            } else if (seen_before) {
                hook_prev_not_seen = false;
            }
        });
        fs::remove_all(warm_start::cache_dir(), ec);
        auto b_heap = std::make_unique<Emulator>(); Emulator& b = *b_heap;
        b.init(card_config(card));
        LogTap tap(Log::emulator());
        const bool ok = b.instant_boot();
        const auto& rep = b.instant_boot_report();
        recorded_frames = rep.recorded_frames;
        runs = rep.runs;
        const uint32_t restored_at = b.frame_num();
        run_to(b, kCompareFrame);
        const auto s = stream(b);
        check("IB-EQ-01",
              "an instant boot that records is byte-identical to a normal boot at machine frame 900",
              ok && rep.restored && !rep.from_cache && s.size() == normal900.size() && s == normal900,
              det("ok=%d restored=%d from_cache=%d diff_at=%ld", ok, rep.restored, rep.from_cache,
                  first_diff(s, normal900)));
        check("IB-CAP-01",
              "the capture is the first frame boundary after the soft reset, with NR 0x03 config mode "
              "clear, and the recording stops at that frame",
              ok && hook_frame != 0 && hook_clear && hook_first_seen_once && hook_prev_not_seen &&
                  recorded_frames == hook_frame,
              det("hook_frame=%u clear=%d once=%d prev_not_seen=%d recorded=%u", hook_frame, hook_clear,
                  hook_first_seen_once, hook_prev_not_seen, recorded_frames));
        check("IB-CAP-02",
              "the frame counter is not rebased: the restored machine is at the recorder's frame",
              ok && restored_at == hook_prev_frame_num && restored_at == rep.frame && restored_at > 400,
              det("restored_at=%u recorder=%u report=%u", restored_at, hook_prev_frame_num, rep.frame));
        check("IB-REC-02",
              "the recording is cached as boot-m<N>.jwss in the config directory's warm-start folder",
              ok && fs::exists(cache, ec) &&
                  fs::path(cache).filename() == "boot-m" + std::to_string(kNext) + ".jwss" &&
                  tap.count("recorded the firmware boot") == 1,
              det("exists=%d name=%s", fs::exists(cache, ec), fs::path(cache).filename().string().c_str()));
        Emulator::set_instant_boot_recorder_hook_for_test({});
    }

    // ── IB-EQ-02 / IB-KEY-01 ─────────────────────────────────────────
    {
        auto b_heap = std::make_unique<Emulator>(); Emulator& b = *b_heap;
        b.init(card_config(card));
        LogTap tap(Log::emulator());
        const bool ok = b.instant_boot();
        const auto& rep = b.instant_boot_report();
        const bool hit = ok && rep.from_cache && rep.recorded_frames == 0;
        run_to(b, kCompareFrame);
        const auto s = stream(b);
        check("IB-EQ-02",
              "an instant boot restored from the cache file is byte-identical to a normal boot at frame 900",
              hit && s == normal900,
              det("ok=%d from_cache=%d diff_at=%ld", ok, rep.from_cache, first_diff(s, normal900)));
        check("IB-KEY-01",
              "with an unchanged card the next start is a cache hit that records nothing",
              hit && tap.count("restored the firmware boot from") == 1 &&
                  tap.count("cold-booting the firmware") == 0 && rep.runs == runs,
              det("hit=%d restored=%d cold=%d", hit, tap.count("restored the firmware boot from"),
                  tap.count("cold-booting the firmware")));
    }

    // ── IB-KEY-02 / 03 / 05 / 06: the card as the guest reads it ─────
    auto attempt = [&](const std::vector<uint32_t>& edits, bool same_bytes) {
        const bool edited = edits.empty() || journal_edit(card, jfile, edits, same_bytes);
        auto b_heap = std::make_unique<Emulator>(); Emulator& b = *b_heap;
        b.init(card_config(card));
        LogTap tap(Log::emulator());
        const bool ok = b.instant_boot();
        const auto& rep = b.instant_boot_report();
        struct R { bool edited, ok, from_cache; int cold; } r{edited, ok, rep.from_cache,
                                                              tap.count("cold-booting the firmware")};
        journal_drop(card, jfile);
        return r;
    };
    uint32_t longest_last = 0, outside = 0;
    {
        uint32_t best = 0;
        for (const auto& r : runs)
            if (r.second > best) { best = r.second; longest_last = r.first + r.second - 1; }
        for (uint32_t s = 1000; s < 4000; ++s)
            if (!in_runs(runs, s)) { outside = s; break; }
    }
    {
        // Re-record so the cache is the one the rows below were taken against.
        const auto miss0 = attempt({0}, false);   // sector 0 (the MBR: a CMD17) changed
        check("IB-KEY-02",
              "a changed single-block sector the firmware read (the MBR) gives a miss and a new recording",
              miss0.edited && miss0.ok && !miss0.from_cache && miss0.cold == 1,
              det("edited=%d ok=%d from_cache=%d cold=%d", miss0.edited, miss0.ok, miss0.from_cache, miss0.cold));
        // The miss re-recorded for the EDITED card; put the original recording back.
        fs::remove_all(warm_start::cache_dir(), ec);
        { auto b_heap = std::make_unique<Emulator>(); Emulator& b = *b_heap; b.init(card_config(card)); b.instant_boot(); }
        const auto missc = attempt({longest_last}, false);
        check("IB-KEY-03",
              "a changed sector inside a multi-block run the firmware read gives a miss",
              missc.edited && missc.ok && !missc.from_cache && missc.cold == 1 && longest_last != 0,
              det("edited=%d ok=%d from_cache=%d cold=%d sector=%u", missc.edited, missc.ok, missc.from_cache,
                  missc.cold, longest_last));
        fs::remove_all(warm_start::cache_dir(), ec);
        { auto b_heap = std::make_unique<Emulator>(); Emulator& b = *b_heap; b.init(card_config(card)); b.instant_boot(); }
        const auto same = attempt({runs.empty() ? 0u : runs.front().first}, true);
        check("IB-KEY-05",
              "a journal that rewrites a read sector with its own bytes is still a hit: the key is content, "
              "not the presence of a journal",
              same.edited && same.ok && same.from_cache && same.cold == 0,
              det("edited=%d ok=%d from_cache=%d cold=%d", same.edited, same.ok, same.from_cache, same.cold));
        const auto elsewhere = attempt({outside}, false);
        check("IB-KEY-06",
              "a journal over a sector the firmware never read is still a hit",
              elsewhere.edited && elsewhere.ok && elsewhere.from_cache && elsewhere.cold == 0 && outside != 0,
              det("edited=%d ok=%d from_cache=%d cold=%d sector=%u", elsewhere.edited, elsewhere.ok,
                  elsewhere.from_cache, elsewhere.cold, outside));
    }

    // ── IB-EQ-03: an edit outside the read set keeps the cache AND matches a normal boot ──
    {
        // Sectors NextZXOS reads after the handover (the /NEXTZXOS/ directory scan, AUTOEXEC.1ST)
        // are outside the firmware's read set: pick the last of them a normal boot reads.
        std::vector<std::pair<uint32_t, uint32_t>> post;
        {
            auto a_heap = std::make_unique<Emulator>(); Emulator& a = *a_heap;
            a.init(Emulator::warm_start_boot_config(card_config(card)));
            while (!a.boot_handover_seen()) a.run_frame();
            a.sd_card().begin_read_log();
            run_to(a, kCompareFrame);
            post = a.sd_card().read_log_runs();
        }
        // Every one of them, so the edit reaches the machine whichever file those sectors hold.
        std::vector<uint32_t> edit;
        for (const auto& r : post)
            for (uint32_t s = r.first; s < r.first + r.second; ++s)
                if (!in_runs(runs, s)) edit.push_back(s);
        const bool edited = !edit.empty() && journal_edit(card, jfile, edit, false);
        std::vector<uint8_t> normal_edit;
        {
            auto a_heap = std::make_unique<Emulator>(); Emulator& a = *a_heap;
            a.init(Emulator::warm_start_boot_config(card_config(card)));
            run_to(a, kCompareFrame);
            normal_edit = stream(a);
        }
        auto b_heap = std::make_unique<Emulator>(); Emulator& b = *b_heap;
        b.init(card_config(card));
        LogTap tap(Log::emulator());
        const bool ok = b.instant_boot();
        const auto& rep = b.instant_boot_report();
        run_to(b, kCompareFrame);
        const auto s = stream(b);
        journal_drop(card, jfile);
        check("IB-EQ-03",
              "after editing a sector NextZXOS reads after the handover (outside the firmware's read set) "
              "the cache is still a hit, and the machine at frame 900 equals a normal boot of the edited "
              "card (which differs from the unedited one)",
              edited && ok && rep.from_cache && tap.count("cold-booting the firmware") == 0 &&
                  s == normal_edit && normal_edit != normal900,
              det("sectors=%zu edited=%d ok=%d from_cache=%d same=%d differs_from_unedited=%d", edit.size(), edited, ok,
                  rep.from_cache, s == normal_edit, normal_edit != normal900));
    }

    // ── IB-RTC-01: the live clock, not the recorder's pin ────────────
    {
        EmulatorConfig live = card_config(card);
        live.rtc_fixed_tm.tm_mon = 11;   // 2026-12-25 10:03:00
        live.rtc_fixed_tm.tm_mday = 25;
        live.rtc_fixed_tm.tm_hour = 10;
        live.rtc_fixed_tm.tm_min = 3;
        live.rtc_fixed_tm.tm_wday = 5;
        std::vector<uint8_t> normal_live;
        {
            auto a_heap = std::make_unique<Emulator>(); Emulator& a = *a_heap;
            a.init(live);
            run_to(a, kCompareFrame);
            normal_live = stream(a);
        }
        auto b_heap = std::make_unique<Emulator>(); Emulator& b = *b_heap;
        b.init(live);
        const bool ok = b.instant_boot();
        const bool from_cache = b.instant_boot_report().from_cache;
        run_to(b, kCompareFrame);
        const auto s = stream(b);
        check("IB-RTC-01",
              "with a live RTC different from the recorder's pin the restored machine runs on the live "
              "clock: byte-identical to a normal boot with that clock at frame 900",
              ok && from_cache && s == normal_live && normal_live != normal900,
              det("ok=%d from_cache=%d diff_at=%ld", ok, from_cache, first_diff(s, normal_live)));
    }

    // ── IB-KEY-04: the power-on machine is part of the key ───────────
    // The cache API refuses a recording whose power-on digest disagrees: the file's key was made
    // over a different machine than the one the loader derives. (The host-extracted ROM leg is the
    // regression row instant-boot-func, which changes enAltZX.rom on a card.)
    {
        warm_start::Identity id;
        id.boot = true;
        id.machine_type = kNext;
        id.sd_image_bytes = 512 * 64;
        const std::vector<uint8_t> st(256, 7);
        id.plain_bytes = st.size();
        const std::vector<warm_start::Run> rr = {{3, 2}, {10, 1}};
        auto reader = [&](uint32_t s, uint8_t* o) { std::memset(o, static_cast<int>(s), 512); return true; };
        std::array<uint8_t, 32> p1{}, p2{};
        p1[0] = 1;
        p2[0] = 2;
        std::string why;
        warm_start::boot_digest(p1, rr, reader, id.sd_image_sha256, why);
        fs::remove_all(warm_start::cache_dir(), ec);
        const bool stored = warm_start::store_boot(id, rr, st, why);
        auto fn = [&](const std::array<uint8_t, 32>& power_on) {
            return [&, power_on](const std::vector<warm_start::Run>& r, std::array<uint8_t, 32>& out, std::string& w) {
                return warm_start::boot_digest(power_on, r, reader, out, w);
            };
        };
        std::vector<uint8_t> out;
        const bool hit = warm_start::load_boot(id, fn(p1), out, why);
        const bool miss = !warm_start::load_boot(id, fn(p2), out, why);
        check("IB-KEY-04",
              "a boot recording is a hit for the power-on digest it was made over and a miss for another",
              stored && hit && miss && out.empty() == false,
              det("stored=%d hit=%d miss=%d", stored, hit, miss));
        // IB-KEY-07: the card size.
        warm_start::Identity big = id;
        big.sd_image_bytes = 512 * 65;
        const bool size_miss = !warm_start::load_boot(big, fn(p1), out, why);
        check("IB-KEY-07",
              "a card of another size is a miss before any sector is read",
              stored && size_miss && why.find("different SD image") != std::string::npos,
              det("size_miss=%d why=%s", size_miss, why.c_str()));
        fs::remove_all(warm_start::cache_dir(), ec);
    }
    // ── IB-KEY-08: two init()s of one config give one power-on machine ──
    {
        const EmulatorConfig bc = Emulator::warm_start_boot_config(card_config(card));
        auto x_heap = std::make_unique<Emulator>(); Emulator& x = *x_heap; auto y_heap = std::make_unique<Emulator>(); Emulator& y = *y_heap;
        const bool ix = x.init(bc), iy = y.init(bc);
        const auto sx = stream(x), sy = stream(y);
        check("IB-KEY-08",
              "two fresh machines built from one config have identical power-on state streams",
              ix && iy && sx == sy && !sx.empty(),
              det("diff_at=%ld", first_diff(sx, sy)));
    }

    // ── IB-REC-01: the read log ──────────────────────────────────────
    {
        auto e_heap = std::make_unique<Emulator>(); Emulator& e = *e_heap;
        e.init(card_config(card));
        SdCardDevice& sd = e.sd_card();
        // CMD17 of sector 7, then CMD18 of 5 sectors from 100 stopped by CMD12.
        sd_bring_up(sd);
        sd.begin_read_log();
        sd_cmd(sd, 17, 7);
        for (int i = 0; i < 520; ++i) sd.send();
        sd_cmd(sd, 18, 100);
        for (int i = 0; i < 5 * 520; ++i) sd.send();
        sd_cmd(sd, 12, 0);
        const auto r = sd.read_log_runs();
        const bool has7 = in_runs(r, 7);
        const bool run100 = in_runs(r, 100) && in_runs(r, 101) && in_runs(r, 102) && in_runs(r, 103) &&
                            in_runs(r, 104);
        check("IB-REC-01",
              "the read log holds the single-block read and every block served of a multi-block read",
              has7 && run100 && !sd.read_log_overlay_hit(),
              det("runs=%zu has7=%d run100=%d", r.size(), has7, run100));
    }

    // ── IB-REC-03: a card the firmware cannot boot ───────────────────
    {
        const std::string blank = dir + "/blank.img";
        {
            std::ofstream f(blank, std::ios::binary | std::ios::trunc);
            const std::vector<char> z(64 * 1024, 0);
            f.write(z.data(), static_cast<std::streamsize>(z.size()));
        }
        fs::remove_all(warm_start::cache_dir(), ec);
        auto e_heap = std::make_unique<Emulator>(); Emulator& e = *e_heap;
        EmulatorConfig bc = card_config(blank);
        e.init(bc);
        const auto before = stream(e);
        LogTap tap(Log::emulator());
        const bool ok = e.instant_boot();
        const auto after = stream(e);
        check("IB-REC-03",
              "a card with no firmware: instant boot declines (an error naming the 1200-frame budget is logged), "
              "nothing is cached and the machine is as init() left it",
              !ok && !fs::exists(cache, ec) && before == after && !e.instant_boot_report().restored &&
                  tap.count("within 1200 frames") == 1,
              det("ok=%d cached=%d same=%d budget_logged=%d", ok, fs::exists(cache, ec), before == after,
                  tap.count("within 1200 frames")));
        fs::remove(blank, ec);
    }

    // ── IB-REC-04 / 05: the guards ───────────────────────────────────
    {
        fs::remove_all(warm_start::cache_dir(), ec);
        // A write before the handover: the card is bound to a journal so the write commits.
        swj::Binding b;
        b.bytes = fs::file_size(card, ec);
        b.mtime = mtime_of(card);
        std::string why;
        const bool bound = swj::bind(card, jfile, b, true, why);
        Emulator::set_instant_boot_recorder_hook_for_test([&](Emulator& rec, uint32_t frames) {
            if (frames == 3) sd_write_block(rec.sd_card(), 5000);
        });
        EmulatorConfig wc = card_config(card);
        wc.sd_card_readonly = false;   // a read-only card refuses the write before the journal sees it
        auto e_heap = std::make_unique<Emulator>(); Emulator& e = *e_heap;
        e.init(wc);
        const bool ok = e.instant_boot();
        const bool cached = fs::exists(cache, ec);
        journal_drop(card, jfile);
        check("IB-REC-04",
              "a firmware that writes the card before the handover: not cached and not used",
              bound && !ok && !cached && !e.instant_boot_report().restored,
              det("bound=%d ok=%d cached=%d", bound, ok, cached));

        Emulator::set_instant_boot_recorder_hook_for_test([&](Emulator& rec, uint32_t frames) {
            if (frames == 3) sd_cmd(rec.sd_card2(), 0, 0);
        });
        const std::string card2 = dir + "/card2.img";
        {
            std::ofstream f(card2, std::ios::binary | std::ios::trunc);
            const std::vector<char> z(64 * 1024, 0);
            f.write(z.data(), static_cast<std::streamsize>(z.size()));
        }
        EmulatorConfig c2 = card_config(card);
        c2.sd_card2_image = card2;   // an unmounted socket ignores the bytes sent to it
        auto e2_heap = std::make_unique<Emulator>(); Emulator& e2 = *e2_heap;
        e2.init(c2);
        const bool ok2 = e2.instant_boot();
        const bool cached2 = fs::exists(cache, ec);
        check("IB-REC-05",
              "a firmware that touches the second card before the handover: not cached and not used",
              !ok2 && !cached2 && !e2.instant_boot_report().restored,
              det("ok=%d cached=%d", ok2, cached2));
        Emulator::set_instant_boot_recorder_hook_for_test({});
        fs::remove_all(warm_start::cache_dir(), ec);
    }

    // ── IB-REC-08: a handover to something that is not NextZXOS ──────
    {
        fs::remove_all(warm_start::cache_dir(), ec);
        // At the handover frame, blank NextZXOS's marker in the ROM set the recorder holds.
        Emulator::set_instant_boot_recorder_hook_for_test([](Emulator& rec, uint32_t) {
            if (!rec.boot_handover_seen()) return;
            static const char m[] = "nextzxos/autoexec";
            const size_t n = sizeof(m) - 1;
            for (uint16_t pg = 0; pg < 8; ++pg) {
                uint8_t* b = rec.ram().page_ptr(pg);
                if (!b) continue;
                for (size_t i = 0; i + n <= 0x2000; ++i)
                    if (std::memcmp(b + i, m, n) == 0) std::memset(b + i, 0, n);
            }
        });
        auto e_heap = std::make_unique<Emulator>(); Emulator& e = *e_heap;
        e.init(card_config(card));
        const auto before = stream(e);
        LogTap tap(Log::emulator());
        const bool ok = e.instant_boot();
        const auto after = stream(e);
        Emulator::set_instant_boot_recorder_hook_for_test({});
        check("IB-REC-08",
              "a boot that hands over to something that is not NextZXOS is not cached and not used: an error "
              "is logged and the machine is as init() left it",
              !ok && !fs::exists(cache, ec) && tap.count("something that is not NextZXOS") == 1 &&
                  before == after && !e.instant_boot_report().restored,
              det("ok=%d cached=%d logged=%d same=%d", ok, fs::exists(cache, ec),
                  tap.count("something that is not NextZXOS"), before == after));
        fs::remove_all(warm_start::cache_dir(), ec);
    }

    // ── IB-REC-06: --warm-start-regenerate ───────────────────────────
    {
        fs::remove_all(warm_start::cache_dir(), ec);
        { auto b_heap = std::make_unique<Emulator>(); Emulator& b = *b_heap; b.init(card_config(card)); b.instant_boot(); }
        const auto stamp = fs::last_write_time(cache, ec);
        auto b_heap = std::make_unique<Emulator>(); Emulator& b = *b_heap;
        b.init(card_config(card, true));
        LogTap tap(Log::emulator());
        const bool ok = b.instant_boot();
        const auto& rep = b.instant_boot_report();
        check("IB-REC-06",
              "--warm-start-regenerate records again over a valid cache and caches the result",
              ok && !rep.from_cache && rep.recorded_frames > 0 && tap.count("fresh boot recording") == 1 &&
                  fs::last_write_time(cache, ec) >= stamp,
              det("ok=%d from_cache=%d frames=%u", ok, rep.from_cache, rep.recorded_frames));
    }

    // ── IB-REC-07: the experimental core has its own file ────────────
    {
        EmulatorConfig xc = card_config(card);
        xc.experimental_core_30303 = true;
        warm_start::Identity xid = cid;
        xid.experimental_core_30303 = true;
        const std::string xcache = warm_start::cache_path(xid);
        const auto plain_before = read_file(cache);
        auto b_heap = std::make_unique<Emulator>(); Emulator& b = *b_heap;
        b.init(xc);
        const bool ok = b.instant_boot();
        check("IB-REC-07",
              "under --experimental-core-30303 the recording goes to boot-m<N>-x30303.jwss and leaves the "
              "default file alone",
              ok && fs::exists(xcache, ec) && xcache != cache && read_file(cache) == plain_before &&
                  fs::path(xcache).filename() == "boot-m" + std::to_string(kNext) + "-x30303.jwss",
              det("ok=%d x_exists=%d", ok, fs::exists(xcache, ec)));
    }

    // ── FPB-30 (GH #656): a board has its own boot recording ─────────
    {
        warm_start::Identity bid = cid;
        bid.board = Board::Issue5;
        const std::string bcache = warm_start::cache_path(bid);
        const auto plain_before = read_file(cache);
        EmulatorConfig bc = card_config(card);
        bc.board = Board::Issue5;
        auto b_heap = std::make_unique<Emulator>(); Emulator& b = *b_heap;
        b.init(bc);
        const bool ok = b.instant_boot();
        const uint8_t id = b.nextreg().read(0x0F);
        check("FPB-30",
              "an issue 5 start records its own boot-m<N>-issue5.jwss, does not use the issue 2 recording and "
              "leaves it alone",
              ok && !b.instant_boot_report().from_cache && fs::exists(bcache, ec) && bcache != cache &&
                  !plain_before.empty() && read_file(cache) == plain_before &&
                  fs::path(bcache).filename() == "boot-m" + std::to_string(kNext) + "-issue5.jwss" && id == 0x03,
              det("ok=%d from_cache=%d x_exists=%d id=%02X", ok, b.instant_boot_report().from_cache,
                  fs::exists(bcache, ec), id));
    }

    // ── IB-FILE-01..07: crafted cache files ──────────────────────────
    {
        warm_start::Identity id;
        id.boot = true;
        id.machine_type = kNext;
        id.sd_image_bytes = 512 * 64;
        const std::vector<uint8_t> st(4096, 3);
        id.plain_bytes = st.size();
        auto reader = [&](uint32_t s, uint8_t* o) { std::memset(o, static_cast<int>(s), 512); return true; };
        std::array<uint8_t, 32> pw{};
        auto digest = [&](const std::vector<warm_start::Run>& r, std::array<uint8_t, 32>& out, std::string& w) {
            return warm_start::boot_digest(pw, r, reader, out, w);
        };
        const std::vector<warm_start::Run> good = {{3, 2}, {10, 1}};
        std::string why;
        warm_start::boot_digest(pw, good, reader, id.sd_image_sha256, why);
        fs::remove_all(warm_start::cache_dir(), ec);
        const bool stored = warm_start::store_boot(id, good, st, why);
        const std::string path = warm_start::cache_path(id);
        const std::vector<uint8_t> orig = read_file(path);
        std::vector<uint8_t> out;
        auto loads = [&](const std::vector<uint8_t>& file) {
            write_file(path, file);
            out.clear();
            return warm_start::load_boot(id, digest, out, why);
        };
        const bool baseline = loads(orig);

        std::vector<uint8_t> f = orig;
        f.resize(orig.size() - 5);
        check("IB-FILE-01", "a truncated file is refused",
              stored && baseline && !loads(f) && out.empty(), det("why=%s", why.c_str()));

        f = orig;
        put32(f, 76, 0xFFFFFFFFu);   // a run count of four billion
        const bool l2 = loads(f);
        check("IB-FILE-02", "a run count far past the bound is refused before it sizes anything",
              !l2 && out.empty() && why.find("read-set runs") != std::string::npos, det("why=%s", why.c_str()));

        f = orig;
        put64(f, 88, 0xFFFFFFFFFFFFFFF0ull);   // stored length past the end of the file
        check("IB-FILE-03", "a stored length past the end of the file is refused",
              !loads(f) && out.empty(), det("why=%s", why.c_str()));

        f = orig;   // runs (10,1) then (3,2): not ascending
        put32(f, 144, 10); put32(f, 148, 1); put32(f, 152, 3); put32(f, 156, 2);
        check("IB-FILE-04", "runs that are not ascending are refused",
              !loads(f) && why.find("ascending") != std::string::npos, det("why=%s", why.c_str()));

        f = orig;   // (3,2) then (4,1): overlapping; and a zero-count run
        put32(f, 152, 4); put32(f, 156, 1);
        const bool overlap = !loads(f) && why.find("ascending") != std::string::npos;
        f = orig;
        put32(f, 148, 0);
        const bool zero = !loads(f) && why.find("zero sectors") != std::string::npos;
        check("IB-FILE-05", "overlapping runs and a zero-sector run are refused", overlap && zero,
              det("overlap=%d zero=%d why=%s", overlap, zero, why.c_str()));

        f = orig;   // a run starting at the card's end
        put32(f, 144, 64); put32(f, 148, 1);
        const bool past = !loads(f) && why.find("past the end") != std::string::npos;
        check("IB-FILE-06", "a run past the end of the card is refused", past, det("why=%s", why.c_str()));

        // The total-sector bound: a run INSIDE the card but over kMaxBootSectors, and a total over it
        // split across two runs, are refused before a single sector is read (a hostile file on a big
        // card would otherwise make every launch read the card into one vector).
        {
            warm_start::Identity big = id;
            big.sd_image_bytes = 512ull * 200000;
            std::string bwhy;
            const std::vector<warm_start::Run> bgood = {{3, 2}, {10, 1}};
            warm_start::boot_digest(pw, bgood, reader, big.sd_image_sha256, bwhy);
            const bool bstored = warm_start::store_boot(big, bgood, st, bwhy);
            const std::string bpath = warm_start::cache_path(big);
            const std::vector<uint8_t> borig = read_file(bpath);
            unsigned reads = 0;
            auto counting = [&](uint32_t s2, uint8_t* o) { ++reads; return reader(s2, o); };
            auto cdigest = [&](const std::vector<warm_start::Run>& r, std::array<uint8_t, 32>& out, std::string& w) {
                return warm_start::boot_digest(pw, r, counting, out, w);
            };
            auto bloads = [&](const std::vector<uint8_t>& file) {
                write_file(bpath, file);
                std::vector<uint8_t> o2;
                return warm_start::load_boot(big, cdigest, o2, bwhy);
            };
            const bool bbase = bloads(borig);
            const unsigned base_reads = reads;
            reads = 0;
            std::vector<uint8_t> bf = borig;
            put32(bf, 144, 0); put32(bf, 148, 70000);   // one run, 70000 sectors, inside the 200000-sector card
            const bool one = !bloads(bf) && bwhy.find("sectors in the read set") != std::string::npos;
            const unsigned one_reads = reads;
            bf = borig;
            put32(bf, 144, 0); put32(bf, 148, 40000); put32(bf, 152, 50000); put32(bf, 156, 40000);
            reads = 0;
            const bool two = !bloads(bf) && bwhy.find("sectors in the read set") != std::string::npos;
            check("IB-FILE-08",
                  "a read set over the sector bound is refused before any sector is read: one big run and a "
                  "total split across two",
                  bstored && bbase && base_reads > 0 && one && one_reads == 0 && two && reads == 0,
                  det("bstored=%d base=%d base_reads=%u one=%d one_reads=%u two=%d two_reads=%u why=%s", bstored,
                      bbase, base_reads, one, one_reads, two, reads, bwhy.c_str()));
        }

        // The NEX warm start's file layout is unchanged: no run block, offset 76 zero.
        warm_start::Identity nid;
        nid.machine_type = kNext;
        nid.sd_image_bytes = 1 << 20;
        nid.sd_image_mtime = 12345;
        nid.plain_bytes = st.size();
        const bool nstored = warm_start::store(nid, st, why);
        const auto nraw = read_file(warm_start::cache_path(nid));
        std::vector<uint8_t> nout;
        const bool nload = warm_start::load(nid, nout, why);
        warm_start::Identity as_boot = nid;
        as_boot.boot = true;
        const bool boot_refuses_nex = !warm_start::load_boot(as_boot, digest, nout, why);
        check("IB-FILE-07",
              "a NEX recording has no run block (offset 76 is zero) and still loads; a boot loader refuses it",
              nstored && nload && boot_refuses_nex && nraw.size() > 80 && nraw[76] == 0 && nraw[77] == 0 && nraw[78] == 0 &&
                  nraw[79] == 0 && nout == st && nraw.size() == warm_start::kHeaderBytes + [&] {
                      uint64_t stored_len = 0;
                      for (int i = 7; i >= 0; --i) stored_len = (stored_len << 8) | nraw[88 + static_cast<size_t>(i)];
                      return stored_len;
                  }(),
              det("nstored=%d nload=%d", nstored, nload));
        fs::remove_all(warm_start::cache_dir(), ec);
    }

    // ── IB-RES-01: a restore that is not NextZXOS falls back ─────────
    {
        fs::remove_all(warm_start::cache_dir(), ec);
        { auto b_heap = std::make_unique<Emulator>(); Emulator& b = *b_heap; b.init(card_config(card)); b.instant_boot(); }
        // Blank every occurrence of NextZXOS's marker in the state about to be restored.
        Emulator::set_instant_boot_state_hook_for_test([](std::vector<uint8_t>& st) {
            static const char m[] = "nextzxos/autoexec";
            const size_t n = sizeof(m) - 1;
            for (size_t i = 0; i + n <= st.size(); ++i)
                if (std::memcmp(st.data() + i, m, n) == 0) std::memset(st.data() + i, 0, n);
        });
        auto e_heap = std::make_unique<Emulator>(); Emulator& e = *e_heap;
        e.init(card_config(card));
        const auto before = stream(e);
        LogTap tap(Log::emulator());
        const bool ok = e.instant_boot();
        const auto after = stream(e);
        Emulator::set_instant_boot_state_hook_for_test({});
        check("IB-RES-01",
              "a restored machine that is not NextZXOS-resident is refused: an error is logged and the "
              "machine is as init() leaves it",
              !ok && tap.count("not NextZXOS-resident") == 1 && before == after && !e.instant_boot_report().restored,
              det("ok=%d logged=%d same=%d", ok, tap.count("not NextZXOS-resident"), before == after));
        fs::remove_all(warm_start::cache_dir(), ec);
    }

    // ── IBT: the launch decision ─────────────────────────────────────
    {
        using instant_boot::Launch;
        using instant_boot::Why;
        Launch l;
        l.enabled = true; l.next_machine = true;
        check("IBT-01", "off gives Off", [&] { Launch x = l; x.enabled = false; return instant_boot::decide(x) == Why::Off; }());
        check("IBT-02", "a machine that is not the Next gives NotNext",
              [&] { Launch x = l; x.next_machine = false; return instant_boot::decide(x) == Why::NotNext; }());
        check("IBT-03", "no SD card gives NoCard",
              [&] { Launch x = l; x.no_card = true; return instant_boot::decide(x) == Why::NoCard; }());
        check("IBT-04", "--load (a program at start) gives Program",
              [&] { Launch x = l; x.program = true; return instant_boot::decide(x) == Why::Program; }());
        check("IBT-05", "the browser build gives Browser, even for a plain Next with a card",
              [&] { Launch x = l; x.browser = true; return instant_boot::decide(x) == Why::Browser; }());
        check("IBT-06", "a plain Next with a card, on, is Armed, headless or not (headless is not a launch field)",
              instant_boot::decide(l) == Why::Armed);
        check("IBT-07", "every reason has a text and Armed's is 'armed'",
              std::strlen(instant_boot::why_text(Why::Off)) > 0 && std::strlen(instant_boot::why_text(Why::Browser)) > 0 &&
                  std::strlen(instant_boot::why_text(Why::NotNext)) > 0 && std::strlen(instant_boot::why_text(Why::NoCard)) > 0 &&
                  std::strlen(instant_boot::why_text(Why::Program)) > 0 &&
                  std::strcmp(instant_boot::why_text(Why::Armed), "armed") == 0);
        check("IBT-08", "fast boot's window after a restore at frame F is max(0, frames - F)",
              instant_boot::fast_boot_frames_after(750, 486) == 264 && instant_boot::fast_boot_frames_after(750, 750) == 0 &&
                  instant_boot::fast_boot_frames_after(100, 486) == 0 && instant_boot::fast_boot_frames_after(750, 0) == 750);
    }

    fs::remove_all(dir, ec);
    std::printf("\nTotal: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n",
                g_total, g_pass, g_fail, 0);
    return g_fail ? 1 : 0;
}
