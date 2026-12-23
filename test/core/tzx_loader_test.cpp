// TZX container validation tests.
//
// No VHDL oracle: a .tzx file is a host-side container the FPGA core never
// sees. The oracle for what counts as MALFORMED is libspectrum's TZX reader —
// internal_tzx_read() in tzx_read.c, the library FUSE loads tapes with — run
// as a live library (libspectrum 1.5.0, libspectrum_tape_read() with
// LIBSPECTRUM_ID_TAPE_TZX, then libspectrum_tape_present()) over the byte
// patterns these rows build. `tzx_loader_test --keep-fixtures DIR` writes
// every fixture to DIR so they can be fed to it again. What it says:
//
//   - fewer than 10 bytes              -> LIBSPECTRUM_ERROR_CORRUPT
//   - no "ZXTape!\x1A" signature       -> LIBSPECTRUM_ERROR_SIGNATURE (this is
//     what a random file, and a TAP file renamed .tzx, get)
//   - a block that runs past the end   -> LIBSPECTRUM_ERROR_CORRUPT
//   - a block ID it does not implement -> LIBSPECTRUM_ERROR_UNKNOWN, including
//     the TZX spec's own $16-$18, $26, $27, $34 and $40. HERE JNEXT ACCEPTS
//     MORE: it follows the TZX specification for those (TZXC-60..99 below).
//   - the header and nothing else      -> read, but no tape present
//   - a bad checksum in a complete block -> accepted (a ROM "R Tape loading
//     error" when that block is read, not a container error)
//
// Before this suite, ZOT's tzx_load() accepted any file of two bytes or more,
// and one without the signature as TAP data: a random or truncated .tzx
// "loaded".
//
// Run: ./build/test/tzx_loader_test

#include "core/emulator.h"
#include "core/emulator_config.h"
#include "core/log.h"
#include "core/tzx_loader.h"
#include "core/sha256.h"
#include "ld_trap_rig.h"

#include <spdlog/sinks/ostream_sink.h>

#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <memory>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>
#include "../row_id.h"

namespace {

int passed = 0;
int failed = 0;
int total = 0;

void check(const char* id, const char* desc, bool condition,
           const std::string& detail = {}) {
    report_row_id(id);
    ++total;
    if (condition) {
        ++passed;
    } else {
        ++failed;
        std::printf("  FAIL %s: %s", id, desc);
        if (!detail.empty()) std::printf(" [%s]", detail.c_str());
        std::printf("\n");
    }
}

using Bytes = std::vector<uint8_t>;

Bytes concat(std::initializer_list<Bytes> parts) {
    Bytes out;
    for (const auto& p : parts) out.insert(out.end(), p.begin(), p.end());
    return out;
}

Bytes le16(uint32_t v) { return {static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8)}; }
Bytes le24(uint32_t v) {
    return {static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v >> 16)};
}
Bytes le32(uint32_t v) {
    return {static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8),
            static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 24)};
}
Bytes str(const char* s) { return Bytes(s, s + std::strlen(s)); }
Bytes pstr(const char* s) {   // TZX string: 1-byte length + text
    Bytes out = {static_cast<uint8_t>(std::strlen(s))};
    Bytes t = str(s);
    out.insert(out.end(), t.begin(), t.end());
    return out;
}

const Bytes kHeader = concat({str("ZXTape!"), {0x1A, 0x01, 0x14}});   // v1.20

// A TAP-style block body: flag + payload + XOR checksum.
Bytes tap_body(uint8_t flag, const Bytes& payload, bool good = true) {
    uint8_t sum = flag;
    for (uint8_t b : payload) sum ^= b;
    if (!good) sum ^= 0x55;
    Bytes out = {flag};
    out.insert(out.end(), payload.begin(), payload.end());
    out.push_back(sum);
    return out;
}
Bytes hdr_body(bool good = true) {
    return tap_body(0x00, {3, 'T', 'E', 'S', 'T', ' ', ' ', ' ', ' ', ' ', ' ',
                           5, 0, 0x00, 0x80, 0x00, 0x80}, good);
}
Bytes data_body() { return tap_body(0xFF, {1, 2, 3, 4, 5}); }

// Block $10: pause + 2-byte length + data.
Bytes b10(const Bytes& body) {
    return concat({{0x10}, le16(1000), le16(static_cast<uint32_t>(body.size())), body});
}

std::filesystem::path g_root;

std::string write_file(const std::string& name, const Bytes& bytes) {
    const auto path = g_root / name;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    return path.string();
}

int count_occurrences(const std::string& hay, const std::string& needle) {
    int n = 0;
    for (size_t p = hay.find(needle); p != std::string::npos; p = hay.find(needle, p + 1)) ++n;
    return n;
}

struct Loaded { bool ok; bool is_loaded; };
Loaded load_bytes(const std::string& name, const Bytes& bytes) {
    TzxLoader t;
    const bool ok = t.load(write_file(name, bytes));
    return {ok, t.is_loaded()};
}
std::string detail(const Loaded& l) {
    char buf[48];
    std::snprintf(buf, sizeof(buf), "load=%d is_loaded=%d", l.ok ? 1 : 0, l.is_loaded ? 1 : 0);
    return buf;
}

// One block type, twice: complete and followed by a $10 data block (so the
// walk must land exactly on that block's ID to accept it), and cut one byte
// short at the end of the file.
struct BlockCase {
    const char* id_ok;
    const char* id_cut;
    const char* name;
    Bytes block;
};

} // namespace

// GH #617 rows live in their own function: main() would exceed the wasm
// function-size bound (developer guide, section 4.7).
[[gnu::noinline]] static void run_block_browse_rows() {
// ---- GH #617: browsing the blocks of a tape (TZXB-01..15) ---------------
// Oracles. Block numbering: libspectrum 1.5.0's TZX reader (internal_tzx_read(),
// the oracle of validate()) appends exactly one tape block per block ID except $5A,
// which is how block_count() numbers them. Names and kinds: the TZX specification
// (block names, the archive-info text IDs, ASCII texts) and the ROM tape header
// layout (flag 0x00, type byte 0..3, 10-character name; 48K ROM SA-BYTES); the
// Spectrum character set (manual appendix: 0x5E up arrow, 0x60 pound, 0x7F
// copyright). "The deck plays block k next": the real 48K ROM LD-BYTES reading the
// deck in real time (ldrig) and the fast-load trap; pilot counts 8063 / 3223 and
// 2168 T-state pulses from the same ROM timing ZOT uses (TZXC-106 measures the same).
// FUSE's tape browser gives the semantics: choosing a block makes it the current one.
{
    using namespace ldrig;
    auto b10p = [](const Bytes& body, uint32_t pause) {
        return concat({{0x10}, le16(pause), le16(static_cast<uint32_t>(body.size())), body});
    };
    auto b11 = [](const Bytes& body) {
        return concat({{0x11}, le16(2168), le16(667), le16(735), le16(855), le16(1710), le16(3223),
                       {8}, le16(1000), le24(static_cast<uint32_t>(body.size())), body});
    };
    // A ROM header payload (17 bytes): type, 10-character name, length, two parameters.
    auto hdr = [](uint8_t type, const Bytes& name10) {
        Bytes p = {type};
        p.insert(p.end(), name10.begin(), name10.end());
        p.insert(p.end(), size_t(6), uint8_t(0));
        return tap_body(0x00, p);
    };
    auto name10 = [](const char* s) {
        Bytes n = str(s);
        n.resize(10, ' ');
        return n;
    };
    const Bytes dataA = tap_body(0xFF, {1, 2, 3, 4, 5});

    // The every-ID fixture: block index -> expected {kind, detail}, literally.
    struct Exp { const char* kind; const char* detail; };
    std::vector<Bytes> blocks;
    std::vector<Exp> want;
    auto add = [&](const Bytes& b, const char* kind, const char* detail) {
        blocks.push_back(b);
        want.push_back({kind, detail});
    };
    add(b10p(hdr(0, name10("GAME1")), 1000), "Standard data", "Program: GAME1");                  // 0
    add(b10p(tap_body(0xFF, Bytes(6912, 0)), 1000), "Standard data", "6912 bytes");               // 1
    add(b10p(hdr(3, name10("SCREEN")), 1000), "Standard data", "Bytes: SCREEN");                  // 2
    add(b11(tap_body(0xFF, {1, 2, 3})), "Turbo data", "3 bytes");                                  // 3
    add(concat({{0x12}, le16(2168), le16(100)}), "Pure tone", "100 pulses");                       // 4
    add(concat({{0x13}, {3}, le16(500), le16(600), le16(700)}), "Pulse sequence", "3 pulses");     // 5
    add(concat({{0x14}, le16(855), le16(1710), {8}, le16(1000), le24(5), Bytes(5, 0xAA)}),
        "Pure data", "5 bytes");                                                                   // 6
    add(concat({{0x15}, le16(79), le16(1000), {8}, le24(4), Bytes(4, 0x55)}),
        "Direct recording", "4 bytes");                                                            // 7
    add(concat({{0x16}, le32(4)}), "C64 data", "(not played)");                                    // 8
    add(concat({{0x17}, le32(6), Bytes(2, 0)}), "C64 data", "(not played)");                       // 9
    add(concat({{0x18}, le32(2), Bytes(2, 0)}), "CSW recording", "(not played)");                  // 10
    add(concat({{0x19}, le32(14), le16(0), le32(0), {0, 0}, le32(0), {0, 0}}),
        "Generalized data", "(not played)");                                                       // 11
    add(Bytes{0x20, 0, 0}, "Pause", "Stop the tape");                                              // 12
    add(concat({{0x20}, le16(1500)}), "Pause", "1500 ms");                                         // 13
    add(concat({{0x21}, pstr("Game 1")}), "Group start", "Game 1");                                // 14
    add(Bytes{0x22}, "Group end", "");                                                             // 15
    add(concat({{0x23}, le16(1)}), "Jump", "(ignored)");                                           // 16
    add(concat({{0x24}, le16(3)}), "Loop start", "3 times");                                       // 17
    add(Bytes{0x25}, "Loop end", "");                                                              // 18
    add(concat({{0x26}, le16(1), le16(0)}), "Call sequence", "(ignored)");                         // 19
    add(Bytes{0x27}, "Return from sequence", "(ignored)");                                         // 20
    add(concat({{0x28}, le16(13), {2}, le16(0), pstr("One"), le16(0), pstr("Two")}),
        "Select block", "2 choices");                                                              // 21
    add(concat({{0x2A}, le32(0)}), "Stop if 48K", "");                                             // 22
    add(concat({{0x2B}, le32(1), {1}}), "Signal level", "high");                                   // 23
    add(concat({{0x30}, pstr("Hello")}), "Text", "Hello");                                         // 24
    add(concat({{0x31}, {5}, pstr("Greetings")}), "Message", "Greetings");                         // 25
    add(concat({{0x32}, le16(0), {2}, {0x01}, pstr("Publisher X"), {0x00}, pstr("Three Games")}),
        "Archive info", "Three Games");                                                            // 26
    add(concat({{0x33}, {1}, {0, 0, 1}}), "Hardware type", "1 entry");                           // 27
    add(concat({{0x34}, Bytes(8, 0)}), "Emulation info", "(not played)");                          // 28
    add(concat({{0x35}, str("JNEXT TESTBLOCK "), le32(2), Bytes(2, 0)}), "Custom info",
        "JNEXT TESTBLOCK");                                                                        // 29
    add(concat({{0x40}, {0}, le24(2), Bytes(2, 0)}), "Snapshot", "(not played)");                  // 30
    add(concat({{0x7F}, le32(3), Bytes(3, 0)}), "Unknown ($7F)", "(not played)");                  // 31
    auto fixture = [&](bool glue) {
        Bytes out = kHeader;
        for (size_t i = 0; i < blocks.size(); ++i) {
            if (glue && i == 4) out.insert(out.end(), {0x5A, 'X', 'T', 'a', 'p', 'e', '!', 0x1A, 1, 0x14});
            out.insert(out.end(), blocks[i].begin(), blocks[i].end());
        }
        return out;
    };
    auto mismatch = [&](const TzxLoader& t) {
        std::string bad;
        for (size_t i = 0; i < want.size() && bad.size() < 200; ++i) {
            const TapeBlockInfo got = t.block_info(i);
            if (got.kind != want[i].kind || got.detail != want[i].detail)
                bad += " [" + std::to_string(i) + "] '" + got.kind + "'/'" + got.detail + "'";
        }
        return bad;
    };

    {   // TZXB-01
        TzxLoader t;
        const bool ok = t.load(write_file("b01.tzx", fixture(false)));
        const std::string bad = mismatch(t);
        check("TZXB-01", "block_info() names every block ID's kind and detail as the TZX specification and the ROM header layout give them",
              ok && t.block_count() == 32 && bad.empty() && t.block_info(32).kind.empty(), bad);
    }
    {   // TZXB-02
        // libspectrum: one block per ID except $5A, so the glue block adds none: 32 blocks.
        const Bytes glued = fixture(true);
        TzxLoader t;
        const bool ok = t.load(write_file("b02.tzx", glued));
        std::vector<std::pair<size_t, uint8_t>> unplayed;
        std::string why;
        const bool valid_ok = TzxLoader::validate(glued, why, &unplayed);
        std::string bad = mismatch(t), unp;
        bool all_not_played = true;
        for (const auto& [idx, id] : unplayed) {
            unp += " " + std::to_string(idx);
            if (t.block_info(idx).detail != "(not played)") all_not_played = false;
        }
        check("TZXB-02", "a $5A glue block is not a block (libspectrum's numbering): the blocks after it keep the same indexes, and every block validate() reports as unplayed lists as '(not played)'",
              ok && valid_ok && t.block_count() == 32 && bad.empty() && all_not_played &&
              unp == " 8 9 10 11 28 30 31", bad + " unplayed:" + unp);
    }
    {   // TZXB-03
        // Spectrum text in a TEXT block is ASCII: 0x60 stays a backtick.
        const Bytes hostile = {0x00, 0x1F, 0x80, 0x0D, 0xFF, 0x60};
        Bytes name = {0x60, 0x5E, 0x7F, 0x80, ' ', ' ', ' ', ' ', ' ', ' '};
        Bytes longtext(255, 'A');
        const std::string tape = write_file("b03.tzx", concat({kHeader,
            concat({{0x30}, {static_cast<uint8_t>(hostile.size())}, hostile}),
            b10p(hdr(0, name), 1000),
            concat({{0x30}, {255}, longtext}) }));
        TzxLoader t;
        const bool ok = t.load(tape);
        const std::string a = t.block_info(0).detail, b = t.block_info(1).detail, c = t.block_info(2).detail;
        // Valid UTF-8 made only of ASCII and the three Spectrum glyphs.
        auto clean = [](const std::string& s) {
            for (size_t i = 0; i < s.size(); ++i) {
                const uint8_t x = static_cast<uint8_t>(s[i]);
                if (x < 0x80) continue;
                if (s.compare(i, 2, "\xC2\xA3") == 0 || s.compare(i, 2, "\xC2\xA9") == 0) { ++i; continue; }
                if (s.compare(i, 3, "\xE2\x86\x91") == 0) { i += 2; continue; }
                return false;
            }
            return true;
        };
        check("TZXB-03", "hostile tape text is sanitized: control and high bytes show as '?', CR as a space, the Spectrum pound, up arrow and copyright keep their glyphs in a header name only, trailing spaces go, 255 characters cut to 64 and '...'",
              ok && a == "??? ?`" && b == "Program: \xC2\xA3\xE2\x86\x91\xC2\xA9?" &&
              c == std::string(64, 'A') + "..." && clean(a) && clean(b) && clean(c),
              "'" + a + "' '" + b + "' " + std::to_string(c.size()));
    }
    {   // TZXB-04
        const Bytes b10len0 = concat({{0x10}, le16(0), le16(0)});
        const Bytes b10len1 = concat({{0x10}, le16(0), le16(1), {0xFF}});
        const Bytes select0 = concat({{0x28}, le16(1), {0}});
        const Bytes group_empty = concat({{0x21}, {0}});
        // The archive-info count (2) is more than its declared length (1) allows, but
        // both strings fit the file, so validate() accepts it as libspectrum does; it is
        // the LAST block, so no later block hides a read past its end.
        const Bytes archive = concat({{0x32}, le16(1), {2}, {0x00}, pstr("T"), {0x01}, pstr("U")});
        TzxLoader t;
        const bool ok = t.load(write_file("b04.tzx",
            concat({kHeader, b10len0, b10len1, select0, group_empty, archive})));
        check("TZXB-04", "fields at the edge of a block: a 0x10 of 0 or 1 bytes is '0 bytes', 0 choices, an empty group name, and an archive count past its declared length reads the strings that fit, none beyond the file",
              ok && t.block_count() == 5 && t.block_info(0).detail == "0 bytes" &&
              t.block_info(1).detail == "0 bytes" && t.block_info(2).detail == "0 choices" &&
              t.block_info(3).detail.empty() && t.block_info(4).detail == "T");
    }
    {   // TZXB-05
        Bytes big = kHeader;
        big.insert(big.end(), TzxLoader::kMaxBlocks + 3, 0x22);
        TzxLoader t;
        const bool ok = t.load(write_file("b05.tzx", big));
        const bool last = t.select_block(TzxLoader::kMaxBlocks - 1, 0, false);
        const bool beyond = t.select_block(TzxLoader::kMaxBlocks, 0, false);
        check("TZXB-05", "a tape of more than 1 Mi blocks loads and lists only the first 1048576: the last of them can be chosen, the next cannot",
              ok && t.block_count() == 1048576 && t.blocks_truncated() && last && !beyond &&
              t.block_info(1048575).kind == "Group end" && t.block_info(1048576).kind.empty());
    }
    {   // TZXB-06
        const std::string path = write_file("b06.tzx",
            concat({kHeader, b10p(hdr(0, name10("A")), 1000), b10p(dataA, 1000), b10p(dataA, 1000)}));
        std::string bad;
        for (int mode = 0; mode < 3; ++mode) {
            TzxLoader t;
            if (!t.load(path)) { bad += " load"; continue; }
            uint64_t now = 100;
            if (mode == 1) {                       // real time, mid-block
                t.set_fast_load(false);
                t.start_playback(now);
                for (int i = 0; i < 5000; ++i) { now += 13; t.update(now); }
            } else if (mode == 2) {                // real time, held at block 1
                t.set_fast_load(false);
                t.select_block(1, now, false);
            }
            const auto before = t.deck_state(now);
            const bool a = t.select_block(t.block_count(), now, true);
            const bool b = t.select_block(SIZE_MAX, now, true);
            if (a || b || !(t.deck_state(now) == before)) bad += " mode" + std::to_string(mode);
        }
        check("TZXB-06", "choosing a block that does not exist (the count, SIZE_MAX) is refused and leaves a fast, a playing and a held deck exactly as they were",
              bad.empty(), bad);
    }
    const Bytes hdrA = hdr(3, name10("AAAA")), hdrB = hdr(3, name10("BBBB"));
    const std::string four = write_file("b07.tzx",
        concat({kHeader, b10p(hdrA, 1000), b10p(dataA, 1000), b10p(hdrB, 1000), b10p(tap_body(0xFF, {6, 7, 8, 9}), 1000)}));
    {   // TZXB-07
        Case c; c.tzx = true; c.path = four; c.flag = 0x00; c.de = 17;
        bool sel = false; size_t cur_before = 99, cur_after = 99;
        c.before = [&](Emulator& e) { sel = e.tape_select_block(2); cur_before = e.tape_current_block(); };
        c.after = [&](Emulator& e) { cur_after = e.tape_current_block(); };
        Result r = run(c, true, 30);
        check("TZXB-07", "fast mode: after choosing block 2 the trapped LD-BYTES loads block 2 (B's header), and the current block moves from 2 to 3",
              r.built && r.reached && sel && carry(r) && r.mem[1] == 'B' && cur_before == 2 && cur_after == 3,
              "sel=" + std::to_string(sel) + " name=" + std::to_string(r.mem[1]) + " cur=" +
              std::to_string(cur_before) + "->" + std::to_string(cur_after));
    }
    {   // TZXB-08
        Case c; c.tzx = true; c.path = four; c.flag = 0x00; c.de = 17;
        bool sel = false, held = false, playing = true, pilot = false; size_t cur = 99;
        c.before = [&](Emulator& e) {
            e.tzx_tape().update(e.monotonic_tstates() + 20000);          // mid-pilot of block 0
            pilot = e.tzx_tape().deck_state(e.monotonic_tstates()).phase == "pilot";
            sel = e.tape_select_block(2);
            held = e.tzx_tape().is_held();
            playing = e.tzx_tape().is_playing();
            cur = e.tape_current_block();
        };
        Result r = run(c, false, 900);
        check("TZXB-08", "real time, auto play on: choosing block 2 mid-pilot holds the deck there; the real ROM LD-BYTES then loads block 2 (B's header)",
              r.built && pilot && sel && held && !playing && cur == 2 && r.reached && carry(r) && r.mem[1] == 'B',
              "pilot=" + std::to_string(pilot) + " held=" + std::to_string(held) + " playing=" + std::to_string(playing) +
              " cur=" + std::to_string(cur) + " reached=" + std::to_string(r.reached) + " name=" + std::to_string(r.mem[1]));
    }
    {   // TZXB-09
        auto emu = std::make_unique<Emulator>();
        EmulatorConfig cfg; cfg.type = MachineType::ZX48K; cfg.rewind_buffer_frames = 0; cfg.tape_auto_play = false;
        const bool ok = emu->init(cfg) && emu->load_tzx(four, false);
        const Bytes prog = {0xF3, 0xED, 0x78, 0x18, 0xFC};             // IN A,(C); JR $-2
        for (size_t i = 0; i < prog.size(); ++i) emu->mmu().write(uint16_t(0x8000 + i), prog[i]);
        auto r = emu->cpu().get_registers();
        r.PC = 0x8000; r.SP = 0x9000; r.BC = 0xFFFE; r.IFF1 = r.IFF2 = 0;
        emu->cpu().set_registers(r);
        const bool sel = emu->tape_select_block(3);                      // a data block, flag 0xFF
        const uint64_t t_sel = emu->monotonic_tstates();
        const bool at_once = emu->tzx_tape().is_playing() && !emu->tzx_tape().is_held();
        std::vector<uint64_t> edges;
        size_t cur_in_pilot = 99;
        while (emu->monotonic_tstates() < t_sel + 9000000ULL) {
            const bool was = emu->beeper().tape_ear();
            emu->execute_single_instruction();
            if (emu->beeper().tape_ear() != was) edges.push_back(emu->monotonic_tstates());
            if (edges.size() == 100) cur_in_pilot = emu->tape_current_block();
        }
        size_t i0 = 0;
        while (i0 < edges.size() && edges[i0] <= t_sel) ++i0;
        size_t pilot = 0;
        for (size_t i = i0; i + 1 < edges.size(); ++i) {
            const int64_t d = int64_t(edges[i + 1]) - int64_t(edges[i]);
            if (d >= 2168 - 40 && d <= 2168 + 40) ++pilot; else break;
        }
        check("TZXB-09", "real time, auto play off: choosing block 3 plays it at once: 3223 pilot intervals of 2168 T-states (a data block's 3223 pulses, the last one ending at the sync edge), and the current block is 3",
              ok && sel && at_once && pilot == 3223 && cur_in_pilot == 3,
              "pilot_intervals=" + std::to_string(pilot) + " cur=" + std::to_string(cur_in_pilot));
    }
    {   // TZXB-10
        const Bytes archive = concat({{0x32}, le16(4), {1}, {0x00}, pstr("T")});
        const Bytes text = concat({{0x30}, pstr("x")});
        const std::string path = write_file("b10.tzx",
            concat({kHeader, archive, text, b10p(hdr(0, name10("A")), 1000), b10p(dataA, 1000)}));
        // Fast: the start of the tape is block 0; one trapped load (the header) moves it to 3.
        Case c; c.tzx = true; c.path = path; c.flag = 0x00; c.de = 17;
        size_t at_start = 99, after_load = 99;
        c.before = [&](Emulator& e) { at_start = e.tape_current_block(); };
        c.after = [&](Emulator& e) { after_load = e.tape_current_block(); };
        Result f = run(c, true, 30);
        // Real time: the header's DATA phase is block 2, its trailing PAUSE the next block, the end the count.
        TzxLoader t;
        const bool ok = t.load(path);
        t.set_fast_load(false);
        uint64_t now = 0;
        t.start_playback(now);
        size_t in_data = 99, in_pause = 99, at_end = 99;
        for (int i = 0; i < 4000000 && in_pause == 99; ++i) {
            now += 50; t.update(now);
            const auto d = t.deck_state(now);
            if (d.phase == "data" && d.data_pos >= 3 && in_data == 99) in_data = t.current_block();
            if (d.phase == "pause" && in_pause == 99) in_pause = t.current_block();
        }
        for (int i = 0; i < 4000000 && t.is_playing(); ++i) { now += 100000; t.update(now); }
        at_end = t.current_block();
        check("TZXB-10", "current_block(): fast 0 at the start and 3 after one trapped load; real time 2 while the header's data plays, 3 in its trailing pause, the count at the end",
              ok && f.built && at_start == 0 && after_load == 3 && in_data == 2 && in_pause == 3 &&
              at_end == 4 && at_end == t.block_count(),
              "fast " + std::to_string(at_start) + "->" + std::to_string(after_load) + " rt " +
              std::to_string(in_data) + "/" + std::to_string(in_pause) + "/" + std::to_string(at_end));
    }
    {   // TZXB-11
        const Bytes hA = hdr(0, name10("A")), hB = hdr(0, name10("B"));
        const std::string path = write_file("b11.tzx",
            concat({kHeader, concat({{0x24}, le16(3)}), b10p(hA, 100), Bytes{0x25}, b10p(hB, 100)}));
        TzxLoader t;
        const bool ok = t.load(path);
        t.set_fast_load(false);
        uint64_t now = 0;
        t.start_playback(now);
        for (int i = 0; i < 100 && t.deck_state(now).loop_count == 0; ++i) { now += 13; t.update(now); }
        const bool in_loop = t.deck_state(now).loop_count != 0;           // the loop is pending
        const bool sel = t.select_block(1, now, true);                     // A, inside the loop
        const bool cleared = t.deck_state(now).loop_count == 0;
        // Block at each pilot start: A once, then B; never A again.
        std::vector<size_t> starts;
        std::string prev = "idle";
        for (int i = 0; i < 6000000 && starts.size() < 3 && t.is_playing(); ++i) {
            now += 50; t.update(now);
            const std::string ph = t.deck_state(now).phase;
            if (ph == "pilot" && prev != "pilot") starts.push_back(t.current_block());
            prev = ph;
        }
        check("TZXB-11", "choosing a block inside a loop drops the pending repeat: the deck plays that block, then the one after the loop end, and never loops back",
              ok && in_loop && sel && cleared && starts.size() == 2 && starts[0] == 1 && starts[1] == 3,
              "starts=" + std::to_string(starts.size()) + (starts.size() > 1 ? " " + std::to_string(starts[1]) : ""));
    }
    {   // TZXB-12
        const std::string path = write_file("b12.tzx", concat({kHeader, b10p(hdr(3, name10("AAAA")), 1000)}));
        Case c; c.tzx = true; c.path = path; c.flag = 0x00; c.de = 17;
        bool ended = false, held = false, playing = true; size_t cur = 99;
        c.before = [&](Emulator& e) {
            e.tzx_tape().update(e.monotonic_tstates() + 200000000ULL);   // play the whole tape out
            ended = !e.tzx_tape().is_playing() && !e.tzx_tape().is_held();
            e.tape_rewind();
            held = e.tzx_tape().is_held();
            playing = e.tzx_tape().is_playing();
            cur = e.tape_current_block();
        };
        Result r = run(c, false, 900);
        check("TZXB-12", "Tape > Rewind of a tape played to its end puts the deck at block 0, held for auto play: a ROM LD-BYTES then loads block 0",
              r.built && ended && held && !playing && cur == 0 && r.reached && carry(r) && r.mem[1] == 'A',
              "ended=" + std::to_string(ended) + " held=" + std::to_string(held) + " cur=" + std::to_string(cur) +
              " reached=" + std::to_string(r.reached) + " name=" + std::to_string(r.mem[1]));
    }
    {   // TZXB-13
        const std::string path = write_file("b13.tzx", concat({kHeader, b10p(hdrA, 1000), b10p(dataA, 1000), b10p(hdrB, 1000), b10p(dataA, 1000)}));
        TzxLoader t;
        const bool ok = t.load(path);
        t.set_fast_load(false);
        uint64_t now = 0;
        t.start_playback(now);
        for (int i = 0; i < 2000; ++i) { now += 13; t.update(now); }
        const bool mid = t.is_playing() && !t.handover_to_fast_at_gap() && t.handover_pending();
        const bool sel = t.select_block(3, now, false);
        now += 13;
        t.update(now);
        const int block3 = static_cast<int>(kHeader.size() + b10p(hdrA, 1000).size() + b10p(dataA, 1000).size() +
                                            b10p(hdrB, 1000).size());
        const auto d = t.deck_state(now);
        check("TZXB-13", "choosing a block while a handover to fast loading is pending completes it at that block: the deck turns fast, stopped, at block 3 with nothing pending",
              ok && mid && sel && t.fast_load() && !t.is_playing() && !t.handover_pending() &&
              t.current_block() == 3 && d.fast_offset == block3,
              "fast=" + std::to_string(t.fast_load()) + " cur=" + std::to_string(t.current_block()) +
              " off=" + std::to_string(d.fast_offset) + " want=" + std::to_string(block3));
    }
    {   // TZXB-14
        const std::string path = write_file("b14.tzx", concat({kHeader, b10p(hdrA, 1000), b10p(dataA, 1000), b10p(hdrB, 1000), b10p(dataA, 1000)}));
        TzxLoader t;
        const bool ok = t.load(path);
        t.set_fast_load(false);
        uint64_t now = 0;
        t.start_playback(now);
        for (int i = 0; i < 2000; ++i) { now += 13; t.update(now); }
        const bool mid = t.is_playing() && !t.handover_to_fast_at_gap() && t.handover_pending();
        const bool sel = t.select_block(3, now, true);                  // play asked: the handover still wins
        now += 13;
        t.update(now);
        const auto d = t.deck_state(now);
        check("TZXB-14", "choosing a block to play while a handover to fast loading is pending still completes it at that block: fast, stopped, nothing pending, never played in real time",
              ok && mid && sel && t.fast_load() && !t.is_playing() && !t.is_held() && !t.handover_pending() &&
              t.current_block() == 3 && d.phase == "idle",
              "fast=" + std::to_string(t.fast_load()) + " playing=" + std::to_string(t.is_playing()) +
              " cur=" + std::to_string(t.current_block()) + " phase=" + d.phase);
    }
    {   // TZXB-15
        Case c; c.tzx = true; c.path = four; c.flag = 0x00; c.de = 17; c.auto_play = false;
        bool sel = false, playing = true, held = true; size_t cur = 99;
        c.before = [&](Emulator& e) {
            sel = e.tape_select_block(2);
            playing = e.tzx_tape().is_playing();
            held = e.tzx_tape().is_held();
            cur = e.tape_current_block();
        };
        Result r = run(c, true, 30);
        check("TZXB-15", "fast mode, auto play off: choosing block 2 leaves the deck neither playing nor held, and the trapped LD-BYTES loads block 2 (B's header)",
              r.built && r.reached && sel && !playing && !held && cur == 2 && carry(r) && r.mem[1] == 'B',
              "playing=" + std::to_string(playing) + " held=" + std::to_string(held) + " cur=" + std::to_string(cur) +
              " name=" + std::to_string(r.mem[1]));
    }
}
}


// GH #619: manual tape Play/Stop on the TZX deck, in their own functions (main() must stay under
// the wasm function-size bound, developer guide section 4.7).
//
// Oracle: FUSE 1.6.0 tape.c. tape_stop() saves the time left to the next edge and removes the edge
// event, leaves the block position alone; tape_play() re-adds the saved distance. So Stop/Play is
// a pure pause: the signal after Play is the uninterrupted signal shifted by the stopped time.
// Fast mode: the issue fixes it (Stop holds the tape, the 48K ROM LD-BYTES waits, Play serves the
// next block); the uninterrupted run through the real ROM (ldrig) is its oracle.
namespace {

struct StopPlayResult { int status = 0; int edges = 0; };   // status: 1 equal, 2 diverged, 0 setup failed

uint8_t ps_step(TzxLoader& t, uint64_t now) {
    t.set_auto_policy(false, false, true);
    return t.update(now);
}

}  // namespace

[[gnu::noinline]] static void run_play_stop_tzx_rows()
{
    const Bytes dat2 = tap_body(0xFF, {6, 7, 8, 9, 10});
    const Bytes b0 = b10(hdr_body()), b1 = b10(data_body()), b2 = b10(dat2);
    const std::string three = write_file("ps3.tzx", concat({kHeader, b0, b1, b2}));
    auto start = [](TzxLoader& t, const std::string& p) {
        t.load(p);
        t.set_fast_load(false);
        t.start_playback(100);
    };
    // Step the deck (61 T at a time) until `pred(deck, state)` holds.
    auto advance_until = [](TzxLoader& t, uint64_t& now, auto pred) {
        for (int i = 0; i < 2000000; ++i) {
            now += 61;
            ps_step(t, now);
            if (pred(t, t.deck_state(now))) return true;
        }
        return false;
    };
    auto in_block1_data = [](const TzxLoader& t, const TzxLoader::DeckState& d) {
        return d.phase == "data" && t.current_block() == 1 && d.data_pos >= 2;
    };
    // Two decks run to `pred`; B is stopped there, played D T-states later; A's levels at T equal B's at T + D.
    auto stop_play = [&](const std::string& p, auto pred, uint64_t D, int steps) {
        StopPlayResult r;
        TzxLoader a, b;
        start(a, p); start(b, p);
        uint64_t na = 100, nb = 100;
        if (!advance_until(a, na, pred) || !advance_until(b, nb, pred) || na != nb) return r;
        b.stop(nb);
        if (b.is_playing() || !b.stopped()) return r;
        b.play(nb + D);
        r.status = 1;
        uint8_t prev = ps_step(a, na);
        for (int i = 1; i <= steps; ++i) {
            const uint8_t la = ps_step(a, na + 61u * static_cast<uint64_t>(i));
            const uint8_t lb = ps_step(b, nb + D + 61u * static_cast<uint64_t>(i));
            if (la != lb) { r.status = 2; return r; }
            if (la != prev) ++r.edges;
            prev = la;
        }
        return r;
    };

    {   // TZXS-01
        const StopPlayResult r = stop_play(three, in_block1_data, 70000, 400000);
        check("TZXS-01", "Stop in the middle of block 1's data and Play 70000 T-states later: the EAR level is the uninterrupted deck's, "
                         "shifted by the stopped time, to the end of the tape (the edge times are rebased, the level is not zeroed)",
              r.status == 1 && r.edges > 200, "status=" + std::to_string(r.status) + " edges=" + std::to_string(r.edges));
    }
    {   // TZXS-02
        const StopPlayResult r = stop_play(three, [](const TzxLoader&, const TzxLoader::DeckState& d) {
            return d.playing && d.phase == "idle" && d.gap_done == 1; }, 70000, 400000);
        check("TZXS-02", "Stop inside the pause after a block and Play 70000 T-states later: the rest of the pause elapses before the next block's first edge, as in the uninterrupted deck",
              r.status == 1 && r.edges > 200, "status=" + std::to_string(r.status) + " edges=" + std::to_string(r.edges));
    }
    {   // TZXS-03
        const Bytes loop = concat({kHeader, concat({{0x24}, le16(3)}), concat({{0x12}, le16(2168), le16(100)}), {0x25}, b1});
        const std::string p = write_file("ps_loop.tzx", loop);
        const StopPlayResult r = stop_play(p, [](const TzxLoader&, const TzxLoader::DeckState& d) {
            return d.playing && d.phase == "tone" && d.loop_count > 0; }, 70000, 400000);
        check("TZXS-03", "Stop inside a 3-repeat loop of a pure tone and Play: the loop continues, the remaining repeats equal the uninterrupted deck's",
              r.status == 1 && r.edges > 200, "status=" + std::to_string(r.status) + " edges=" + std::to_string(r.edges));
    }
    {   // TZXS-04
        TzxLoader t; t.load(three); t.set_fast_load(false);
        t.select_block(1, 100, false);
        const bool held_before = t.is_held();
        t.stop(200);
        const bool masked = held_before && !t.is_held() && !t.is_playing() && !t.resume(300);
        const uint64_t tp = 5000;
        t.play(tp);
        TzxLoader c; c.load(three); c.set_fast_load(false);
        c.select_block(1, tp, true);
        bool same = t.deck_state(tp) == c.deck_state(tp);
        int edges = 0;
        uint8_t prev = 0;
        for (int i = 1; i <= 20000; ++i) {
            const uint8_t x = ps_step(t, tp + 13u * static_cast<uint64_t>(i)), y = ps_step(c, tp + 13u * static_cast<uint64_t>(i));
            if (x != y) same = false;
            if (x != prev) ++edges;
            prev = x;
        }
        check("TZXS-04", "Stop on a held deck: it reads as not held and resume() does nothing; Play starts the next block from its first pulse at the Play instant (a fresh deck positioned there)",
              masked && t.is_playing() && same && edges > 50, "edges=" + std::to_string(edges));
    }
    {   // TZXS-05
        const std::string p = write_file("ps_stop.tzx", concat({kHeader, b0, concat({{0x20}, le16(0)}), b1}));
        TzxLoader t; start(t, p);
        uint64_t now = 100;
        bool stopped_by_block = false;
        for (int i = 0; i < 600000 && !stopped_by_block; ++i) {
            now += 211;
            ps_step(t, now);
            stopped_by_block = !t.is_playing();
        }
        const bool rest = stopped_by_block && !t.is_held() && !t.stopped();
        t.play(now);
        bool plays = t.is_playing();
        for (int i = 0; i < 2000; ++i) { now += 13; ps_step(t, now); }
        check("TZXS-05", "a pause-0 stop block with auto play off leaves the deck at rest (not held); Play continues with the block after it",
              rest && plays && t.is_playing() && t.current_block() == 2,
              "rest=" + std::to_string(rest) + " block=" + std::to_string(t.current_block()));
    }
    {   // TZXS-06
        const std::string p = write_file("ps5.tzx", concat({kHeader, b1, b1, b1, b1, b1}));
        TzxLoader t; start(t, p);
        t.stop(40);                                        // 60 T before the next edge: a stale distance to rebase
        const bool sel = t.select_block(4, 200, true);
        const bool at_rest = sel && t.current_block() == 4 && !t.is_playing() && t.stopped();
        const uint64_t tp = 9000;
        t.play(tp);
        TzxLoader c; c.load(p); c.set_fast_load(false);
        c.select_block(4, tp, true);
        bool same = true;
        for (int i = 1; i <= 5000; ++i)
            if (ps_step(t, tp + 13u * static_cast<uint64_t>(i)) != ps_step(c, tp + 13u * static_cast<uint64_t>(i))) same = false;
        check("TZXS-06", "select_block(4, play) while stopped leaves the deck at block 4, not playing; Play plays block 4 from its first pulse at the Play instant",
              at_rest && same && t.is_playing() && t.current_block() == 4, "cur=" + std::to_string(t.current_block()));
    }
    {   // TZXS-07
        TzxLoader t; t.load(three);
        t.select_block(2, 100, false);                     // fast: the cursor moves to block 2
        t.stop(100);
        t.start_playback_from_fast_position(100, false);
        const auto d = t.deck_state(100);
        const bool at_rest = !t.fast_load() && !t.is_playing() && !t.is_held() && d.offset == d.fast_offset &&
                             d.phase == "idle" && t.stopped() && !d.playing;   // nothing began playing underneath
        t.play(500);
        check("TZXS-07", "start_playback_from_fast_position() while stopped puts the player at the fast cursor, not playing; Play plays that block",
              at_rest && t.is_playing() && t.current_block() == 2, "cur=" + std::to_string(t.current_block()));
    }
    {   // TZXS-08
        TzxLoader a; start(a, three);
        uint64_t na = 100;
        const bool at = advance_until(a, na, in_block1_data);
        a.stop(na);
        const auto d1 = a.deck_state(na), d2 = a.deck_state(na + 10000);
        const bool frozen = d1.edge_in == d2.edge_in && d1.edge_in >= 0;
        const uint64_t shift = 123457, D = 70000;
        TzxLoader b; b.load(three); b.set_fast_load(false);
        std::string why;
        const bool restored = b.restore_deck(d1, na + shift, why);
        b.stop(na + shift);
        a.play(na + D);
        b.play(na + shift + D);
        bool same = true;
        int edges = 0;
        uint8_t prev = ps_step(a, na + D);
        for (int i = 1; i <= 100000; ++i) {
            const uint64_t t = na + D + 61u * static_cast<uint64_t>(i);
            const uint8_t la = ps_step(a, t), lb = ps_step(b, t + shift);
            if (la != lb) same = false;
            if (la != prev) ++edges;
            prev = la;
        }
        check("TZXS-08", "a stopped deck's deck_state() holds the frozen distance to the next edge (equal for save instants 10000 T apart); restored onto a re-based clock, stopped and played, it returns the original's levels",
              at && frozen && restored && same && edges > 50, why + " edges=" + std::to_string(edges));
    }
    {   // TZXS-09
        TzxLoader t; start(t, three);
        uint64_t now = 100;
        const bool at = advance_until(t, now, in_block1_data);
        t.stop(now);
        const bool imm = t.handover_to_fast_at_gap();
        const bool pending = !imm && t.handover_pending() && !t.fast_load();
        t.play(now + 1000);
        now += 1000;
        for (int i = 0; i < 400000 && !t.fast_load(); ++i) { now += 61; ps_step(t, now); }
        const auto d = t.deck_state(now);
        const int block2 = static_cast<int>(kHeader.size() + b0.size() + b1.size());
        check("TZXS-09", "a handover to fast loading asked of a deck stopped mid-block waits (the stopped deck is still playing underneath); after Play the block finishes in real time and the fast cursor lands on the NEXT block",
              at && pending && t.fast_load() && !t.is_playing() && d.fast_offset == block2 && !t.handover_pending(),
              "fast_offset=" + std::to_string(d.fast_offset) + " want=" + std::to_string(block2));
    }
    {   // TZXS-10
        TzxLoader a, b; start(a, three); start(b, three);
        uint64_t na = 100, nb = 100;
        const bool at = advance_until(a, na, in_block1_data) && advance_until(b, nb, in_block1_data);
        b.stop(nb);
        TzxLoader m(std::move(b));
        TzxLoader n;
        n = std::move(m);
        const bool kept = n.stopped() && !n.is_playing();
        const uint64_t D = 70000;
        n.play(nb + D);
        bool same = true;
        for (int i = 1; i <= 50000; ++i)
            if (ps_step(a, na + 61u * static_cast<uint64_t>(i)) != ps_step(n, nb + D + 61u * static_cast<uint64_t>(i))) same = false;
        check("TZXS-10", "a stopped mid-block loader moved by constructor and by assignment keeps its Stop and, played, the original's levels",
              at && kept && same && n.is_playing());
    }
    {   // TZXS-11
        TzxLoader a; start(a, three);
        uint64_t na = 100;
        const bool at = advance_until(a, na, in_block1_data);
        auto ds = a.deck_state(na);
        ds.edge_in = -500;                                 // hostile: the next edge "already fired"
        TzxLoader b; b.load(three); b.set_fast_load(false);
        std::string why;
        const bool restored = b.restore_deck(ds, na, why);
        b.stop(na);
        b.play(na + 7);
        const auto d = b.deck_state(na + 7);
        check("TZXS-11", "a stopped deck restored with a negative edge distance gets 0 (the edge fires at the first update after Play), no unsigned wrap",
              at && restored && d.edge_in == 0 && b.is_playing(), why + " edge_in=" + std::to_string(d.edge_in));
    }
}

static std::unique_ptr<Emulator> ps_emu(bool auto_play = true)
{
    auto e = std::make_unique<Emulator>();
    EmulatorConfig cfg;
    cfg.type = MachineType::ZX48K;
    cfg.rewind_buffer_frames = 0;
    cfg.sd_card_image = ldrig::sd_image();
    cfg.sd_card_readonly = true;
    cfg.tape_auto_play = auto_play;
    if (!e->init(cfg)) return nullptr;
    // A guest that does nothing: JR $ at 0x8000, interrupts off, so frames only run the deck.
    e->mmu().write(0x8000, 0x18); e->mmu().write(0x8001, 0xFE);
    auto r = e->cpu().get_registers();
    r.PC = 0x8000; r.SP = 0x9000; r.IFF1 = r.IFF2 = 0;
    e->cpu().set_registers(r);
    return e;
}

// Serve the next block of a fast TZX to IX = 0xA000, DE = 5.
static void ps_serve(Emulator& e)
{
    auto r = e.cpu().get_registers();
    r.AF2 = 0xFF01; r.IX = 0xA000; r.DE = 5; r.AF = 0;
    e.cpu().set_registers(r);
    e.tzx_tape().handle_ld_bytes_trap(e);
}

[[gnu::noinline]] static void run_play_stop_tzx_rom_rows()
{
    using namespace ldrig;
    const Bytes d1 = tap_body(0xFF, {1, 2, 3, 4, 5});
    const Bytes d2 = tap_body(0xFF, {6, 7, 8, 9, 10});
    const Bytes d3 = tap_body(0xFF, {11, 12, 13, 14, 15});
    const std::string three = write_file("psr3.tzx", concat({kHeader, b10(d1), b10(d2), b10(d3)}));
    const uint16_t jr = static_cast<uint16_t>(0x8000 + caller(Case{}).size());

    {   // TPS-02
        Case c; c.tzx = true; c.path = three; c.prefill = Bytes(5, 0xEE);
        const Result base = run(c, true, 30);
        bool waited = false;
        Case s = c;
        s.before = [](Emulator& e) { e.tape_stop(); };
        s.each_frame = [&](Emulator& e, int f) {
            if (f == 98)
                waited = e.cpu().pc() != jr && e.mmu().peek(0xA000) == 0xEE && e.tape_current_block() == 0 &&
                         e.tzx_tape().stopped();
            if (f == 99) e.tape_play();
        };
        const Result r = run(s, true, 130);
        std::string why;
        check("TPS-02", "TZX fast: a stopped deck makes the ROM LD-BYTES wait (100 frames: memory untouched, block 0 still next, the trap did not fire); "
                        "Play, and the load completes with the state of the uninterrupted fast load",
              base.reached && r.built && waited && r.reached && same_state(r, base, &why) && r.mem[0] == 1, why);
    }
    {   // TPS-04
        Case c; c.tzx = true; c.path = three;
        const Result base = run(c, false, 400);
        bool still = false;
        Case s = c;
        s.before = [](Emulator& e) { e.tape_stop(); };
        s.each_frame = [&](Emulator& e, int f) {
            if (f == 98) still = e.tzx_tape().stopped() && !e.tzx_tape().is_playing() && !e.tzx_tape().is_held();
            if (f == 99) e.tape_play();
        };
        const Result r = run(s, false, 500);
        std::string why;
        check("TPS-04", "TZX real time, auto play on: a Stop before the leader is not undone by auto play (100 frames of the ROM polling: still stopped, not playing, not held); "
                        "Play, and the load completes with the state of the uninterrupted real-time load",
              base.reached && r.built && still && r.reached && same_state(r, base, &why) && r.mem[0] == 1, why);
    }
    {   // TPS-05Z
        Case c; c.tzx = true; c.path = three; c.auto_play = false;
        const Result base = run(c, false, 400);
        bool still = false;
        Case s = c;
        s.each_frame = [&](Emulator& e, int f) {
            if (f == 30) e.tape_stop();                 // about 1000 pilot pulses in
            if (f == 79)
                still = e.tzx_tape().stopped() && !e.tzx_tape().is_playing() &&
                        e.tzx_tape().deck_state(e.monotonic_tstates()).phase == "pilot";
            if (f == 80) e.tape_play();
        };
        const Result r = run(s, false, 500);
        std::string why;
        check("TPS-05Z", "TZX real time, auto play off: Stop in the pilot, 50 frames, Play: the ROM re-synchronises on the rest of the pilot and the load completes with the uninterrupted state",
              base.reached && r.built && still && r.reached && same_state(r, base, &why) && r.mem[0] == 1, why);
    }
    {   // TPS-06Z
        std::string bad;
        for (int mode = 0; mode < 3; ++mode) {          // fast, real time auto on, real time auto off
            Case c; c.tzx = true; c.path = three; c.auto_play = mode != 2; c.prefill = Bytes(5, 0xEE);
            bool at_rest = false;
            c.before = [&](Emulator& e) {
                e.tape_stop();
                const bool ok = e.tape_select_block(1);
                at_rest = ok && e.tape_current_block() == 1 && e.tzx_tape().stopped() &&
                          !e.tzx_tape().is_playing() && !e.tzx_tape().is_held();
            };
            bool waited = false;
            c.each_frame = [&](Emulator& e, int f) {
                if (f == 48) waited = e.cpu().pc() != jr && e.mmu().peek(0xA000) == 0xEE && e.tzx_tape().stopped();
                if (f == 49) e.tape_play();
            };
            const Result r = run(c, mode == 0, 450);
            if (!(r.built && at_rest && waited && r.reached && carry(r) && r.mem[0] == 6))
                bad += " mode" + std::to_string(mode) + " mem0=" + std::to_string(r.mem.empty() ? -1 : r.mem[0]);
        }
        check("TPS-06Z", "tape_select_block(1) while stopped on a TZX (fast, real time auto on, real time auto off): at block 1, stopped, not playing, not held; "
                         "the ROM does not load until Play, then loads block 1 (the second block's 6..10)",
              bad.empty(), bad);
    }
}

[[gnu::noinline]] static void run_play_stop_tzx_emulator_rows()
{
    const Bytes d1 = tap_body(0xFF, {1, 2, 3, 4, 5});
    const Bytes d2 = tap_body(0xFF, {6, 7, 8, 9, 10});
    const Bytes d3 = tap_body(0xFF, {11, 12, 13, 14, 15});
    const Bytes b0 = b10(d1), b1 = b10(d2);
    const std::string three = write_file("pse3.tzx", concat({kHeader, b0, b1, b10(d3)}));
    using S = Emulator::TapeDeckState;

    {   // TPS-09Z
        // Fast deck, two blocks served, Tape > Fast Load unchecked, auto play off: block 2 plays in real time
        // from its first pulse (the levels of a fresh deck positioned there).
        auto a = ps_emu(false);
        const bool oka = a && a->load_tzx(three, true);
        ps_serve(*a); ps_serve(*a);
        const uint64_t now = a->monotonic_tstates();
        a->set_tape_fast_load(false);
        TzxLoader ref; ref.load(three); ref.set_fast_load(false);
        ref.select_block(2, now, true);
        bool same = true;
        int edges = 0;
        uint8_t prev = 0;
        for (int i = 1; i <= 5000; ++i) {
            const uint8_t x = ps_step(a->tzx_tape(), now + 100u * static_cast<uint64_t>(i)),
                          y = ps_step(ref, now + 100u * static_cast<uint64_t>(i));
            if (x != y) same = false;
            if (x != prev) ++edges;
            prev = x;
        }
        const bool plays = oka && !a->tzx_tape().fast_load() && a->tzx_tape().is_playing() && same && edges > 50;
        auto b = ps_emu(true);
        const bool okb = b && b->load_tzx(three, true);
        ps_serve(*b); ps_serve(*b);
        b->set_tape_fast_load(false);
        const bool waits = okb && b->tzx_tape().is_held() && !b->tzx_tape().is_playing() && b->tape_current_block() == 2 &&
                           b->tape_deck_state() == S::Waiting;
        auto c = ps_emu(false);
        const bool okc = c && c->load_tzx(three, true);
        ps_serve(*c); ps_serve(*c);
        c->tape_stop();
        c->set_tape_fast_load(false);
        const bool at_rest = okc && c->tzx_tape().stopped() && !c->tzx_tape().is_playing() && c->tape_current_block() == 2;
        c->tape_play();
        const bool plays_c = c->tzx_tape().is_playing() && c->tape_current_block() == 2;
        check("TPS-09Z", "Tape > Fast Load unchecked mid-tape (two blocks served): auto play off plays block 2 in real time from its first pulse (not block 0), auto play on holds it there; "
                         "stopped first, the deck stays stopped at block 2 and Play plays it",
              plays && waits && at_rest && plays_c,
              std::to_string(plays) + std::to_string(waits) + std::to_string(at_rest) + std::to_string(plays_c));
    }
    {   // TPS-10
        const int block2 = static_cast<int>(kHeader.size() + b0.size() + b1.size());
        auto to_mid_block1 = [&](Emulator& e) {
            for (int i = 0; i < 600; ++i) {
                e.run_frame();
                if (e.tape_current_block() == 1 && e.tzx_tape().deck_state(e.monotonic_tstates()).phase == "data") return true;
            }
            return false;
        };
        auto e = ps_emu(false);
        const bool ok = e && e->load_tzx(three, false) && to_mid_block1(*e);
        e->set_tape_fast_load(true);
        const bool pending = e->tzx_tape().handover_pending() && e->tzx_tape().is_playing() && !e->tzx_tape().fast_load();
        for (int i = 0; i < 600 && !e->tzx_tape().fast_load(); ++i) e->run_frame();
        const auto d = e->tzx_tape().deck_state(e->monotonic_tstates());
        const bool cursor = e->tzx_tape().fast_load() && !e->tzx_tape().is_playing() && d.fast_offset == block2;
        e->mmu().write(0xA000, 0xEE);
        ps_serve(*e);
        const bool served = e->mmu().peek(0xA000) == 11;     // block 2's payload, not block 0's
        auto f = ps_emu(false);
        const bool okf = f && f->load_tzx(three, false) && to_mid_block1(*f);
        f->set_tape_fast_load(true);
        f->set_tape_fast_load(false);
        const bool back = okf && !f->tzx_tape().handover_pending() && !f->tzx_tape().fast_load() && f->tzx_tape().is_playing();
        check("TPS-10", "Tape > Fast Load checked while a TZX plays block 1: the block finishes in real time, then the fast cursor stands on block 2 and the trap serves it (not block 0); "
                        "unchecked again before the gap, the deck stays real time",
              ok && pending && cursor && served && back,
              std::string(ok ? "" : " ok") + (pending ? "" : " pending") + (cursor ? "" : " cursor") + (served ? "" : " served") + (back ? "" : " back"));
    }
    {   // TPS-12Z
        auto e = ps_emu();
        const bool ok = e && e->load_tzx(three, true);
        ps_serve(*e);
        e->tape_stop();
        e->rzx_suspend_tape_traps();
        const auto d = e->tzx_tape().deck_state(e->monotonic_tstates());
        const bool real = !e->tzx_tape().fast_load() && e->tzx_tape().stopped() && !e->tzx_tape().is_playing() &&
                          d.offset == d.fast_offset && e->tape_current_block() == 1;
        e->tape_play();
        check("TPS-12Z", "an RZX recording starting under a stopped fast TZX deck makes it real time at its block, still stopped and not playing; Play plays that block",
              ok && real && e->tzx_tape().is_playing() && e->tape_current_block() == 1);
    }
    {   // TPS-14Z
        auto e = ps_emu(false);
        e->load_tzx(three, false);
        const bool playing = e->tape_deck_state() == S::Playing;
        e->tape_stop();
        const bool stopped = e->tape_deck_state() == S::Stopped;
        e->load_tzx(three, true);
        const bool fast = e->tape_deck_state() == S::Fast;
        ps_serve(*e); ps_serve(*e); ps_serve(*e);
        const bool end_fast = e->tape_deck_state() == S::End;
        auto w = ps_emu(true);
        w->load_tzx(three, false);
        w->tape_select_block(1);
        const bool waiting = w->tape_deck_state() == S::Waiting;
        auto o = ps_emu(false);
        o->load_tzx(three, false);
        o->tzx_tape().set_auto_policy(false, false, true);
        o->tzx_tape().update(o->monotonic_tstates() + 400000000ULL);   // play the whole tape out
        const bool end_rt = o->tape_deck_state() == S::End;
        check("TPS-14Z", "tape_deck_state() on a TZX: Playing, Stopped, Fast, End (a fast deck at its end, a real-time deck played out) and Waiting (held by auto play)",
              playing && stopped && fast && end_fast && waiting && end_rt,
              std::string(playing ? "" : " playing") + (stopped ? "" : " stopped") + (fast ? "" : " fast") +
              (end_fast ? "" : " end_fast") + (waiting ? "" : " waiting") + (end_rt ? "" : " end_rt"));
    }
    {   // TPS-15Z
        auto e = ps_emu(false);
        e->load_tzx(three, false);
        e->tape_toggle_play();
        const bool a = e->tape_deck_state() == S::Stopped;
        e->tape_toggle_play();
        const bool b = e->tape_deck_state() == S::Playing;
        auto w = ps_emu(true);
        w->load_tzx(three, false);
        w->tape_select_block(1);
        w->tape_toggle_play();
        const bool c = w->tape_deck_state() == S::Stopped;
        w->tape_toggle_play();
        const bool d = w->tape_deck_state() == S::Playing;
        auto f = ps_emu(false);
        f->load_tzx(three, true);
        f->tape_toggle_play();
        const bool g = f->tape_deck_state() == S::Stopped;
        f->tape_toggle_play();
        const bool h = f->tape_deck_state() == S::Fast;
        check("TPS-15Z", "tape_toggle_play() on a TZX: Playing -> Stopped -> Playing; Waiting -> Stopped -> Playing; Fast -> Stopped -> Fast",
              a && b && c && d && g && h,
              std::string(a ? "" : " a") + (b ? "" : " b") + (c ? "" : " c") + (d ? "" : " d") + (g ? "" : " g") + (h ? "" : " h"));
    }
}

int main(int argc, char** argv) {
    std::printf("TZX container validation tests\n");
    std::printf("===============================================\n\n");

    bool keep = false;
    if (argc == 3 && std::strcmp(argv[1], "--keep-fixtures") == 0) {
        g_root = argv[2];
        keep = true;
    } else {
        g_root = std::filesystem::temp_directory_path() /
                 ("jnext-tzx-loader-test-" + std::to_string(static_cast<long>(::getpid())));
    }
    std::error_code ec;
    if (!keep) std::filesystem::remove_all(g_root, ec);
    std::filesystem::create_directories(g_root, ec);

    std::ostringstream log_out;
    auto log_sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(log_out);
    log_sink->set_pattern("%l %v");
    Log::emulator()->sinks().push_back(log_sink);

    const Bytes valid = concat({kHeader, b10(hdr_body()), b10(data_body())});

    // TZXC-01 — the positive control every rejection is measured against.
    {
        const Loaded l = load_bytes("valid.tzx", valid);
        check("TZXC-01", "a well-formed two-block TZX loads",
              l.ok && l.is_loaded, detail(l));
    }

    // TZXC-02 — the reported defect: a random file named .tzx.
    {
        Bytes bytes(300);
        uint32_t x = 12345;
        for (auto& b : bytes) { x = x * 1103515245u + 12345u; b = static_cast<uint8_t>(x >> 16); }
        const Loaded l = load_bytes("random.tzx", bytes);
        check("TZXC-02", "300 random bytes are refused (libspectrum SIGNATURE)",
              !l.ok && !l.is_loaded, detail(l));
    }

    // TZXC-03 — a TAP file renamed .tzx. ZOT used to play it as TAP data;
    // libspectrum reads a .tzx as TZX and refuses it.
    {
        const Bytes hdr = hdr_body();
        const Bytes dat = data_body();
        const Bytes tap = concat({le16(static_cast<uint32_t>(hdr.size())), hdr,
                                  le16(static_cast<uint32_t>(dat.size())), dat});
        const Loaded l = load_bytes("tapcontent.tzx", tap);
        check("TZXC-03", "TAP content without the TZX signature is refused (libspectrum SIGNATURE)",
              !l.ok && !l.is_loaded, detail(l));
    }

    // TZXC-04 — a truncated tape: the second block cut short.
    {
        Bytes bytes = valid;
        bytes.resize(bytes.size() - 3);
        const Loaded l = load_bytes("truncated.tzx", bytes);
        check("TZXC-04", "a block running past end of file rejects the whole tape "
              "(libspectrum CORRUPT)", !l.ok && !l.is_loaded, detail(l));
    }

    // TZXC-05 — the 10-byte header and nothing else: libspectrum reads it but
    // finds no tape in it, the verdict TapLoader gives an empty .tap (TAPC-05).
    {
        const Loaded l = load_bytes("hdronly.tzx", kHeader);
        check("TZXC-05", "a header with no blocks is refused (libspectrum: no tape present)",
              !l.ok && !l.is_loaded, detail(l));
    }

    // TZXC-06/07 — too short for the header.
    {
        const Loaded l = load_bytes("nine.tzx", Bytes(kHeader.begin(), kHeader.begin() + 9));
        check("TZXC-06", "9 bytes (signature + one version byte) are refused (libspectrum CORRUPT)",
              !l.ok && !l.is_loaded, detail(l));
    }
    {
        const Loaded l = load_bytes("empty.tzx", {});
        check("TZXC-07", "an empty file is refused (libspectrum CORRUPT)",
              !l.ok && !l.is_loaded, detail(l));
    }

    // TZXC-08 — complete blocks, then a lone block ID with no body.
    {
        const Loaded l = load_bytes("trailing.tzx", concat({valid, {0x10}}));
        check("TZXC-08", "a stray block ID after the last block is refused (libspectrum CORRUPT)",
              !l.ok && !l.is_loaded, detail(l));
    }

    // TZXC-09 — a bad checksum inside a complete block is not a container error.
    {
        const Loaded l = load_bytes("badsum.tzx",
                                    concat({kHeader, b10(hdr_body(false)), b10(data_body())}));
        check("TZXC-09", "a bad checksum in a complete block still loads", l.ok && l.is_loaded,
              detail(l));
    }

    // TZXC-10 — the rejection is one error line naming the file and the reason.
    {
        log_out.str("");
        Bytes bytes = valid;
        bytes.resize(bytes.size() - 3);
        TzxLoader t;
        const bool ok = t.load(write_file("reason.tzx", bytes));
        const std::string log = log_out.str();
        check("TZXC-10", "a rejected TZX logs an error naming the file and the overrun block",
              !ok && log.find("error TZX: '") != std::string::npos &&
              log.find("reason.tzx' is not a valid TZX file: block 1 (ID $10) at offset 34 "
                       "runs past the end of the file") != std::string::npos,
              log);
    }

    // TZXC-11 — a refused load leaves a loader that already holds a tape
    // holding it.
    {
        TzxLoader t;
        const bool first = t.load(write_file("keep-good.tzx", valid));
        const bool second = t.load(write_file("keep-bad.tzx", Bytes(40, 0xAA)));
        check("TZXC-11", "a refused load() keeps the tape the loader already had",
              first && !second && t.is_loaded() && t.filename() == "keep-good.tzx",
              "filename=" + t.filename());
    }

    // TZXC-12 — Emulator::load_tzx(), the path --load and the GUI Tape menu
    // take: refused, and the tape already in the player stays.
    {
        auto emu = std::make_unique<Emulator>();
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        const bool init_ok = emu->init(cfg);
        const bool good_ok = init_ok && emu->load_tzx(write_file("player-good.tzx", valid));
        const bool bad_ok = emu->load_tzx(write_file("player-bad.tzx", Bytes(64, 0x11)));
        char buf[96];
        std::snprintf(buf, sizeof(buf), "init=%d good=%d bad=%d loaded=%d name=%s",
                      init_ok ? 1 : 0, good_ok ? 1 : 0, bad_ok ? 1 : 0,
                      emu->tzx_tape().is_loaded() ? 1 : 0,
                      emu->tzx_tape().filename().c_str());
        check("TZXC-12", "Emulator::load_tzx refuses a malformed tape; the loaded one stays",
              good_ok && !bad_ok && emu->tzx_tape().is_loaded() &&
              emu->tzx_tape().filename() == "player-good.tzx", buf);
    }

    // TZXC-13 — a $19 generalised-data block whose parts do not add up to its
    // declared length (one extra byte inside it): libspectrum's "sanity check
    // failed".
    {
        // pause 0, TOTP 0, NPP 0, ASP 0, TOTD 8, NPD 1, ASD 2, table 2x(1+2),
        // one data byte: 14 + 6 + 1 = 21; declare 22 and carry 22 bytes.
        const Bytes body = concat({le16(0), le32(0), {0, 0}, le32(8), {1, 2},
                                   {0}, le16(855), {0}, le16(1710), {0xA5}, {0x00}});
        const Loaded l = load_bytes("gdb-inconsistent.tzx",
                                    concat({kHeader, {0x19}, le32(22), body}));
        check("TZXC-13", "a $19 block whose parts fall short of its declared length is "
              "refused (libspectrum CORRUPT, sanity check)", !l.ok && !l.is_loaded, detail(l));
    }

    // TZXC-14 — the two blocks with no body at all, group end ($22) and loop
    // end ($25), closing the group and loop they belong to.
    {
        const Loaded l = load_bytes("group-loop.tzx",
            concat({kHeader, {0x21}, pstr("grp"), b10(hdr_body()), {0x22},
                    {0x24}, le16(2), b10(data_body()), {0x25}}));
        check("TZXC-14", "group end ($22) and loop end ($25), which have no body, load",
              l.ok && l.is_loaded, detail(l));
    }

    // TZXC-15 — a header followed only by a $5A glue block: libspectrum skips
    // the glue without appending a block, so it too finds no tape.
    {
        const Loaded l = load_bytes("glue-only.tzx",
            concat({kHeader, {0x5A}, str("XTape!"), {0x1A, 0x01, 0x14}}));
        check("TZXC-15", "a header plus only a $5A glue block is refused "
              "(libspectrum: no tape present)", !l.ok && !l.is_loaded, detail(l));
    }

    // TZXC-20..59 — every block type libspectrum implements, complete (loads)
    // and cut one byte short (refused).
    const Bytes gdb_body = concat({le16(0), le32(0), {0, 0}, le32(8), {1, 2},
                                   {0}, le16(855), {0}, le16(1710), {0xA5}});
    const BlockCase cases[] = {
        {"TZXC-20", "TZXC-21", "10-standard", b10(hdr_body())},
        {"TZXC-22", "TZXC-23", "11-turbo",
         concat({{0x11}, le16(2168), le16(667), le16(735), le16(855), le16(1710),
                 le16(3223), {8}, le16(1000), le24(7), data_body()})},
        {"TZXC-24", "TZXC-25", "12-tone", concat({{0x12}, le16(2168), le16(10)})},
        {"TZXC-26", "TZXC-27", "13-pulses", concat({{0x13, 2}, le16(667), le16(735)})},
        {"TZXC-28", "TZXC-29", "14-puredata",
         concat({{0x14}, le16(855), le16(1710), {8}, le16(1000), le24(7), data_body()})},
        {"TZXC-30", "TZXC-31", "15-direct",
         concat({{0x15}, le16(79), le16(0), {8}, le24(4), {0xAA, 0x55, 0xAA, 0x55}})},
        {"TZXC-32", "TZXC-33", "19-generalised",
         concat({{0x19}, le32(static_cast<uint32_t>(gdb_body.size())), gdb_body})},
        {"TZXC-34", "TZXC-35", "20-pause", concat({{0x20}, le16(1000)})},
        {"TZXC-36", "TZXC-37", "21-group", concat({{0x21}, pstr("group")})},
        {"TZXC-38", "TZXC-39", "23-jump", concat({{0x23}, le16(1)})},
        {"TZXC-40", "TZXC-41", "24-loop", concat({{0x24}, le16(2)})},
        {"TZXC-42", "TZXC-43", "28-select",
         concat({{0x28}, le16(7), {1}, le16(1), pstr("abc")})},
        {"TZXC-44", "TZXC-45", "2a-stop48", concat({{0x2A}, le32(0)})},
        {"TZXC-46", "TZXC-47", "2b-level", concat({{0x2B}, le32(1), {1}})},
        {"TZXC-48", "TZXC-49", "30-comment", concat({{0x30}, pstr("comment")})},
        {"TZXC-50", "TZXC-51", "31-message", concat({{0x31, 5}, pstr("msg")})},
        {"TZXC-52", "TZXC-53", "32-archive",
         concat({{0x32}, le16(11), {2, 0x00}, pstr("Game"), {0x02}, pstr("Me")})},
        {"TZXC-54", "TZXC-55", "33-hardware", concat({{0x33, 1, 0x00, 0x03, 0x01}})},
        {"TZXC-56", "TZXC-57", "35-custom",
         concat({{0x35}, str("CUSTOMINFO      "), le32(2), {'x', 'y'}})},
        {"TZXC-58", "TZXC-59", "5a-glue", concat({{0x5A}, str("XTape!"), {0x1A, 0x01, 0x14}})},
    };
    for (const auto& c : cases) {
        const std::string n = c.name;
        const Loaded ok = load_bytes(n + "-ok.tzx", concat({kHeader, c.block, b10(data_body())}));
        check(c.id_ok, (n + ": complete block, then a data block, loads").c_str(),
              ok.ok && ok.is_loaded, detail(ok));
        Bytes cut = concat({kHeader, c.block});
        cut.pop_back();
        const Loaded bad = load_bytes(n + "-cut.tzx", cut);
        check(c.id_cut, (n + ": one byte short at end of file is refused").c_str(),
              !bad.ok && !bad.is_loaded, detail(bad));
    }

    // TZXC-60..99 — the block IDs libspectrum does NOT implement. Here jnext
    // deliberately accepts more than that library (which refuses them all,
    // LIBSPECTRUM_ERROR_UNKNOWN): the TZX specification defines each with a
    // length formula, and gives every later ID one by its General Extension
    // Rule, so such a block is valid when its length fields fit the file —
    // and refused, like any block, when they do not. The player cannot play
    // any of them and skips each, so the blocks after it still load, fast or
    // in real time. Oracle: the TZX specification
    // (worldofspectrum.net/TZXformat.html), the "length:" of each block.
    // (The $19 rows: libspectrum does implement $19 — TZXC-32/33 — but the
    // player does not; it used to stop playback there.)
    struct Rare {
        const char* id_ok; const char* id_cut; const char* id_fast; const char* id_real;
        const char* name; Bytes block;
    };
    const Rare rare[] = {
        // $16/$17: the DWORD is the WHOLE block's length, itself included.
        {"TZXC-60", "TZXC-70", "TZXC-80", "TZXC-90", "16-c64rom",
         concat({{0x16}, le32(8), {1, 2, 3, 4}})},
        {"TZXC-61", "TZXC-71", "TZXC-81", "TZXC-91", "17-c64turbo",
         concat({{0x17}, le32(6), {1, 2}})},
        {"TZXC-62", "TZXC-72", "TZXC-82", "TZXC-92", "18-csw",          // [00..03]+04
         concat({{0x18}, le32(4), {1, 2, 3, 4}})},
        {"TZXC-63", "TZXC-73", "TZXC-83", "TZXC-93", "26-call",         // [00,01]*02+02
         concat({{0x26}, le16(2), le16(1), le16(1)})},
        {"TZXC-64", nullptr,   "TZXC-84", "TZXC-94", "27-return",       // 00
         Bytes{0x27}},
        {"TZXC-65", "TZXC-75", "TZXC-85", "TZXC-95", "34-emuinfo",      // 08
         concat({{0x34}, Bytes(8, 0x11)})},
        {"TZXC-66", "TZXC-76", "TZXC-86", "TZXC-96", "40-snapshot",     // [01,02,03]+04
         concat({{0x40, 0x00}, le24(3), {1, 2, 3}})},
        {"TZXC-67", "TZXC-77", "TZXC-87", "TZXC-97", "5b-unknown",      // extension rule
         concat({{0x5B}, le32(3), {1, 2, 3}})},
        {nullptr,   nullptr,   "TZXC-88", "TZXC-98", "19-generalised",
         concat({{0x19}, le32(static_cast<uint32_t>(gdb_body.size())), gdb_body})},
    };
    // The fast-load path: the ROM LD-BYTES trap, run for the header block and
    // then the data block; true when the second one delivers the data's bytes.
    auto fast_load_reaches_data = [&](const std::string& path) {
        auto emu = std::make_unique<Emulator>();
        EmulatorConfig cfg;
        cfg.type = MachineType::ZX48K;
        cfg.rewind_buffer_frames = 0;
        TzxLoader t;
        if (!emu->init(cfg) || !t.load(path)) return false;
        auto trap = [&](uint16_t af, uint16_t ix, uint16_t de) {
            Z80Registers r = emu->cpu().get_registers();
            r.AF2 = af; r.IX = ix; r.DE = de; r.SP = 0x9000;   // LD-BREAK: flag/mode in AF'
            emu->mmu().write(0x9000, 0x34);
            emu->mmu().write(0x9001, 0x12);
            emu->cpu().set_registers(r);
            return t.handle_ld_bytes_trap(*emu) && (emu->cpu().get_registers().AF & 1) != 0;
        };
        const bool hdr = trap(0x0001, 0x8000, 17);   // flag $00, LOAD
        const bool dat = trap(0xFF01, 0x8100, 5);    // flag $FF, LOAD
        bool bytes = true;
        for (int i = 0; i < 5; ++i)
            bytes = bytes && emu->mmu().read(static_cast<uint16_t>(0x8100 + i)) == i + 1;
        return hdr && dat && bytes;
    };
    // The real-time path: EAR edges the player produces in the first 20000
    // T-states. The $12 tone after the block under test gives ten.
    auto realtime_edges = [&](const std::string& path) {
        TzxLoader t;
        if (!t.load(path)) return -1;
        t.start_playback(0);
        uint8_t last = t.update(0);
        int edges = 0;
        for (uint64_t c = 100; c <= 20000; c += 100) {
            const uint8_t l = t.update(c);
            edges += (l != last) ? 1 : 0;
            last = l;
        }
        return edges;
    };
    const Bytes tone = concat({{0x12}, le16(1000), le16(10)});
    for (const auto& r : rare) {
        const std::string n = r.name;
        if (r.id_ok) {
            const Loaded ok = load_bytes(n + "-ok.tzx", concat({kHeader, r.block, b10(data_body())}));
            check(r.id_ok, (n + ": accepted when its TZX-spec length fits the file (libspectrum "
                                "refuses it: UNKNOWN), and the walk lands on the next block").c_str(),
                  ok.ok && ok.is_loaded, detail(ok));
        }
        if (r.id_cut) {
            Bytes cut = concat({kHeader, r.block});
            cut.pop_back();
            const Loaded bad = load_bytes(n + "-cut.tzx", cut);
            check(r.id_cut, (n + ": one byte short at end of file is refused").c_str(),
                  !bad.ok && !bad.is_loaded, detail(bad));
        }
        const std::string fast = write_file(n + "-fast.tzx",
            concat({kHeader, b10(hdr_body()), r.block, b10(data_body())}));
        check(r.id_fast, (n + ": fast load skips it — the data block after it still loads "
                              "through the LD-BYTES trap").c_str(),
              fast_load_reaches_data(fast));
        const int edges = realtime_edges(write_file(n + "-real.tzx", concat({kHeader, r.block, tone})));
        check(r.id_real, (n + ": real-time playback skips it — the tone after it still plays").c_str(),
              edges >= 9, "edges=" + std::to_string(edges));
    }
    // TZXC-112..130 (GH #418) — the fast-load skip of every non-data block that
    // next_data_block() steps over by a size of its own: a hdr block, the block
    // under test (well-formed, its length fields > 0 where it has any), then a
    // data block; the LD-BYTES trap must serve the data block's bytes, so a skip
    // one byte long or short, or a guard that stops early, fails its row.
    // Oracle: the TZX v1.20 block layouts (worldofspectrum.net/TZXformat.html),
    // the same fixtures TZXC-20..59 load. $19 is TZXC-88 above.
    struct FastCase { const char* id; const char* name; Bytes block; };
    const FastCase fast_cases[] = {
        {"TZXC-112", cases[2].name, cases[2].block},
        {"TZXC-113", cases[3].name, cases[3].block},
        {"TZXC-114", cases[4].name, cases[4].block},
        {"TZXC-115", cases[5].name, cases[5].block},
        {"TZXC-116", cases[7].name, cases[7].block},
        {"TZXC-117", cases[8].name, cases[8].block},
        {"TZXC-118", cases[9].name, cases[9].block},
        {"TZXC-119", cases[10].name, cases[10].block},
        {"TZXC-120", cases[11].name, cases[11].block},
        {"TZXC-121", cases[12].name, cases[12].block},
        {"TZXC-122", cases[13].name, cases[13].block},
        {"TZXC-123", cases[14].name, cases[14].block},
        {"TZXC-124", cases[15].name, cases[15].block},
        {"TZXC-125", cases[16].name, cases[16].block},
        {"TZXC-126", cases[17].name, cases[17].block},
        {"TZXC-127", cases[18].name, cases[18].block},
        {"TZXC-128", cases[19].name, cases[19].block},
        {"TZXC-129", "22-group-end", Bytes{0x22}},
        {"TZXC-130", "25-loop-end", Bytes{0x25}},
    };
    for (const auto& f : fast_cases) {
        const std::string n = f.name;
        const std::string path = write_file(n + "-skip.tzx",
            concat({kHeader, b10(hdr_body()), f.block, b10(data_body())}));
        check(f.id, (n + ": fast load steps over it by its TZX-spec size; the data block after it "
                         "is served by the LD-BYTES trap").c_str(),
              fast_load_reaches_data(path));
    }
    // TZXC-78 — a $16 whose "whole block" length is below the 4 bytes of the
    // length field itself is inconsistent, and refused. The fixture declares
    // 0 and is followed by exactly the bytes that WOULD walk cleanly if 0
    // were taken at face value (an empty $16, then an extension-rule block
    // of ID $00 made of the length field's own zeros), so only the "counts
    // itself" rule refuses it.
    {
        const Loaded l = load_bytes("16-short.tzx",
                                    concat({kHeader, b10(hdr_body()), {0x16}, le32(0), {0x00}}));
        check("TZXC-78", "a $16 block declaring a whole-block length of 0 (below its own 4 "
              "length bytes) is refused", !l.ok && !l.is_loaded, detail(l));
    }
    // TZXC-99 — a block the player skips without playing is reported when the
    // tape loads (a CSW recording's data is lost); a call sequence, whose
    // skipping loses nothing the player ever honoured, is not.
    {
        log_out.str("");
        TzxLoader t;
        const bool ok = t.load(write_file("warn.tzx",
            concat({kHeader, rare[2].block, rare[3].block, b10(data_body())})));
        const std::string log = log_out.str();
        check("TZXC-99", "loading a tape with a CSW block logs one warning naming it as "
              "skipped, and none for the call-sequence block",
              ok && count_occurrences(log, "does not play; it is skipped") == 1 &&
              log.find("block 0 (ID $18)") != std::string::npos, log);
    }

    // TZXC-68 — a new TZX replaces a WAV that was in (it already replaced a
    // TAP): a WAV left attached kept feeding the tape signal and the Tape
    // menu's Eject.
    {
        Bytes wav = {'R', 'I', 'F', 'F', 100, 0, 0, 0, 'W', 'A', 'V', 'E',
                     'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 1, 0,
                     0x44, 0xAC, 0, 0, 0x44, 0xAC, 0, 0, 1, 0, 8, 0,
                     'd', 'a', 't', 'a', 64, 0, 0, 0};
        wav.resize(wav.size() + 64, 0x80);
        auto emu = std::make_unique<Emulator>();
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        const bool init_ok = emu->init(cfg);
        const bool wav_ok = init_ok && emu->load_wav(write_file("replace.wav", wav));
        const bool tzx_ok = emu->load_tzx(write_file("replace.tzx", valid));
        char buf[96];
        std::snprintf(buf, sizeof(buf), "init=%d wav=%d tzx=%d wav_loaded_after=%d",
                      init_ok ? 1 : 0, wav_ok ? 1 : 0, tzx_ok ? 1 : 0,
                      emu->wav_tape().is_loaded() ? 1 : 0);
        check("TZXC-68", "Emulator::load_tzx after a WAV ejects the WAV",
              wav_ok && tzx_ok && !emu->wav_tape().is_loaded() && emu->tzx_tape().is_loaded(),
              buf);
    }


    // ---- LD-BYTES fast-load trap (GH #395), TZX side ----------------------
    // Siblings of TAPC-13/17/16: the same shared helper (tape_trap.h) serves
    // both loaders, entry at 0x0562 included. Fixtures are our own bytes.
    {
        using namespace ldrig;
        auto body_of = [](bool good) {
            Bytes b = {0xFF, 1, 2, 3, 4, 5};
            uint8_t sum = 0;
            for (uint8_t v : b) sum ^= v;
            b.push_back(good ? sum : static_cast<uint8_t>(sum ^ 0x55));
            return b;
        };
        auto tzx_case = [&](const char* name, bool good) {
            Case c; c.tzx = true;
            c.path = write_file(name, concat({kHeader, b10(body_of(good))}));
            return c;
        };
        {
            Result f = run(tzx_case("t100.tzx", true), true, 20);
            check("TZXC-100", "fast load serves a caller entering LD-BYTES at 0x0562 from a TZX 0x10 block",
                  f.built && f.reached && carry(f) && f.mem[0] == 1 && f.mem[4] == 5,
                  "reached=" + std::to_string(f.reached));
        }
        {
            Result f = run(tzx_case("t101.tzx", false), true, 20);
            check("TZXC-101", "a TZX 0x10 block with a bad checksum: carry clear, payload written",
                  f.built && f.reached && !carry(f) && f.mem[4] == 5,
                  "reached=" + std::to_string(f.reached));
        }
        {
            const Bytes b = body_of(true);
            Bytes tap = le16(static_cast<uint32_t>(b.size()));
            tap.insert(tap.end(), b.begin(), b.end());
            Case tc; tc.path = write_file("t102.tap", tap);
            Result z = run(tzx_case("t102.tzx", true), true, 20);
            Result t = run(tc, true, 20);
            std::string why;
            check("TZXC-102", "the TZX trap leaves the same state as the TAP trap for the same bytes",
                  z.reached && t.reached && same_state(z, t, &why) && z.r.AF2 == t.r.AF2 &&
                  z.r.BC == t.r.BC && carry(z), why);
        }
    }

    // ---- Automatic tape play/stop (GH #395), TZX side ---------------------
    // ZOT holds at a gap boundary (after a block's non-zero pause) when the
    // host asks, never at a zero-pause join; stop blocks hold instead of
    // ending the tape; 0x2A stops only on a 48K machine (TZX spec, 0x2A).
    {
        using namespace ldrig;
        auto b10p = [](const Bytes& body, uint32_t pause) {
            return concat({{0x10}, le16(pause), le16(static_cast<uint32_t>(body.size())), body});
        };
        const Bytes dataA = tap_body(0xFF, {1, 2, 3, 4, 5});
        const Bytes dataB = tap_body(0xFF, {6, 7, 8, 9});
        auto delay_then_poll = [](uint16_t m) {
            return Bytes{0xF3, 0x11, uint8_t(m & 0xFF), uint8_t(m >> 8),
                         0x21, 0x00, 0x00, 0x2B, 0x7C, 0xB5, 0x20, 0xFB,
                         0x1B, 0x7A, 0xB3, 0x20, 0xF3,
                         0xED, 0x78, 0x18, 0xFC};
        };
        auto mk = [&](const std::string& path, bool fast, bool autop, MachineType mt, const Bytes& prog) {
            auto emu = std::make_unique<Emulator>();
            EmulatorConfig cfg; cfg.type = mt; cfg.rewind_buffer_frames = 0;
            cfg.tape_auto_play = autop;
            const bool ok = emu->init(cfg) && emu->load_tzx(path, fast);
            for (size_t i = 0; i < prog.size(); ++i) emu->mmu().write(uint16_t(0x8000 + i), prog[i]);
            auto r = emu->cpu().get_registers();
            r.PC = 0x8000; r.SP = 0x9000; r.BC = 0xFFFE; r.IFF1 = r.IFF2 = 0;
            emu->cpu().set_registers(r);
            return std::pair<std::unique_ptr<Emulator>, bool>(std::move(emu), ok);
        };

        {   // TZXC-103
            const std::string path = write_file("t103.tzx",
                concat({kHeader, b10p(dataA, 0), Bytes{0x20, 0, 0}, b10p(dataB, 1000)}));
            auto [on, ok1] = mk(path, false, true, MachineType::ZX48K, delay_then_poll(13));
            log_out.str("");
            int f = 0;
            for (; f < 300 && !on->tzx_tape().is_held(); ++f) on->run_frame();
            // The known answer the 128K rows of TZXC-104 measure their "no hold" against.
            const bool hold_logged = log_out.str().find("TZX: deck held before offset") != std::string::npos;
            const bool held = on->tzx_tape().is_held() && !on->tzx_tape().is_playing();
            for (int i = 0; i < 100; ++i) on->run_frame();
            const bool still = on->tzx_tape().is_held();
            for (int i = 0; i < 160; ++i) on->run_frame();            // the program polls from ~frame 316
            const bool resumed = on->tzx_tape().is_playing() && !on->tzx_tape().is_held();
            auto [off, ok2] = mk(path, false, false, MachineType::ZX48K, delay_then_poll(13));
            for (int i = 0; i < 520; ++i) off->run_frame();
            check("TZXC-103", "a stop block (0x20, pause 0): the deck stops there; auto play resumes it when the program polls, off leaves it stopped",
                  ok1 && ok2 && held && hold_logged && still && resumed && !off->tzx_tape().is_playing() && !off->tzx_tape().is_held(),
                  "f=" + std::to_string(f) + " held=" + std::to_string(held) + " still=" + std::to_string(still) +
                  " resumed=" + std::to_string(resumed));
        }
        {   // TZXC-104
            const std::string path = write_file("t104.tzx",
                concat({kHeader, b10p(dataA, 0), Bytes{0x2A, 0, 0, 0, 0}, b10p(dataB, 1000)}));
            auto [m48, ok1] = mk(path, false, true, MachineType::ZX48K, delay_then_poll(13));
            int f = 0;
            for (; f < 300 && !m48->tzx_tape().is_held(); ++f) m48->run_frame();
            const bool held48 = m48->tzx_tape().is_held();
            for (int i = 0; i < 160 + 160; ++i) m48->run_frame();
            const bool resumed48 = m48->tzx_tape().is_playing();
            auto [m128, ok2] = mk(path, false, true, MachineType::ZX128K, delay_then_poll(13));
            for (int i = 0; i < 150; ++i) m128->run_frame();           // past block A's end (~frame 100)
            // The same on a 128K whose program polls: the block is then parsed on a port read.
            // The block's parse lands in a port-read update or in the instruction-end one
            // depending on the loop's phase, so several phases (0..7 NOPs, 4 T each) run.
            bool p128_ok = true; bool ok3 = true;
            log_out.str("");
            for (int pad = 0; pad < 8; ++pad) {
                Bytes prog = {0xF3}; prog.insert(prog.end(), pad, 0x00);
                prog.insert(prog.end(), {0xED, 0x78, 0x18, 0xFC});
                auto [e, okk] = mk(path, false, true, MachineType::ZX128K, prog);
                for (int i = 0; i < 150; ++i) e->run_frame();
                ok3 = ok3 && okk;
                p128_ok = p128_ok && !e->tzx_tape().is_held() && e->tzx_tape().is_playing();
            }
            // A polling program resumes a hold at once, so the log is what shows one happened.
            p128_ok = p128_ok && log_out.str().find("TZX: deck held") == std::string::npos;
            check("TZXC-104", "0x2A stops the deck on a 48K machine (and auto play resumes it), not on a 128K (polling or not)",
                  ok1 && ok2 && ok3 && held48 && resumed48 && !m128->tzx_tape().is_held() && m128->tzx_tape().is_playing() &&
                  p128_ok,
                  "held48=" + std::to_string(held48) + " resumed48=" + std::to_string(resumed48));
        }
        {   // TZXC-105
            // 0x11 turbo (pause 0) joined to a 0x14 pure-data block: no gap, no hold.
            const Bytes turbo = concat({{0x11}, le16(2168), le16(667), le16(735), le16(855), le16(1710),
                                        le16(500), {8}, le16(0), le24(2), {0xAA, 0x55}});
            const Bytes pure = concat({{0x14}, le16(855), le16(1710), {8}, le16(1000), le24(2000), Bytes(2000, 0xAA)});
            const std::string path = write_file("t105.tzx", concat({kHeader, turbo, pure}));
            auto [emu, ok] = mk(path, false, true, MachineType::ZX48K, delay_then_poll(13));
            for (int i = 0; i < 100; ++i) emu->run_frame();           // well past the join (~frame 17)
            check("TZXC-105", "a zero-pause join between two blocks is not a gap: a non-polling program does not hold the deck there",
                  ok && emu->tzx_tape().is_playing() && !emu->tzx_tape().is_held());
        }
        {   // TZXC-106
            const Bytes hdrA = tap_body(0x00, Bytes(17, 0x20));
            const std::string path = write_file("t106.tzx", concat({kHeader, b10p(hdrA, 1000), b10p(dataB, 1000)}));
            auto [emu, ok] = mk(path, false, true, MachineType::ZX48K, delay_then_poll(20));
            int f = 0;
            for (; f < 600 && !emu->tzx_tape().is_held(); ++f) emu->run_frame();
            const bool held = ok && emu->tzx_tape().is_held();
            const uint64_t t_hold = emu->monotonic_tstates();
            std::vector<uint64_t> edges; uint64_t t_res = 0; bool resumed = false;
            while (emu->monotonic_tstates() < t_hold + 60000000ULL) {
                const bool was = emu->beeper().tape_ear();
                emu->execute_single_instruction();
                if (emu->beeper().tape_ear() != was) edges.push_back(emu->monotonic_tstates());
                if (!resumed && emu->tzx_tape().is_playing()) { resumed = true; t_res = emu->monotonic_tstates(); }
                if (resumed && emu->monotonic_tstates() > t_res + 7500000ULL) break;
            }
            size_t i0 = 0;
            while (i0 < edges.size() && edges[i0] <= t_res) ++i0;
            size_t pilot = 0;
            for (size_t i = i0; i + 1 < edges.size(); ++i) {
                const int64_t d = int64_t(edges[i + 1]) - int64_t(edges[i]);
                if (d >= 2168 - 40 && d <= 2168 + 40) ++pilot; else break;
            }
            const int64_t first = i0 < edges.size() ? int64_t(edges[i0]) - int64_t(t_res) : -1;
            check("TZXC-106", "after a hold the player continues at the NEXT block, from its first pulse (3223 pilot pulses of the data block, not block 0's 8063)",
                  held && resumed && pilot == 3222 && first > 0 && first <= 2168 + 60,
                  "pilot_intervals=" + std::to_string(pilot) + " first=" + std::to_string(first));
        }
        {   // TZXC-107
            // Fast mode with the defaults: a key-wait longer than the next block's
            // pilot (tight IN A,(C) loop), then a ROM load, still loads that block.
            const Bytes t1 = tap_body(0xFF, {1, 2, 3, 4, 5});
            const Bytes t2 = tap_body(0xFF, {6, 7, 8, 9});
            const std::string path = write_file("t107.tzx", concat({kHeader, b10p(t1, 1000), b10p(t2, 1000)}));
            Case c; c.tzx = true; c.path = path;
            Bytes prog = {0xF3, 0x01, 0xFE, 0xFF, 0x11, 0x05, 0x00, 0x21, 0x00, 0x00,
                          0xED, 0x78, 0x2B, 0x7C, 0xB5, 0x20, 0xF9, 0x1B, 0x7A, 0xB3, 0x20, 0xF1};
            const Bytes call = caller(c);
            prog.insert(prog.end(), call.begin(), call.end());
            prog.push_back(0x18); prog.push_back(0xFE);
            const uint16_t jr = uint16_t(0x8000 + prog.size() - 2);
            auto emu = std::make_unique<Emulator>();
            EmulatorConfig cfg; cfg.type = MachineType::ZX48K; cfg.rewind_buffer_frames = 0;
            cfg.sd_card_image = sd_image(); cfg.sd_card_readonly = true;
            const bool ok = emu->init(cfg) && emu->load_tzx(path, true);
            for (size_t i = 0; i < prog.size(); ++i) emu->mmu().write(uint16_t(0x8000 + i), prog[i]);
            auto r = emu->cpu().get_registers();
            r.PC = 0x8000; r.SP = 0x9000; r.IFF1 = r.IFF2 = 0;
            emu->cpu().set_registers(r);
            for (int f = 0; f < 400 && emu->cpu().pc() != jr; ++f) emu->run_frame();
            check("TZXC-107", "fast mode: a key-wait longer than the next block's pilot, then a ROM load, still loads that block (GH #395 review F1)",
                  ok && emu->cpu().pc() == jr && emu->mmu().peek(0xA000) == 1 &&
                  emu->mmu().peek(0xA004) == 5 && !emu->tzx_tape().is_playing(),
                  "pc=" + std::to_string(emu->cpu().pc()) + " a000=" + std::to_string(emu->mmu().peek(0xA000)));
        }
        {   // TZXC-108
            const std::string path = write_file("t108.tzx",
                concat({kHeader, b10p(dataA, 0), Bytes{0x20, 0, 0}, b10p(dataB, 1000)}));
            auto [emu, ok] = mk(path, false, true, MachineType::ZX48K, delay_then_poll(13));
            int f = 0;
            for (; f < 300 && !emu->tzx_tape().is_held(); ++f) emu->run_frame();
            const bool held = ok && emu->tzx_tape().is_held() && !emu->tzx_tape().is_playing();
            emu->set_tape_auto_play(false);
            check("TZXC-108", "turning auto play off while a TZX deck is held plays it again at once",
                  held && emu->tzx_tape().is_playing() && !emu->tzx_tape().is_held());
        }
        {   // TZXC-109
            const Bytes hdrA = tap_body(0x00, Bytes(17, 0x20));
            const std::string path = write_file("t109.tzx", concat({kHeader, b10p(hdrA, 1000), b10p(dataB, 1000)}));
            auto [emu, ok] = mk(path, false, true, MachineType::ZX48K, delay_then_poll(20));
            int f = 0;
            for (; f < 600 && !emu->tzx_tape().is_held(); ++f) emu->run_frame();
            const bool held = ok && emu->tzx_tape().is_held();
            emu->tape_rewind();                       // block B is next; rewound it is block A again
            const bool still = emu->tzx_tape().is_held();
            const uint64_t t0 = emu->monotonic_tstates();
            std::vector<uint64_t> edges; uint64_t t_res = 0; bool resumed = false;
            while (emu->monotonic_tstates() < t0 + 60000000ULL) {
                const bool was = emu->beeper().tape_ear();
                emu->execute_single_instruction();
                if (emu->beeper().tape_ear() != was) edges.push_back(emu->monotonic_tstates());
                if (!resumed && emu->tzx_tape().is_playing()) { resumed = true; t_res = emu->monotonic_tstates(); }
                if (resumed && emu->monotonic_tstates() > t_res + 18500000ULL) break;
            }
            size_t i0 = 0;
            while (i0 < edges.size() && edges[i0] <= t_res) ++i0;
            size_t pilot = 0;
            for (size_t i = i0; i + 1 < edges.size(); ++i) {
                const int64_t d = int64_t(edges[i + 1]) - int64_t(edges[i]);
                if (d >= 2168 - 40 && d <= 2168 + 40) ++pilot; else break;
            }
            check("TZXC-109", "a rewind while the TZX deck is held keeps it held, at block 0: it resumes with the header's 8063-pulse pilot",
                  held && still && resumed && pilot == 8062,
                  "pilot_intervals=" + std::to_string(pilot));
        }
        {   // TZXC-110 (GH #401)
            namespace fs = std::filesystem;
            write_file("t110.tzx", concat({kHeader, b10(hdr_body()), b10(data_body())}));
            const fs::path cwd0 = fs::current_path();
            fs::current_path(g_root);
            TzxLoader a;
            const bool ok = a.load("t110.tzx");            // a RELATIVE name
            fs::current_path(cwd0);
            const fs::path p = fs::u8path(a.path());
            const bool abs_ok = ok && p.is_absolute() &&
                                fs::equivalent(p, g_root / "t110.tzx") &&
                                a.filename() == "t110.tzx";
            const std::string want = a.path();
            TzxLoader b(std::move(a));
            const bool ctor_ok = b.path() == want;
            TzxLoader c;
            c = std::move(b);
            const bool assign_ok = c.path() == want;
            c.eject();
            check("TZXC-110", "path() is the absolute path of a relatively-loaded file (filename() stays the bare name), "
                  "survives a move construction and a move assignment, and eject() clears it",
                  abs_ok && ctor_ok && assign_ok && c.path().empty(),
                  "path=" + want);
        }
        {   // TZXC-111 (GH #418)
            // Oracle: TZX v1.20, block 0x35 = 16-byte ID + 4-byte length + data, so a
            // 0x35 with fewer than 20 bytes after its ID is truncated, not skippable.
            // A .jns can restore fast_offset onto any byte of the file (restore_deck()
            // checks only header <= offset <= size), here the 0x35 inside the payload of
            // a valid 0x10 block, 15 bytes from the end of the file. The last 6 payload
            // bytes read as a complete 0x10 block (data byte 0xAB), exactly 10 bytes
            // past that 0x35: the old fall-through into the 0x5A skip would serve it.
            Bytes body(20, 0x00);
            body[4] = 0x35;
            const Bytes fake = {0x10, 0x00, 0x00, 0x01, 0x00, 0xAB};
            for (size_t i = 0; i < fake.size(); ++i) body[14 + i] = fake[i];
            const std::string path = write_file("t111.tzx", concat({kHeader, b10(body)}));
            auto emu = std::make_unique<Emulator>();
            EmulatorConfig cfg;
            cfg.type = MachineType::ZX48K;
            cfg.rewind_buffer_frames = 0;
            TzxLoader t;
            std::string why;
            bool restored = false;
            if (emu->init(cfg) && t.load(path)) {
                t.start_playback(0);
                TzxLoader::DeckState d = t.deck_state(0);
                d.fast_offset = 10 + 1 + 4 + 4;                 // the 0x35 byte
                restored = t.restore_deck(d, 0, why);
            }
            bool served = true;
            if (restored) {
                Z80Registers r = emu->cpu().get_registers();
                r.AF2 = 0xFF01; r.IX = 0x8100; r.DE = 1; r.SP = 0x9000;
                emu->mmu().write(0x9000, 0x34);
                emu->mmu().write(0x9001, 0x12);
                emu->cpu().set_registers(r);
                served = t.handle_ld_bytes_trap(*emu);
            }
            check("TZXC-111", "fast-load at a 0x35 with fewer than 20 bytes after it serves no block (it stops) "
                  "instead of falling into the 0x5A skip and serving the bytes 10 on",
                  restored && !served, why);
        }
    }


    // ---- The deck's position, for a .jns (GH #402) ------------------------
    // No hardware counterpart (a host deck). Oracle for the behaviour rows: the
    // UNINTERRUPTED deck. A restored deck, updated at the same times as the
    // original, puts the same level on the EAR line each time and ends in the
    // same state. The validation rows' oracle is the read sites of
    // third_party/zot/tzx.c (restore_deck refuses what the player would read
    // out of bounds, and changes nothing).
    {
        auto run_same = [](TzxLoader& a, TzxLoader& b, uint64_t from, uint64_t shift,
                           int n, uint64_t dt, bool& same) {
            for (int i = 1; i <= n; ++i) {
                const uint64_t t = from + dt * static_cast<uint64_t>(i);
                if (a.update(t) != b.update(t + shift)) { same = false; return; }
            }
        };
        const uint64_t t0 = 1000;
        // One restore-and-compare. `until` says when A has reached the state to save.
        auto round_trip = [&](const std::string& path, auto until, bool realtime_only_check,
                              bool& restored, bool& same, bool& end_equal, std::string& why) {
            (void)realtime_only_check;
            TzxLoader a, b;
            const bool ok = a.load(path) && b.load(path);
            a.start_playback(t0);
            uint64_t now = t0;
            for (int i = 0; ok && i < 3000000 && !until(a); ++i) { now += 13; a.update(now); }
            // The state this row means to save must have been reached, or the row proves nothing.
            if (ok && !until(a)) { why = "the wanted state was never reached"; return false; }
            const uint64_t shift = 777777;     // B's clock is re-based
            restored = ok && b.restore_deck(a.deck_state(now), now + shift, why);
            same = true;
            run_same(a, b, now, shift, 6000, 97, same);
            end_equal = ok && a.deck_state(now + 6000 * 97) == b.deck_state(now + 6000 * 97 + shift);
            return ok;
        };
        auto phase_is = [](const char* ph, int min_pos = 0) {
            return [ph, min_pos](TzxLoader& l) {
                const auto d = l.deck_state(0);
                return d.phase == ph && d.data_pos >= min_pos;
            };
        };

        {   // TZXD-01: mid-DATA of a 0x10 block
            const std::string p = write_file("d01.tzx", concat({kHeader, b10(hdr_body()), b10(data_body())}));
            bool r, s, e; std::string why;
            const bool ok = round_trip(p, phase_is("data", 8), false, r, s, e, why);
            check("TZXD-01", "a TZX deck restored mid-DATA of a 0x10 block (onto a clock re-based by 777777 T) puts the original's "
                  "EAR level at 6000 later updates and ends in the same state",
                  ok && r && s && e, why);
        }
        {   // TZXD-02: mid-0x13 pulse sequence, and mid-0x12 tone
            Bytes seq = {0x13, 20};
            for (int i = 0; i < 20; ++i) { Bytes l = le16(300 + 37 * i); seq.insert(seq.end(), l.begin(), l.end()); }
            const Bytes tone = concat({{0x12}, le16(1000), le16(400)});
            const std::string p = write_file("d02.tzx", concat({kHeader, b10(data_body()), seq, tone, b10(data_body())}));
            bool r1, s1, e1, r2, s2, e2; std::string why;
            const bool ok1 = round_trip(p, [](TzxLoader& l) { const auto d = l.deck_state(0); return d.phase == "pulses" && d.pulse_idx == 7; },
                                        false, r1, s1, e1, why);
            const bool ok2 = round_trip(p, [](TzxLoader& l) { const auto d = l.deck_state(0); return d.phase == "tone" && d.tone_left == 250; },
                                        false, r2, s2, e2, why);
            check("TZXD-02", "a deck restored mid pulse sequence (0x13, pointer rebased into the file) and mid pure tone (0x12) "
                  "continues exactly like the original",
                  ok1 && ok2 && r1 && s1 && e1 && r2 && s2 && e2, why);
        }
        {   // TZXD-03: direct recording
            Bytes smp = {0xA5, 0x3C, 0xF0, 0x0F, 0x99, 0x66};
            const Bytes d15 = concat({{0x15}, le16(80), le16(20), {8}, le24(static_cast<uint32_t>(smp.size())), smp});
            const std::string p = write_file("d03.tzx", concat({kHeader, d15, b10(data_body())}));
            bool r, s, e; std::string why;
            const bool ok = round_trip(p, [](TzxLoader& l) { const auto d = l.deck_state(0); return d.phase == "pause" && d.direct_level == 1; },
                                       false, r, s, e, why);
            check("TZXD-03", "a deck restored right after the last sample of a direct recording (0x15) keeps the direct-level flag, so the pause "
                  "holds the true final sample level, and continues like the original",
                  ok && r && s && e, why);
        }
        {   // TZXD-04: second of three iterations of a loop
            const Bytes loop = concat({{0x24}, le16(3), b10(data_body()), {0x25}, b10(hdr_body())});
            const std::string p = write_file("d04.tzx", concat({kHeader, loop}));
            bool r, s, e; std::string why;
            const bool ok = round_trip(p, [](TzxLoader& l) { const auto d = l.deck_state(0); return d.loop_count == 2 && d.phase == "data" && d.data_pos >= 2; },
                                       false, r, s, e, why);
            check("TZXD-04", "a deck restored inside a 0x24/0x25 loop on its second of three iterations plays the remaining iterations "
                  "and the block after the loop like the original",
                  ok && r && s && e, why);
        }
        {   // TZXD-05: held at a gap
            const std::string p = write_file("d05.tzx", concat({kHeader, b10(data_body()), b10(data_body())}));
            TzxLoader a, b;
            const bool ok = a.load(p) && b.load(p);
            a.set_auto_policy(true, true, true);
            a.start_playback(t0);
            uint64_t now = t0;
            for (int i = 0; ok && i < 20000000 && !a.is_held(); ++i) { now += 13; a.update(now); }
            std::string why;
            const bool restored = ok && b.restore_deck(a.deck_state(now), now, why);
            const bool held = a.is_held() && b.is_held() && !b.is_playing();
            a.resume(now);
            b.resume(now);
            bool same = true;
            run_same(a, b, now, 0, 6000, 97, same);
            check("TZXD-05", "a deck restored while held at a gap is held, and resumed at the same instant plays the original's EAR timeline",
                  ok && restored && held && same && a.deck_state(now + 6000 * 97) == b.deck_state(now + 6000 * 97), why);
        }
        {   // TZXD-06: fast mode, the cursor travels
            const Bytes b1 = tap_body(0xFF, {1, 2, 3, 4, 5}), b2 = tap_body(0xFF, {6, 7, 8, 9, 10});
            const std::string p = write_file("d06.tzx", concat({kHeader, b10(b1), b10(b2)}));
            auto make = [&](std::unique_ptr<Emulator>& e) {
                e = std::make_unique<Emulator>();
                EmulatorConfig cfg; cfg.type = MachineType::ZX48K; cfg.rewind_buffer_frames = 0;
                cfg.sd_card_image = ldrig::sd_image(); cfg.sd_card_readonly = true;
                return e->init(cfg) && e->load_tzx(p, true);
            };
            auto trap = [](Emulator& e, uint16_t dest) {   // one LD-BYTES call: flag 0xFF, LOAD, 5 bytes
                auto r = e.cpu().get_registers();
                r.AF2 = 0xFF01; r.IX = dest; r.DE = 5; r.AF = 0;
                e.cpu().set_registers(r);
                e.tzx_tape().handle_ld_bytes_trap(e);
            };
            auto got = [](Emulator& e, uint16_t at) {
                Bytes v;
                for (int i = 0; i < 5; ++i) v.push_back(e.mmu().peek(static_cast<uint16_t>(at + i)));
                return v;
            };
            std::unique_ptr<Emulator> a, b, c;
            const bool ok = make(a) && make(b) && make(c);
            trap(*a, 0xA000);                                   // A serves block 1
            std::string why;
            const bool restored = ok && b.get()->tzx_tape().restore_deck(a->tzx_tape().deck_state(0), 0, why);
            trap(*a, 0xB000);
            trap(*b, 0xB000);
            trap(*c, 0xB000);                                   // control: never restored, serves block 1
            const Bytes want2 = {6, 7, 8, 9, 10}, want1 = {1, 2, 3, 4, 5};
            check("TZXD-06", "a fast TZX deck restored after one trapped block serves the NEXT block to the next trap, "
                  "like the original; a deck that was not restored serves the first (the control)",
                  ok && restored && got(*a, 0xA000) == want1 && got(*a, 0xB000) == want2 &&
                  got(*b, 0xB000) == want2 && got(*c, 0xB000) == want1, why);
        }
        {   // TZXD-07..10: positions the player cannot reach are refused and change nothing
            const std::string p = write_file("d07.tzx", concat({kHeader, b10(hdr_body()), b10(data_body())}));
            TzxLoader t;
            t.load(p);
            t.start_playback(5000);
            uint64_t now = 5000;
            for (int i = 0; i < 40000; ++i) { now += 7; t.update(now); }
            const auto before = t.deck_state(now);
            std::string why;
            TzxLoader::DeckState d = before;
            d.block_data = 20; d.data_len = 100000;
            const bool r7 = t.restore_deck(d, now, why);
            check("TZXD-07", "restore_deck refuses a data block that runs past the end of the file and changes nothing",
                  !r7 && t.deck_state(now) == before, why);
            d = before;
            d.pulse_lengths = 12; d.pulse_count = 200;
            const bool r8 = t.restore_deck(d, now, why);
            check("TZXD-08", "restore_deck refuses a pulse sequence that runs past the end of the file and changes nothing",
                  !r8 && t.deck_state(now) == before, why);
            d = before;
            d.offset = 100000;
            const bool r9a = t.restore_deck(d, now, why);
            d = before;
            d.fast_offset = 3;
            const bool r9b = t.restore_deck(d, now, why);
            d = before;
            d.loop_start = -1;
            const bool r9c = t.restore_deck(d, now, why);
            check("TZXD-09", "restore_deck refuses an offset past the file, a fast-load offset inside the 10-byte header, and a negative loop start",
                  !r9a && !r9b && !r9c && t.deck_state(now) == before, why);
            d = before;
            d.phase = "warp";
            const bool r10a = t.restore_deck(d, now, why);
            d = before;
            d.phase = "data"; d.block_data = -1; d.data_len = 5; d.data_pos = 0;
            const bool r10b = t.restore_deck(d, now, why);
            TzxLoader none;
            const bool r10c = none.restore_deck(before, now, why);
            check("TZXD-10", "restore_deck refuses an unknown phase, a data phase with no data block, and any state when nothing is loaded",
                  !r10a && !r10b && !r10c && t.deck_state(now) == before, why);
        }
        {   // TZXD-11
            const Bytes tzx = concat({kHeader, b10(hdr_body()), b10(data_body())});
            const std::string p = write_file("d11.tzx", tzx);
            TzxLoader t;
            const bool ok = t.load(p);
            const std::string got = t.sha256();
            const std::string want = sdcard::sha256_hex(tzx);
            const bool refused = !t.load(write_file("d11-bad.tzx", Bytes(5, 1)));
            const bool kept = t.sha256() == got;
            TzxLoader m(std::move(t));
            const bool moved = m.sha256() == got;
            m.eject();
            check("TZXD-11", "TzxLoader::sha256() is the SHA-256 of the bytes load() read, survives a refused load and a move, "
                  "and is empty after eject()",
                  ok && got == want && refused && kept && moved && m.sha256().empty(), got);
        }
        {   // TZXD-14: a negative bit_pos in a data phase would be a negative shift in tzx.c
            const std::string p = write_file("d14.tzx", concat({kHeader, b10(hdr_body()), b10(data_body())}));
            TzxLoader t;
            t.load(p);
            t.start_playback(5000);
            uint64_t now = 5000;
            for (int i = 0; i < 3000000 && !(t.deck_state(now).phase == "data" && t.deck_state(now).data_pos >= 2); ++i) {
                now += 7; t.update(now);
            }
            const auto before = t.deck_state(now);
            std::string why;
            TzxLoader::DeckState d = before;
            d.bit_pos = -1;
            const bool refused = before.phase == "data" && !t.restore_deck(d, now, why);
            d = before;
            d.bit_pos = -1;
            d.phase = "pause";
            TzxLoader u;
            u.load(p);
            const bool pause_neg_ok = u.restore_deck(d, now, why);
            check("TZXD-14",
                  "restore_deck refuses bit_pos -1 in the data phase (a negative shift in tzx.c) and changes nothing, but "
                  "accepts it in a pause, where the player leaves it after the last bit",
                  refused && pause_neg_ok && t.deck_state(now) == before, why);
        }
        {   // TZXD-13 (case 1): hand over to fast loading at the gap, the cursor on the next block
            const std::string p = write_file("d13.tzx", concat({kHeader, b10(data_body()), b10(data_body()), b10(data_body())}));
            TzxLoader a, b;
            const bool ok = a.load(p) && b.load(p);
            a.set_auto_policy(false, false, true);
            a.start_playback(t0);
            uint64_t now = t0;
            for (int i = 0; ok && i < 3000000 && !(a.deck_state(0).phase == "data" && a.deck_state(0).data_pos >= 3); ++i) {
                now += 13; a.update(now);
            }
            std::string why;
            const bool restored = ok && b.restore_deck(a.deck_state(now), now, why);
            b.set_fast_load(false);
            const bool immediate = b.handover_to_fast_at_gap();      // mid-block: must wait
            bool same = true;
            for (int i = 0; i < 4000000 && !b.fast_load(); ++i) {
                now += 13;
                a.set_auto_policy(false, false, true);
                b.set_auto_policy(false, false, true);
                const uint8_t la = a.update(now), lb = b.update(now);
                // The step that hands over is the gap: B stops there while A starts the next pilot.
                if (!b.fast_load() && la != lb) { same = false; break; }
            }
            const auto bd = b.deck_state(now);
            const int block2 = 10 + 12;                              // header + one 0x10 block of 12 bytes
            check("TZXD-13", "a real-time TZX deck handed over to fast loading mid-block plays the original's EAR levels through the "
                  "terminating edge and the pause, then stands stopped with the fast cursor on the NEXT block",
                  ok && restored && !immediate && same && b.fast_load() && !b.is_playing() && !b.is_held() &&
                  bd.fast_offset == block2 && bd.offset == block2 && !b.handover_pending() && a.is_playing(), 
                  "fast_offset=" + std::to_string(bd.fast_offset) + " offset=" + std::to_string(bd.offset) +
                  " same=" + std::to_string(same) + " restored=" + std::to_string(restored) + " imm=" + std::to_string(immediate) +
                  " fast=" + std::to_string(b.fast_load()) + " play=" + std::to_string(b.is_playing()) + " held=" + std::to_string(b.is_held()) +
                  " pend=" + std::to_string(b.handover_pending()) + " a_play=" + std::to_string(a.is_playing()) + " " + why);
        }
        {   // TZXD-12 (F2): an RZX recording switches a fast TZX to real time from where it is
            const Bytes b1 = tap_body(0xFF, {1, 2, 3, 4, 5}), b2 = tap_body(0xFF, {6, 7, 8, 9, 10});
            const std::string p = write_file("d12.tzx", concat({kHeader, b10(b1), b10(b2)}));
            auto e = std::make_unique<Emulator>();
            EmulatorConfig cfg; cfg.type = MachineType::ZX48K; cfg.rewind_buffer_frames = 0;
            cfg.sd_card_image = ldrig::sd_image(); cfg.sd_card_readonly = true;
            const bool ok = e->init(cfg) && e->load_tzx(p, true);
            auto r = e->cpu().get_registers();
            r.AF2 = 0xFF01; r.IX = 0xA000; r.DE = 5; r.AF = 0;
            e->cpu().set_registers(r);
            e->tzx_tape().handle_ld_bytes_trap(*e);                       // block 1 served
            const int cursor = e->tzx_tape().deck_state(0).fast_offset;   // start of block 2
            e->rzx_suspend_tape_traps();
            const auto d = e->tzx_tape().deck_state(e->monotonic_tstates());
            check("TZXD-12", "switching a fast TZX deck to real time (RZX recording) after one served block plays from the "
                  "second block, not from the start of the tape",
                  ok && cursor > 10 && !e->tzx_tape().fast_load() && e->tzx_tape().is_playing() &&
                  d.offset == cursor && d.phase == "idle", "offset=" + std::to_string(d.offset) +
                  " cursor=" + std::to_string(cursor));
        }
    }

    // GH #548 (the command-line debugger start): the TZX deck's predicates. Oracles: the TZX 1.20
    // block layouts (0x10, 0x11, 0x14, 0x15, 0x30) and the design's definition of "delivered".
    {
        const Bytes text30 = concat({{0x30}, pstr("done")});
        const Bytes pause20 = concat({{0x20}, le16(500)});
        const Bytes two = concat({kHeader, b10(hdr_body()), b10(data_body())});
        const Bytes with_tail = concat({two, pause20, text30});
        TzxLoader a, b;
        a.load(write_file("e01a.tzx", with_tail));
        b.load(write_file("e01b.tzx", concat({kHeader, text30})));
        const bool ahead = !a.data_delivered();
        const bool again = !a.data_delivered();
        check("TZXE-01", "fast: data blocks ahead of the cursor means not delivered (and the probe leaves the cursor, so it says "
                         "so again); a tape with only a text block has none ahead: delivered while at_end() is false",
              a.holds_code_block() && ahead && again && !a.at_end() && b.data_delivered() && !b.at_end());
    }
    {
        const Bytes tape = concat({kHeader, b10(hdr_body()), b10(data_body()), concat({{0x20}, le16(500)}),
                                   concat({{0x30}, pstr("done")})});
        TzxLoader t;
        t.load(write_file("e02.tzx", tape));
        t.set_fast_load(false);
        t.start_playback(0);
        // The oracle is the TZX 1.20 timing of a standard block: pilot (8063 pulses for a header flag,
        // 3223 for data) of 2168 T, syncs 667 + 735, then two pulses per bit (855 for 0, 1710 for 1);
        // block 1's 1000 ms pause is 3.5 M T-states. The last data block's DATA ends there.
        auto block_t = [](const Bytes& body) {
            uint64_t n = static_cast<uint64_t>(body[0] < 0x80 ? 8063 : 3223) * 2168 + 667 + 735;
            for (uint8_t byte : body)
                for (int bit = 7; bit >= 0; --bit) n += 2u * (((byte >> bit) & 1) ? 1710u : 855u);
            return n;
        };
        const uint64_t last_start = block_t(hdr_body()) + 3500000ull;
        const uint64_t last_end = last_start + block_t(data_body());
        uint64_t clock = 0, flipped_at = 0;
        bool early = t.data_delivered(), false_inside = true, flipped_playing = false;
        while (clock < 400000000ull && t.is_playing()) {
            clock += 500;
            t.update(clock);
            const bool d = t.data_delivered();
            if (!d && clock > last_start + 1000000ull && clock + 1000000ull < last_end) {
                // inside the last block's pilot and data: still not delivered
            }
            if (d && !flipped_at) {
                flipped_at = clock;
                flipped_playing = t.is_playing();
                break;
            }
        }
        // False through the whole of the last block (it flips only at the end of its data), true once its
        // data is out while the deck still plays the trailing pause.
        false_inside = flipped_at + 20000 >= last_end && flipped_at <= last_end + 20000;
        check("TZXE-02", "real time: false from the start through the whole last data block (pilot, syncs, data), true within 20000 T of "
                         "the end of its data, the deck still playing its pause",
              !early && flipped_playing && false_inside,
              "flipped_at=" + std::to_string(flipped_at) + " last_start=" + std::to_string(last_start) +
                  " last_end=" + std::to_string(last_end));
    }
    {
        // 0x11 turbo block: 18-byte header (pilot, syncs, bit pulses, pilot count, used bits, pause, 24-bit length) + data.
        const Bytes body = tap_body(0xFF, {1, 2, 3});
        const Bytes b11 = concat({{0x11}, le16(2168), le16(667), le16(735), le16(855), le16(1710), le16(3223),
                                  {8}, le16(1000), le24(static_cast<uint32_t>(body.size())), body});
        TzxLoader t;
        t.load(write_file("e03.tzx", concat({kHeader, b10(hdr_body()), b11})));
        check("TZXE-03", "a turbo (0x11) last block: not delivered while it is ahead of the fast cursor, and the tape holds code",
              t.holds_code_block() && !t.data_delivered());
    }
    {
        const Bytes body = tap_body(0xFF, {1, 2, 3});
        const Bytes p = concat({kHeader, b10(tap_body(0x00, {0, 'P', 'R', 'O', 'G', ' ', ' ', ' ', ' ', ' ', ' ',
                                                           5, 0, 10, 0, 5, 0})), b10(data_body())});
        const Bytes b14 = concat({{0x14}, le16(855), le16(1710), {8}, le16(1000), le24(static_cast<uint32_t>(body.size())), body});
        const Bytes b15 = concat({{0x15}, le16(79), le16(1000), {8}, le24(static_cast<uint32_t>(body.size())), body});
        const Bytes b11 = concat({{0x11}, le16(2168), le16(667), le16(735), le16(855), le16(1710), le16(3223),
                                  {8}, le16(1000), le24(static_cast<uint32_t>(body.size())), body});
        std::string bad;
        for (const auto& [name, blk] : std::vector<std::pair<const char*, Bytes>>{{"0x11", b11}, {"0x14", b14}, {"0x15", b15}}) {
            TzxLoader t;
            const bool ok = t.load(write_file(std::string("e04-") + name + ".tzx", concat({p, blk})));
            if (!ok || !t.holds_code_block()) bad += std::string(" ") + name;
        }
        check("TZXE-04", "a Program tape followed by a non-standard data block (0x11, 0x14, 0x15) holds code",
              bad.empty(), bad);
    }
    {
        auto holds = [&](const char* name, const Bytes& tape) {
            TzxLoader t;
            return t.load(write_file(name, tape)) && t.holds_code_block();
        };
        auto hdr = [](uint8_t type, unsigned len, unsigned start) {
            return b10(tap_body(0x00, {type, 'T', 'E', 'S', 'T', ' ', ' ', ' ', ' ', ' ', ' ',
                                       static_cast<uint8_t>(len & 0xFF), static_cast<uint8_t>(len >> 8),
                                       static_cast<uint8_t>(start & 0xFF), static_cast<uint8_t>(start >> 8), 0, 0x80}));
        };
        const Bytes program = concat({kHeader, hdr(0, 5, 10), b10(data_body())});
        const Bytes screen = concat({program, hdr(3, 6912, 16384), b10(tap_body(0xFF, Bytes(6912, 0)))});
        const Bytes code = concat({program, hdr(3, 5, 0x8000), b10(data_body())});
        check("TZXE-05", "standard blocks: Program only and Program + SCREEN$ do not hold code; Program + CODE does",
              !holds("e05a.tzx", program) && !holds("e05b.tzx", screen) && holds("e05c.tzx", code));
    }

    // ---- GH #567: the terminating edge of a block reaches the CPU ---------
    // Oracles: TZX 1.20 pause rule ("at least 1 ms. pause of the opposite level
    // and only after that the pulse should go to 'low'"); libspectrum 1.5.0
    // tape.c:399-409 and :547-556 (a stop block and a tail pause are ordinary
    // edges); FUSE 1.6.0 tape.c:870-901 (the level is toggled for a stop block
    // before the tape stops) and loader.c:65-70 + tape.c:694-700 (every stop
    // zeroes the loader's successive-read count). Expected values are the edge
    // times those define.
    {
        using namespace ldrig;
        auto b11 = [](uint32_t pilots, uint32_t pause, const Bytes& body) {
            return concat({{0x11}, le16(2168), le16(667), le16(735), le16(855), le16(1710), le16(pilots),
                           {8}, le16(pause), le24(static_cast<uint32_t>(body.size())), body});
        };
        // HI: 4+2+32 pulses, the last low: the terminating edge goes HIGH, at t0 + 51114.
        // LO: pilot x5: the terminating edge goes LOW, at t0 + 53282.
        auto HI = [&](uint32_t pause) { return b11(4, pause, {0xFF, 0x00}); };
        auto LO = [&](uint32_t pause) { return b11(5, pause, {0xFF, 0x00}); };
        const Bytes TONE4 = concat({{0x12}, le16(1000), le16(4)});
        const Bytes STOP20 = {0x20, 0, 0};
        const uint64_t t0 = 1000, TeHI = t0 + 51114, TeLO = t0 + 53282;
        // One deck, started at t0 under a policy; step() advances it to T and returns its level.
        struct Deck {
            TzxLoader t; uint64_t now = 0; bool ok = false;
            uint8_t step(uint64_t T) {
                while (now + 13 < T) { now += 13; t.update(now); }
                now = T;
                return t.update(T);
            }
        };
        auto open = [&](const std::string& name, const Bytes& tape, bool hold_gap, bool autop, bool is48) {
            auto d = std::make_unique<Deck>();
            d->ok = d->t.load(write_file(name, tape));
            d->t.set_auto_policy(hold_gap, autop, is48);
            d->t.start_playback(t0);
            d->now = t0;
            return d;
        };
        // Level at each (T - Te) point, in order; empty string when all as wanted.
        auto levels = [&](Deck& d, uint64_t Te, std::initializer_list<std::pair<int64_t, int>> pts) {
            std::string bad;
            for (const auto& [dt, want] : pts) {
                const int got = d.step(static_cast<uint64_t>(static_cast<int64_t>(Te) + dt));
                if (got != want) bad += " Te" + std::string(dt >= 0 ? "+" : "") + std::to_string(dt) + ":" + std::to_string(got);
            }
            return bad;
        };
        auto offset_of = [](Deck& d) { return d.t.deck_state(d.now).offset; };

        {   // TZXP-01
            auto d = open("p01.tzx", concat({kHeader, HI(1), TONE4}), false, false, true);
            std::string bad = levels(*d, TeHI, {{1, 1}, {1750, 1}, {3499, 1}, {3500, 0}, {4499, 0}, {4500, 1}});
            check("TZXP-01", "a 1 ms pause after a block whose last edge goes high keeps that level for the whole pause; the next block's first pulse brings it low",
                  d->ok && bad.empty() && d->t.is_playing(), bad);
        }
        {   // TZXP-02
            auto d = open("p02.tzx", concat({kHeader, HI(2), TONE4}), false, false, true);
            std::string bad = levels(*d, TeHI, {{1, 1}, {3499, 1}, {3500, 0}, {6999, 0}, {7000, 1}, {7999, 1}, {8000, 0}});
            check("TZXP-02", "a 2 ms pause after a high edge holds it 1 ms, then spends the remaining 1 ms low",
                  d->ok && bad.empty(), bad);
        }
        {   // TZXP-04
            auto d = open("p04.tzx", concat({kHeader, HI(0), STOP20, TONE4}), false, false, true);
            std::string bad = levels(*d, TeHI, {{1, 1}, {3499, 1}});
            const bool before = d->t.is_playing();
            const uint8_t lv = d->step(TeHI + 3500);
            check("TZXP-04", "a stop block (0x20, pause 0) after a block whose last edge goes high holds the level 1 ms, then stops with it low at the next block",
                  d->ok && bad.empty() && before && !d->t.is_playing() && lv == 0 &&
                  offset_of(*d) == static_cast<int>(kHeader.size() + HI(0).size() + STOP20.size()),
                  bad + " offset=" + std::to_string(offset_of(*d)));
        }
        {   // TZXP-05
            const Bytes tape = concat({kHeader, HI(0), Bytes{0x2A, 0, 0, 0, 0}, TONE4});
            auto d48 = open("p05.tzx", tape, false, false, true);
            std::string bad = levels(*d48, TeHI, {{1, 1}, {3499, 1}});
            const uint8_t lv48 = d48->step(TeHI + 3500);
            auto dn = open("p05.tzx", tape, false, false, false);
            std::string badn = levels(*dn, TeHI, {{1, 1}, {999, 1}, {1000, 0}});
            check("TZXP-05", "a 0x2A block stops like 0x20 on a 48K machine (1 ms tail first); on any other machine there is no stop and no tail",
                  d48->ok && bad.empty() && !d48->t.is_playing() && lv48 == 0 &&
                  dn->ok && badn.empty() && dn->t.is_playing(), bad + badn);
        }
        {   // TZXP-06
            auto d = open("p06.tzx", concat({kHeader, HI(0)}), false, false, true);
            std::string bad = levels(*d, TeHI, {{1, 1}, {3499, 1}});
            const uint8_t lv = d->step(TeHI + 3500);
            check("TZXP-06", "the end of the tape after a block whose last edge goes high holds the level 1 ms before the deck stops",
                  d->ok && bad.empty() && !d->t.is_playing() && lv == 0 && offset_of(*d) == static_cast<int>(kHeader.size() + HI(0).size()),
                  bad);
        }
        {   // TZXP-07
            const std::string p = write_file("p07.tzx", concat({kHeader, HI(0), STOP20, TONE4}));
            auto a = open("p07.tzx", concat({kHeader, HI(0), STOP20, TONE4}), true, true, true);
            auto b = std::make_unique<Deck>();
            b->ok = b->t.load(p);
            b->t.set_auto_policy(true, true, true);
            bool early_hold = false, restored = false, same = true;
            std::string why;
            while (a->now + 13 < TeHI + 3499) {
                const uint8_t la = a->step(a->now + 13);
                if (a->t.is_held()) early_hold = true;
                if (!restored && a->now >= TeHI + 1000) {          // mid-tail: restore B from A
                    restored = b->ok && b->t.restore_deck(a->t.deck_state(a->now), a->now, why);
                    b->now = a->now;
                }
                if (restored && a->now > b->now) {
                    const uint8_t lb = b->step(a->now);
                    if (a->t.is_held() != b->t.is_held() || a->t.is_playing() != b->t.is_playing() || la != lb) same = false;
                }
            }
            a->step(TeHI + 3499); b->step(TeHI + 3499);
            const bool before = !a->t.is_held() && a->t.is_playing();
            const uint8_t lv = a->step(TeHI + 3500); b->step(TeHI + 3500);
            if (a->t.is_held() != b->t.is_held() || !b->t.is_held()) same = false;
            const bool held = a->t.is_held() && !a->t.is_playing() && lv == 0;
            const uint64_t t1 = TeHI + 10000;
            a->t.resume(t1); a->now = t1;
            bool resumed_ok = true; std::string bad;
            const std::pair<int64_t, int> pts[] = {{0, 1}, {500, 1}, {999, 1}, {1000, 0}, {1999, 0}, {2000, 1}};
            for (const auto& [dt, want] : pts) {
                if (a->step(static_cast<uint64_t>(static_cast<int64_t>(t1) + dt)) != want) { resumed_ok = false; bad += " t1+" + std::to_string(dt); }
                if (a->t.is_held()) { resumed_ok = false; bad += " held@" + std::to_string(dt); }
            }
            check("TZXP-07", "a stop after a high edge holds exactly once (after the 1 ms tail, none before it); a resume plays the next block; a deck restored mid-tail behaves the same",
                  a->ok && !early_hold && before && held && same && restored && resumed_ok, bad + " " + why);
        }
        {   // TZXP-08
            auto d = open("p08.tzx", concat({kHeader, LO(0), STOP20, TONE4}), false, false, true);
            const uint8_t lv = d->step(TeLO);
            const bool stopped = !d->t.is_playing();
            check("TZXP-08", "a stop after a block whose last edge goes low stops at once: no tail",
                  d->ok && stopped && lv == 0 && offset_of(*d) == static_cast<int>(kHeader.size() + LO(0).size() + STOP20.size()));
        }
        {   // TZXP-12
            const Bytes setlevel1 = concat({{0x2B}, le32(1), {1}});
            const Bytes tape = concat({kHeader, setlevel1, STOP20, STOP20, STOP20, TONE4});
            auto d = open("p12.tzx", tape, true, true, true);
            int holds = 0, resumes = 0; uint64_t first_hold = 0; long updates = 0;
            while (resumes < 10 && updates < 1000000) {
                d->step(d->now + 1);
                ++updates;
                if (d->t.is_held() && !d->t.is_playing()) {
                    ++holds;
                    if (holds == 1) first_hold = d->now;
                    d->t.resume(d->now);
                    ++resumes;
                    if (holds == 3) break;
                }
            }
            d->step(d->now + 1);
            d->step(d->now + 500);
            const bool tone = d->t.is_playing() && d->t.deck_state(d->now).phase == "tone";
            const uint64_t end_now = d->now;
            d->step(end_now + 20);
            check("TZXP-12", "three consecutive stop blocks after a set-level-high block hold exactly three times (each stop may carry its 1 ms tail), then the next block plays",
                  d->ok && holds == 3 && resumes == 3 && first_hold == t0 + 3500 && tone && !d->t.is_held(),
                  "holds=" + std::to_string(holds) + " first=" + std::to_string(first_hold - t0));
        }
        {   // TZXP-13
            const Bytes direct = concat({{0x15}, le16(100), le16(0), {8}, le24(1), {0x01}});
            auto d = open("p13.tzx", concat({kHeader, direct, STOP20, TONE4}), false, false, true);
            std::string bad = levels(*d, t0, {{650, 0}, {750, 1}, {4299, 1}});
            const uint8_t lv = d->step(t0 + 4300);
            check("TZXP-13", "a direct recording whose last sample is high, then a stop: the high sample level is held 1 ms past its end before the deck stops",
                  d->ok && bad.empty() && !d->t.is_playing() && lv == 0, bad);
        }
        {   // TZXP-14
            const Bytes tape = concat({kHeader, Bytes{0x24, 2, 0}, HI(0), STOP20, Bytes{0x25}, TONE4});
            auto d = open("p14.tzx", tape, true, true, true);
            d->step(TeHI + 3499);
            const bool no_hold1 = !d->t.is_held();
            d->step(TeHI + 3500);
            const bool hold1 = d->t.is_held() && !d->t.is_playing();
            const uint64_t t1 = TeHI + 9000;
            d->t.resume(t1); d->now = t1;
            const uint64_t Te2 = t1 + 51114;
            d->step(Te2 + 3499);
            const bool no_hold2 = !d->t.is_held() && d->t.is_playing();
            d->step(Te2 + 3500);
            const bool hold2 = d->t.is_held() && !d->t.is_playing();
            const uint64_t t2 = Te2 + 9000;
            d->t.resume(t2); d->now = t2;
            const uint8_t l0 = d->step(t2 + 500);
            const uint8_t l1 = d->step(t2 + 1500);
            check("TZXP-14", "a stop inside a two-iteration loop holds once per iteration, each 1 ms after its block's last edge; after the loop the next block plays",
                  d->ok && no_hold1 && hold1 && no_hold2 && hold2 && l0 == 1 && l1 == 0 && !d->t.is_held() && d->t.is_playing(),
                  std::to_string(no_hold1) + std::to_string(hold1) + std::to_string(no_hold2) + std::to_string(hold2));
        }

        {   // TZXP-15
            // The poll run is restarted by a hold only: a program that polls through a
            // 1000 ms gap (while the deck PLAYS) keeps its run, so no gap hold happens.
            auto b10p = [](const Bytes& body, uint32_t pause) {
                return concat({{0x10}, le16(pause), le16(static_cast<uint32_t>(body.size())), body});
            };
            const std::string path = write_file("p15.tzx", concat({kHeader, b10p(tap_body(0xFF, {1, 2, 3, 4, 5}), 1000),
                                                                    b10p(tap_body(0xFF, {6, 7, 8, 9}), 1000)}));
            auto emu = std::make_unique<Emulator>();
            EmulatorConfig cfg; cfg.type = MachineType::ZX48K; cfg.rewind_buffer_frames = 0; cfg.tape_auto_play = true;
            const bool ok = emu->init(cfg) && emu->load_tzx(path, false);
            const Bytes prog = {0xF3, 0xED, 0x78, 0x18, 0xFC};   // IN A,(C); JR: polls for ever
            for (size_t i = 0; i < prog.size(); ++i) emu->mmu().write(uint16_t(0x8000 + i), prog[i]);
            auto r = emu->cpu().get_registers();
            r.PC = 0x8000; r.SP = 0x9000; r.BC = 0xFFFE; r.IFF1 = r.IFF2 = 0;
            emu->cpu().set_registers(r);
            log_out.str("");
            for (int i = 0; i < 160; ++i) emu->run_frame();      // block A ends ~frame 100, its gap is 50 frames
            const bool no_hold = log_out.str().find("TZX: deck held") == std::string::npos;
            check("TZXP-15", "a program that polls the port through a block's 1000 ms gap does not make the deck hold there (only a hold restarts the poll run)",
                  ok && no_hold && emu->tzx_tape().is_playing());
        }
        // A stop (or the end of the tape) right after a PAUSE: the high level ZOT's
        // end-of-pause toggle leaves is not an edge on the tape, so no 1 ms tail
        // (TZX 1.20: a pause ends low; libspectrum/FUSE play no such pulse).
        // Level 0 for the whole pause remainder, the deck stops at the pause end.
        auto after_pause = [&](const char* name, const Bytes& blk, const Bytes& tail, uint64_t Te, size_t end_off) {
            auto d = open(name, concat({kHeader, blk, tail}), false, false, true);
            const uint64_t pe = Te + 1000ULL * 3500;
            std::string bad = levels(*d, Te, {{3500, 0}, {1000 * 3500 - 1, 0}});
            const bool before = d->t.is_playing();
            const uint8_t lv = d->step(pe);
            const bool stopped = !d->t.is_playing();
            const uint8_t lv2 = d->step(pe + 5000);
            return std::make_tuple(d->ok && bad.empty() && before && stopped && lv == 0 && lv2 == 0 &&
                                   offset_of(*d) == static_cast<int>(end_off),
                                   bad + " lv=" + std::to_string(lv) + " lv2=" + std::to_string(lv2) +
                                   " stopped=" + std::to_string(stopped) + " off=" + std::to_string(offset_of(*d)));
        };
        {   // TZXP-16
            auto [ok, why] = after_pause("p16.tzx", HI(1000), {}, TeHI, kHeader.size() + HI(1000).size());
            check("TZXP-16", "end of the tape after a pause that followed a rising last edge: level stays low after the pause, the deck stops at the pause end (no phantom pulse)", ok, why);
        }
        {   // TZXP-17
            auto [ok, why] = after_pause("p17.tzx", HI(1000), STOP20, TeHI, kHeader.size() + HI(1000).size() + STOP20.size());
            check("TZXP-17", "a stop block after a pause that followed a rising last edge: level stays low after the pause, the deck stops at the pause end (no phantom pulse)", ok, why);
        }
        {   // TZXP-18
            auto [ok, why] = after_pause("p18.tzx", LO(1000), {}, TeLO, kHeader.size() + LO(1000).size());
            check("TZXP-18", "end of the tape after a pause that followed a falling last edge: level stays low, the deck stops at the pause end (no phantom pulse)", ok, why);
        }
        {   // TZXP-19
            auto [ok, why] = after_pause("p19.tzx", LO(1000), STOP20, TeLO, kHeader.size() + LO(1000).size() + STOP20.size());
            check("TZXP-19", "a stop block after a pause that followed a falling last edge: level stays low, the deck stops at the pause end (no phantom pulse)", ok, why);
        }
        {   // TZXP-20
            // A set-level-high block AFTER the pause is a real level: the stop still finishes it.
            const Bytes setlevel1 = concat({{0x2B}, le32(1), {1}});
            auto d = open("p20.tzx", concat({kHeader, LO(1000), setlevel1, STOP20}), false, false, true);
            const uint64_t pe = TeLO + 1000ULL * 3500;
            d->step(pe - 1);
            const uint8_t l1 = d->step(pe + 1), l2 = d->step(pe + 3499);
            const uint8_t l3 = d->step(pe + 3500);
            check("TZXP-20", "a set-level-high block after a pause is a real level: a stop after it holds it 1 ms, then stops low",
                  d->ok && l1 == 1 && l2 == 1 && l3 == 0 && !d->t.is_playing(),
                  std::to_string(l1) + std::to_string(l2) + std::to_string(l3));
        }

        {   // TZXP-21
            // A paused block, then a block that ends high with pause 0, then a stop: the stop's
            // tail belongs to the SECOND block's real edge (the earlier pause must not suppress it).
            const uint64_t pe = TeLO + 1000ULL * 3500, Te2 = pe + 51114;
            auto d = open("p21.tzx", concat({kHeader, LO(1000), HI(0), STOP20, TONE4}), false, false, true);
            std::string bad = levels(*d, Te2, {{1, 1}, {3499, 1}});
            const uint8_t lv = d->step(Te2 + 3500);
            check("TZXP-21", "a stop after a pause-0 block that ends high keeps its 1 ms tail even when an earlier block had a pause",
                  d->ok && bad.empty() && !d->t.is_playing() && lv == 0 &&
                  offset_of(*d) == static_cast<int>(kHeader.size() + LO(1000).size() + HI(0).size() + STOP20.size()),
                  bad + " lv=" + std::to_string(lv));
        }
        {   // TZXP-22
            const uint64_t pe = TeLO + 1000ULL * 3500, Te2 = pe + 51114;
            auto d = open("p22.tzx", concat({kHeader, LO(1000), HI(0)}), false, false, true);
            std::string bad = levels(*d, Te2, {{1, 1}, {3499, 1}});
            const uint8_t lv = d->step(Te2 + 3500);
            check("TZXP-22", "the end of the tape after a pause-0 block that ends high keeps its 1 ms tail even when an earlier block had a pause",
                  d->ok && bad.empty() && !d->t.is_playing() && lv == 0 &&
                  offset_of(*d) == static_cast<int>(kHeader.size() + LO(1000).size() + HI(0).size()),
                  bad + " lv=" + std::to_string(lv));
        }

        // ROM level: the 48K ROM's LD-BYTES in real time is the consumer.
        const Bytes body5 = tap_body(0xFF, {1, 2, 3, 4, 5});
        const Bytes follow = b10(tap_body(0x00, Bytes(17, 0x20)));
        auto rom_case = [&](const char* name, const Bytes& tape) {
            Case c; c.tzx = true; c.path = write_file(name, tape);
            return c;
        };
        {   // TZXP-03
            Result r = run(rom_case("p03.tzx", concat({kHeader, b11(3224, 1, body5), follow})), false, 600);
            check("TZXP-03", "LD-BYTES in real time loads a block whose last edge goes high and that is followed by a 1 ms pause",
                  r.built && r.reached && carry(r) && r.mem[0] == 1 && r.mem[4] == 5,
                  "reached=" + std::to_string(r.reached) + " AF=" + std::to_string(r.r.AF));
        }
        {   // TZXP-09
            Result r = run(rom_case("p09.tzx", concat({kHeader, b11(3224, 0, body5), STOP20, follow})), false, 600);
            check("TZXP-09", "LD-BYTES in real time loads a block whose last edge goes high and that is followed by a stop block",
                  r.built && r.reached && carry(r) && r.mem[0] == 1 && r.mem[4] == 5,
                  "reached=" + std::to_string(r.reached) + " AF=" + std::to_string(r.r.AF));
        }
        {   // TZXP-10
            const Bytes first = concat({{0x10}, le16(0), le16(static_cast<uint32_t>(body5.size())), body5});
            Result r = run(rom_case("p10.tzx", concat({kHeader, first, STOP20, follow})), false, 600, 150);
            check("TZXP-10", "a ROM load that reaches a stop block does not resume the deck: loaded, and the deck is still held at the next block 150 frames later",
                  r.built && r.reached && carry(r) && r.mem[0] == 1 && r.mem[4] == 5 && r.deck_held &&
                  r.deck_offset == static_cast<int>(kHeader.size() + first.size() + STOP20.size()),
                  "reached=" + std::to_string(r.reached) + " AF=" + std::to_string(r.r.AF) + " held=" +
                  std::to_string(r.deck_held) + " offset=" + std::to_string(r.deck_offset));
        }
        {   // TZXP-11
            auto b10p = [](const Bytes& body, uint32_t pause) {
                return concat({{0x10}, le16(pause), le16(static_cast<uint32_t>(body.size())), body});
            };
            const Bytes dataA = tap_body(0xFF, {1, 2, 3, 4, 5}), dataB = tap_body(0xFF, {6, 7, 8, 9});
            const std::string path = write_file("p11.tzx", concat({kHeader, b10p(dataA, 0), STOP20, b10p(dataB, 1000)}));
            bool all = true; std::string bad;
            for (int n = 0; n < 8; ++n) {
                auto emu = std::make_unique<Emulator>();
                EmulatorConfig cfg; cfg.type = MachineType::ZX48K; cfg.rewind_buffer_frames = 0; cfg.tape_auto_play = true;
                const bool ok = emu->init(cfg) && emu->load_tzx(path, false);
                Bytes prog = {0xF3}; prog.insert(prog.end(), static_cast<size_t>(n), 0x00);
                prog.insert(prog.end(), {0xED, 0x78, 0x18, 0xFC});     // IN A,(C); JR $-2: one read per 24 T
                for (size_t i = 0; i < prog.size(); ++i) emu->mmu().write(uint16_t(0x8000 + i), prog[i]);
                auto r = emu->cpu().get_registers();
                r.PC = 0x8000; r.SP = 0x9000; r.BC = 0xFFFE; r.IFF1 = r.IFF2 = 0;
                emu->cpu().set_registers(r);
                uint64_t t_hold = 0, t_res = 0;
                while (emu->monotonic_tstates() < 30000000ULL) {
                    emu->execute_single_instruction();
                    if (!t_hold && emu->tzx_tape().is_held()) t_hold = emu->monotonic_tstates();
                    if (t_hold && emu->tzx_tape().is_playing()) { t_res = emu->monotonic_tstates(); break; }
                }
                // 32 reads, 24 T apart, are 31 intervals; the 24 T slack is the instruction in which
                // the hold was first seen (measured after it ends).
                if (!ok || !t_hold || !t_res || t_res - t_hold < 31 * 24 - 24) {
                    all = false;
                    bad += " n=" + std::to_string(n) + ":" + std::to_string(t_hold) + "/" + std::to_string(t_res);
                }
            }
            check("TZXP-11", "after a stop block holds the deck, auto play needs a fresh run of polling reads (about 31 read intervals) to resume it, at every instruction phase",
                  all, bad);
        }
    }

    run_block_browse_rows();
    run_play_stop_tzx_rows();
    run_play_stop_tzx_rom_rows();
    run_play_stop_tzx_emulator_rows();

    Log::emulator()->sinks().pop_back();
    if (!keep) std::filesystem::remove_all(g_root, ec);

    std::printf("\n===============================================\n");
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n",
                total, passed, failed, 0);
    return failed == 0 ? 0 : 1;
}
