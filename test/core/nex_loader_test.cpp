// NEX loader screen-ingest test — issue #68.
//
// Oracle: the reference NextZXOS loader, tbblue/src/asm/nexload/nexload.asm
// (Jim Bagley / Robin Verhagen-Guest, GPLv3). This is a FILE-FORMAT
// convention, not hardware, so the loader source — not the VHDL — is the
// authority for where each screen block lands. The VHDL is consulted only
// to explain WHY the layout has a hole (see below).
//
// The three 12288-byte screen formats (LoRes, HiRes, HiColour) are loaded
// by the shipped `ELSE` path of each block as TWO 6144-byte freads with a
// 2048-byte hole between them:
//
//   LoRes    nexload.asm:472  ld ix,$4000 : ld bc,$1800 : call fread
//                        :474  ld ix,$6000 : ld bc,$1800 : call fread
//   HiRes                :488  / :490   (identical pair)
//   HiColour             :505  / :507   (identical pair)
//
// (The `IFDEF testing` / `IFDEF testing8000` branches inside each block are
// debug-only and are not assembled into the released loader; they are not
// the oracle.)
//
// Bank 5 occupies $4000-$7FFF throughout nexload's screen ingest — it never
// remaps MMU slots 2/3, only MMU_REGISTER_6/7 (nexload.asm:441-443, :514),
// and it loads bank 5 itself with `ld ix,$4000 : ld bc,$4000`
// (nexload.asm:525). Therefore:
//
//   $4000 = bank-5 offset 0x0000   (MMU page 10, offset 0)
//   $6000 = bank-5 offset 0x2000   (MMU page 11, offset 0)   ← NOT 0x1800
//
// leaving bank-5 offset 0x1800-0x1FFF ($5800-$5FFF) never written. That
// hole is the classic ULA attribute area, which none of these three modes
// addresses: `video/lores.vhd:93-94` adds 1 to lores_addr bits 13:11
// (i.e. +0x800) when y >= 96, so the bottom 48 LoRes rows read from
// 0x2000-0x37FF and 0x1800-0x1FFF is skipped entirely.
//
// The SCREEN_ULA path is deliberately NOT split — nexload.asm:457 is a
// single `ld ix,$4000 : ld bc,$1b00 : call fread` — and is covered here as
// a control row so the split is not over-generalised.
//
// These rows drive the REAL NexLoader::load() + apply() against a real
// Emulator, so they pin the actual call sites in nex_loader.cpp rather
// than a helper in isolation.
//
// ─────────────────────────────────────────────────────────────────────
// The NEXPC0-* group (GH #164) uses the same oracle for a different
// question: the LAUNCH decision. A header PC of 0 means "load only, do
// not execute" —
//
//   nexload.asm:580-581   ld hl,(PCReg):ld sp,(SPReg)
//                         ld a,h:or l:jr z,.returnToBasic
//   nexload2.asm:408-413  ld hl,(nexHeader.PC)
//                         ld a,h : or l : jr z,returnToBasic
//                         ld sp,(nexHeader.SP)
//
// — and neither loader ever jumps to address 0. Two consequences the
// rows below pin, both read straight off the oracle:
//
//   * the header SP has no effect on that path (nexload.asm loads it one
//     instruction before the branch and `.returnToBasic` immediately
//     replaces it with `ld sp,(oldStack)`, :597-600; nexload2.asm does
//     not load it at all before its own `ld sp,(oldStack)`, :436-438);
//   * the entry-bank mapping is REVERSED, not kept — `.returnToBasicTidy`
//     (nexload.asm:602-604) remaps MMU6/7 from BANKM, and nexload2.asm's
//     `cleanupBeforeBasic` (:529-535) does the same, commented "map
//     C000..FFFF region back to BASIC bank".
//
// jnext's `--load` has no OS to return to (it resets and applies the NEX
// before one instruction runs), so it honours "keep the state the load
// produced" by running nothing at all — Emulator::set_cpu_parked().
// Every PC=0 row is paired with a PC≠0 control so the guard is proven to
// key on PC==0 and not to have simply disabled the code path.

#include "core/emulator.h"
#include "core/emulator_config.h"
#include "log_capture.h"
#include "core/nex_loader.h"
#include "core/saveable.h"
#include "platform/emulator_boot.h"   // emulator_load_routes_to_nex (GH #228)
#include "memory/mmu.h"
#include "video/layer2.h"
#include "video/palette.h"
#include "video/renderer.h"
#include "video/sprites.h"
#include "video/ula.h"

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <unistd.h>   // getpid() — per-process fixture paths, see fixture_path()
#include "../row_id.h"
#include "../nex_writer.h"

// ── Test infrastructure ───────────────────────────────────────────────

namespace {

int g_pass  = 0;
int g_fail  = 0;
int g_total = 0;

std::string g_group;

void set_group(const char* name) { g_group = name; }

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

std::string fmt(const char* f, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(buf, sizeof(buf), f, ap);
    va_end(ap);
    return buf;
}

// ── NEX fixture construction ─────────────────────────────────────────

// Screen payload byte at index i. Never 0x00 (so a byte that lands in the
// untouched hole is unambiguously distinguishable from the zero fill),
// and its 251-byte period does not divide 2048, so a block displaced by
// the buggy 0x800 offset produces different bytes at every position.
uint8_t payload_byte(size_t i) {
    return static_cast<uint8_t>(1 + (i % 251));
}

// Palette bytes. Entry i is two bytes: lo = RRRGGGBB, hi bit 0 = blue LSB.
// Deliberately drawn from a different sequence than payload_byte() so a
// screen block read 512 bytes early (the pre-#156 LoRes bug) is caught by
// content, not just by size.
uint8_t pal_lo(int i) { return static_cast<uint8_t>((i * 7 + 3) ^ 0xA5); }
uint8_t pal_hi(int i) { return static_cast<uint8_t>(i & 1); }

// The 9-bit RGB333 value NR 0x44's two-write sequence composes from one
// palette entry: first write supplies bits 8:1 (RRRGGGBB), second write
// supplies bit 0 (the blue LSB). nexload.asm:436-437.
uint16_t pal_expected_rgb333(int i) {
    return static_cast<uint16_t>((static_cast<uint16_t>(pal_lo(i)) << 1) | (pal_hi(i) & 1));
}

// Build a minimal, well-formed NEX carrying exactly one screen block of
// `screen_bytes` bytes selected by `screen_flag`, and write it to `path`.
// When `with_palette` is set a 512-byte palette block precedes the screen
// data, exactly as nexload.asm:428 reads it.
bool write_nex_fixture(const std::string& path, uint8_t screen_flag, size_t screen_bytes,
                       bool with_palette = false) {
    const size_t pal_bytes = with_palette ? 512u : 0u;
    // The header first, at its fixed 512 bytes; the blocks after it below.
    // (Sizing the vector as 512 + pal_bytes + screen_bytes up front let GCC
    // see a sum that could wrap below 4 and flag the memcpy with
    // -Wstringop-overflow.)
    std::vector<uint8_t> file(512, 0x00);

    std::memcpy(file.data() + 0, "Next", 4);
    std::memcpy(file.data() + 4, "V1.2", 4);
    file[8]  = 0;            // ram_required: 768 KB
    file[9]  = 0;            // num_banks (bitmap at +18 is all-zero)
    file[10] = screen_flag;  // screen_flags
    file[11] = 0;            // border colour
    file[12] = 0x00; file[13] = 0xFF;  // SP = 0xFF00
    file[14] = 0x00; file[15] = 0x80;  // PC = 0x8000
    // banks[112] at +18 left all-zero: no bank data follows the screen.
    file[130] = 0;  // loading_bar off
    file[132] = 0;  // loading_delay
    file[133] = 0;  // start_delay
    file[134] = 0;  // preserve_regs = 0

    file.resize(512 + pal_bytes + screen_bytes, 0x00);
    if (with_palette) {
        for (int i = 0; i < 256; ++i) {
            file[512 + i * 2]     = pal_lo(i);
            file[512 + i * 2 + 1] = pal_hi(i);
        }
    }
    for (size_t i = 0; i < screen_bytes; ++i) {
        file[512 + pal_bytes + i] = payload_byte(i);
    }

    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
    return static_cast<bool>(f);
}

// Per-process temp path for a fixture. The PID is load-bearing, not
// cosmetic: two copies of this suite running at once — which is the
// normal state of this project (parallel agent worktrees, and the
// reviewer guidance to run mutation cycles concurrently) — otherwise
// pick the SAME /tmp name, and one deletes or truncates the other's
// fixture between write and load. Measured before the PID went in:
// 8 spurious `NEX fixture failed to load/apply` failures in 72 runs of
// six concurrent copies, sometimes a single row, which is exactly the
// shape of an unreproducible one-row triplet failure.
std::string fixture_path(const char* tag) {
    return (std::filesystem::temp_directory_path() /
            ("jnext_nexload_test_" + std::string(tag) + "_" +
             std::to_string(::getpid()) + ".nex")).string();
}

// Read one byte of bank 5 (16 KB, offsets 0x0000-0x3FFF) back through the
// same temp-slot-7 MMU mapping the loader writes through, so the readback
// traverses identical rebuild_ptr() / bank-5 dual-port VRAM machinery
// rather than assuming a physical RAM layout.
uint8_t read_bank5(Mmu& mmu, size_t off) {
    constexpr int      TEMP_SLOT = 7;
    constexpr uint16_t SLOT_BASE = 0xE000;
    const uint8_t saved = mmu.get_page(TEMP_SLOT);
    mmu.set_page(TEMP_SLOT, static_cast<uint8_t>(10 + off / 0x2000));
    const uint8_t v = mmu.read(static_cast<uint16_t>(SLOT_BASE + (off % 0x2000)));
    mmu.set_page(TEMP_SLOT, saved);
    return v;
}

// Compare bank-5 [dst_off, dst_off+len) against payload [src_off, ...).
// Returns true on full match; otherwise reports the first mismatch.
bool bank5_matches_payload(Mmu& mmu, size_t dst_off, size_t src_off, size_t len,
                           size_t& bad_at, uint8_t& got, uint8_t& want) {
    for (size_t i = 0; i < len; ++i) {
        const uint8_t g = read_bank5(mmu, dst_off + i);
        const uint8_t w = payload_byte(src_off + i);
        if (g != w) {
            bad_at = dst_off + i;
            got = g;
            want = w;
            return false;
        }
    }
    bad_at = 0; got = 0; want = 0;
    return true;
}

// The 2048-byte hole at bank-5 0x1800-0x1FFF must contain no payload byte.
// After a load into a freshly init()ed machine it reads 0x00 because init()
// zero-fills RAM (apply() clears only the attributes, GH #454); the point of
// the row is that no screen byte was written there.
bool bank5_hole_untouched(Mmu& mmu, size_t& bad_at, uint8_t& got) {
    for (size_t off = 0x1800; off < 0x2000; ++off) {
        const uint8_t g = read_bank5(mmu, off);
        if (g != 0x00) {
            bad_at = off;
            got = g;
            return false;
        }
    }
    bad_at = 0; got = 0;
    return true;
}

struct LoadedFixture {
    Emulator emu;
    bool     ok = false;
    uint64_t payload_offset = 0;   ///< NexLoader::payload_offset() after load()

    LoadedFixture(uint8_t screen_flag, size_t screen_bytes, const char* tag,
                  bool with_palette = false) {
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        emu.init(cfg);

        const std::string path = fixture_path(tag);

        if (!write_nex_fixture(path, screen_flag, screen_bytes, with_palette)) return;

        NexLoader loader;
        if (loader.load(path)) {
            payload_offset = loader.payload_offset();
            ok = loader.apply(emu);
        }
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
};

// ── GH #164 launch-decision fixtures ─────────────────────────────────

// Build a minimal, well-formed NEX carrying exactly one 16 KB bank plus
// the header fields the launch decision reads. The bank is filled with
// payload_byte() (never 0x00, 251-byte period) and `lead` overwrites its
// first bytes, which lets a control fixture plant executable code at the
// bank's start.
bool write_nex_bank_fixture(const std::string& path, uint16_t pc, uint16_t sp,
                            uint8_t preserve_regs, uint8_t entry_bank,
                            uint8_t bank_no, const std::vector<uint8_t>& lead,
                            uint8_t start_delay = 0,
                            const char* version = "V1.2") {
    constexpr size_t BANK = 16384;
    std::vector<uint8_t> file(512 + BANK, 0x00);

    std::memcpy(file.data() + 0, "Next", 4);
    std::memcpy(file.data() + 4, version, 4);
    file[8]  = 0;  // ram_required: 768 KB
    file[9]  = 1;  // num_banks — matches the single bitmap entry below
    file[10] = 0;  // screen_flags: no screen block
    file[11] = 7;  // border colour
    file[12] = static_cast<uint8_t>(sp & 0xFF);
    file[13] = static_cast<uint8_t>(sp >> 8);
    file[14] = static_cast<uint8_t>(pc & 0xFF);
    file[15] = static_cast<uint8_t>(pc >> 8);
    file[18 + bank_no] = 1;   // bank presence bitmap
    file[130] = 0;            // loading_bar off
    file[132] = 0;            // loading_delay
    file[133] = start_delay;
    file[134] = preserve_regs;
    file[139] = entry_bank;

    for (size_t i = 0; i < BANK; ++i) file[512 + i] = payload_byte(i);
    for (size_t i = 0; i < lead.size() && i < BANK; ++i) file[512 + i] = lead[i];

    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
    return static_cast<bool>(f);
}

// NOTE: fixture_path() above is shared — it carries the PID, which the
// NEXPC0 rows need for exactly the reason its comment gives (concurrent
// mutation runs would otherwise fight over one /tmp name).

std::string tape_fixture_path(const char* tag, const char* ext) {
    return (std::filesystem::temp_directory_path() /
            ("jnext_nexpc0_" + std::string(tag) + "_" +
             std::to_string(::getpid()) + "." + ext)).string();
}

// One 19-byte header block + one data block — enough for TapLoader::load()
// to accept the file; the rows only care that attaching it un-parks.
bool write_tap_fixture(const std::string& path) {
    std::vector<uint8_t> t;
    auto push_block = [&](const std::vector<uint8_t>& body) {
        const uint16_t len = static_cast<uint16_t>(body.size());
        t.push_back(len & 0xFF);
        t.push_back(static_cast<uint8_t>(len >> 8));
        t.insert(t.end(), body.begin(), body.end());
    };
    std::vector<uint8_t> hdr(19, 0);
    hdr[0] = 0x00;                       // flag: header
    hdr[1] = 3;                          // type: CODE
    std::memcpy(&hdr[2], "probe     ", 10);
    hdr[12] = 0x10;                      // length 16
    hdr[14] = 0x00; hdr[15] = 0x90;      // start 0x9000
    uint8_t p = 0; for (int i = 0; i < 18; ++i) p ^= hdr[i]; hdr[18] = p;
    push_block(hdr);
    std::vector<uint8_t> dat(18, 0);
    dat[0] = 0xFF;                       // flag: data
    for (int i = 1; i <= 16; ++i) dat[i] = static_cast<uint8_t>(0xA0 + i);
    p = 0; for (int i = 0; i < 17; ++i) p ^= dat[i]; dat[17] = p;
    push_block(dat);
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(reinterpret_cast<const char*>(t.data()), static_cast<std::streamsize>(t.size()));
    return static_cast<bool>(f);
}

// "ZXTape!" 0x1A + v1.20 + one 0x10 standard-speed data block.
bool write_tzx_fixture(const std::string& path) {
    std::vector<uint8_t> t = {'Z','X','T','a','p','e','!',0x1A, 1, 20};
    t.push_back(0x10);                       // standard speed data block
    t.push_back(0xE8); t.push_back(0x03);    // pause 1000 ms
    std::vector<uint8_t> dat(18, 0);
    dat[0] = 0xFF;
    for (int i = 1; i <= 16; ++i) dat[i] = static_cast<uint8_t>(0xA0 + i);
    uint8_t p = 0; for (int i = 0; i < 17; ++i) p ^= dat[i]; dat[17] = p;
    t.push_back(static_cast<uint8_t>(dat.size() & 0xFF));
    t.push_back(static_cast<uint8_t>(dat.size() >> 8));
    t.insert(t.end(), dat.begin(), dat.end());
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(reinterpret_cast<const char*>(t.data()), static_cast<std::streamsize>(t.size()));
    return static_cast<bool>(f);
}

// A minimal valid RZX carrying NO embedded snapshot: "RZX!" header, a
// creator block, and an uncompressed input-recording block. The absent
// snapshot is the point — with one, load_rzx() routes through
// load_sna/load_szx, which reset and therefore un-park by themselves, so
// only this shape reaches the resume call in load_rzx().
bool write_rzx_fixture(const std::string& path, uint32_t frames) {
    std::vector<uint8_t> r;
    auto u16 = [&](uint16_t v) { r.push_back(v & 0xFF); r.push_back(static_cast<uint8_t>(v >> 8)); };
    auto u32 = [&](uint32_t v) { for (int i = 0; i < 4; ++i) r.push_back((v >> (8 * i)) & 0xFF); };

    // Header: "RZX!" + major + minor + flags   (rzx.h:125-132)
    for (char c : std::string("RZX!")) r.push_back(static_cast<uint8_t>(c));
    r.push_back(0); r.push_back(13);
    u32(0);

    // Creator block: id + len(29) + 20-byte name + major + minor (rzx.h:139-147)
    r.push_back(0x10);
    u32(29);
    { const std::string name = "jnext-test";
      for (size_t i = 0; i < 20; ++i)
          r.push_back(i < name.size() ? static_cast<uint8_t>(name[i]) : 0); }
    u16(0); u16(1);

    // Input recording: id + len + num_frames + reserved + initial_tstates
    // + flags(uncompressed), then one 4-byte frame each with no IN values
    // (rzx.h:177-186, :205-212).
    const uint32_t frame_bytes = frames * 4;
    r.push_back(0x80);
    u32(18 + frame_bytes);
    u32(frames);
    r.push_back(0);
    u32(0);
    u32(0);                       // flags: not compressed
    for (uint32_t i = 0; i < frames; ++i) { u16(1000); u16(0); }

    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(reinterpret_cast<const char*>(r.data()), static_cast<std::streamsize>(r.size()));
    return static_cast<bool>(f);
}

// RIFF/WAVE, 8-bit unsigned mono, 8000 Hz, 800 samples of square wave.
bool write_wav_fixture(const std::string& path) {
    constexpr uint32_t RATE = 8000, NSAMP = 800;
    std::vector<uint8_t> w;
    auto u32 = [&](uint32_t v) { for (int i = 0; i < 4; ++i) w.push_back((v >> (8 * i)) & 0xFF); };
    auto u16 = [&](uint16_t v) { for (int i = 0; i < 2; ++i) w.push_back((v >> (8 * i)) & 0xFF); };
    for (char c : std::string("RIFF")) w.push_back(static_cast<uint8_t>(c));
    u32(36 + NSAMP);
    for (char c : std::string("WAVEfmt ")) w.push_back(static_cast<uint8_t>(c));
    u32(16); u16(1); u16(1); u32(RATE); u32(RATE); u16(1); u16(8);
    for (char c : std::string("data")) w.push_back(static_cast<uint8_t>(c));
    u32(NSAMP);
    for (uint32_t i = 0; i < NSAMP; ++i) w.push_back((i / 20) % 2 ? 0xC0 : 0x40);
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(reinterpret_cast<const char*>(w.data()), static_cast<std::streamsize>(w.size()));
    return static_cast<bool>(f);
}

// Read one byte of an arbitrary physical 8K page through the same
// temp-slot-7 mapping the loader writes through.
uint8_t read_page(Mmu& mmu, uint8_t page, size_t off) {
    const uint8_t saved = mmu.get_page(7);
    mmu.set_page(7, page);
    const uint8_t v = mmu.read(static_cast<uint16_t>(0xE000 + off));
    mmu.set_page(7, saved);
    return v;
}

// Registers seeded before apply() so "the launch decision left them
// alone" is distinguishable from "the launch decision wrote them". Every
// value differs from both the header's and the reset branch's.
constexpr uint16_t kSeedPC = 0x1234;
constexpr uint16_t kSeedSP = 0x4321;
constexpr uint16_t kSeedBC = 0xBEEF;
constexpr uint16_t kHdrSP  = 0x58FF;   // same value the ped7g fixtures carry
constexpr uint16_t kHdrPC  = 0x8000;   // control entry point (bank 2 @ $8000)
constexpr uint8_t  kSeedP6 = 0x2A;     // pre-apply MMU slot 6/7 pages
constexpr uint8_t  kSeedP7 = 0x2B;

// A loaded emulator on which apply() was called DIRECTLY (no reset), with
// the registers and MMU slots 6/7 seeded first.
struct AppliedFixture {
    Emulator emu;
    bool     ok = false;

    AppliedFixture(uint16_t pc, uint8_t preserve_regs, uint8_t entry_bank, const char* tag) {
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        emu.init(cfg);

        Z80Registers regs = emu.cpu().get_registers();
        regs.PC = kSeedPC;
        regs.SP = kSeedSP;
        regs.BC = kSeedBC;
        emu.cpu().set_registers(regs);
        emu.mmu().set_page(6, kSeedP6);
        emu.mmu().set_page(7, kSeedP7);

        const std::string path = fixture_path(tag);
        if (!write_nex_bank_fixture(path, pc, kHdrSP, preserve_regs, entry_bank, 2, {}))
            return;

        NexLoader loader;
        if (loader.load(path)) ok = loader.apply(emu);
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
};

// Three rows per 12288-byte split screen format.
//
// `with_palette` must be set for SCREEN_LORES: with NO_PAL clear, a LoRes
// NEX is REQUIRED to carry a 512-byte palette block ahead of the screen
// (nexload.asm:426-427), so a fixture without one is not a well-formed
// file and the loader now rejects it as truncated. The screen assertions
// below are unaffected — they index the screen payload, not the file.
void test_split_screen(const char* tag, uint8_t screen_flag,
                       const char* id_first, const char* id_second, const char* id_hole,
                       const char* asm_first, const char* asm_second,
                       bool with_palette = false) {
    constexpr size_t HALF = 6144;
    LoadedFixture f(screen_flag, 2 * HALF, tag, with_palette);
    if (!f.ok) {
        check(id_first,  "NEX fixture failed to load/apply", false, "load+apply returned false");
        check(id_second, "NEX fixture failed to load/apply", false, "load+apply returned false");
        check(id_hole,   "NEX fixture failed to load/apply", false, "load+apply returned false");
        return;
    }
    Mmu& mmu = f.emu.mmu();

    size_t bad = 0; uint8_t got = 0, want = 0;

    bool first_ok = bank5_matches_payload(mmu, 0x0000, 0, HALF, bad, got, want);
    check(id_first,
          "first 6144 bytes of the screen block land at bank-5 0x0000-0x17FF "
          "(nexload.asm ld ix,$4000 : ld bc,$1800 : call fread)",
          first_ok,
          fmt("%s: bank5[0x%04zX]=0x%02X want 0x%02X", asm_first, bad, got, want));

    bool second_ok = bank5_matches_payload(mmu, 0x2000, HALF, HALF, bad, got, want);
    check(id_second,
          "second 6144 bytes land at bank-5 0x2000-0x37FF, NOT at 0x1800 "
          "(nexload.asm ld ix,$6000 : ld bc,$1800 : call fread) — issue #68",
          second_ok,
          fmt("%s: bank5[0x%04zX]=0x%02X want 0x%02X", asm_second, bad, got, want));

    bool hole_ok = bank5_hole_untouched(mmu, bad, got);
    check(id_hole,
          "the 2048-byte hole at bank-5 0x1800-0x1FFF ($5800-$5FFF) receives no "
          "screen byte — the attribute area lores.vhd:93-94 skips (issue #68)",
          hole_ok,
          fmt("bank5[0x%04zX]=0x%02X want 0x00 (screen data leaked into the hole)", bad, got));
}

// ── GH #166: HEADER_DONTRESETNEXTREGS gating ─────────────────────────
//
// Oracle A, <= V1.2 — nexload.asm:323
//
//     ld a,($c000+HEADER_DONTRESETNEXTREGS):or a:jp nz,.dontresetregs
//
// jumps to the `.dontresetregs` label at :422, so the block the flag
// skips is EXACTLY :324-:408 — ";Reset All registers" through
// `NEXTREG_nn MMU_REGISTER_1,255` (:409 is the `jr .dontresetregs`
// that closes it).
//
// The boundary is the whole point of these rows. Four NR writes that
// `NexLoader::apply()` makes have their oracle in nexload's
// UNCONDITIONAL prologue at :266-:274, ABOVE the gate, and so must
// still happen when the flag is set:
//
//     :266  NEXTREG_nn 66,15                   → NR 0x42 = 0x0F
//     :267  NEXTREG_nn PALETTE_CONTROL,0       → NR 0x43 = 0x00
//     :269  NEXTREG_nn PALETTE_INDEX,$18       → NR 0x40 = 0x18
//     :270  NEXTREG_nn PALETTE_VALUE,$e3       → NR 0x41 = 0xE3
//     :274  NEXTREG_nn SPRITE_CONTROL,SLU+VIS  → NR 0x15 = 0x01
//
// (NR 0x42 / 0x43 / 0x15 are ALSO written inside the gated block at
// :395 / :394 / :370, but the prologue copy is unconditional, so the
// net effect of the pair is unconditional. The ULA palette entry 0x18
// pair at :269-:270 is written NOWHERE else — which is why it is the
// wrong register to probe the gate with, despite being the obvious
// candidate, and why NEXORD-06 above depends on it running.)
//
// Oracle B, V1.3 — nexload2.asm:781-783, inside
// `setupBeforeBlockLoading`:
//
//     ld a,(nexHeader.PRESERVENEXTREG)
//     or a
//     ret nz    ; "next regs should be preserved, only 28MHz is set, keep others"
//
// The two loaders disagree on exactly one register jnext writes ABOVE
// its gate: NR 0x07 (28 MHz turbo) is INSIDE nexload.asm's gate (:365)
// but ABOVE nexload2's (:777). A V1.3 file can only be loaded by
// nexload2 — the distro loader cannot parse it — so jnext follows
// whichever loader would really handle the file. NEXPR-V13-01/02 pin
// that.
//
// They disagree about the PROLOGUE too, and that is GH #171: nexload2
// has no unconditional prologue at all, so on the V1.3 path the four
// registers above are preserve-gated as well, each with its own oracle
// BELOW the :781-783 `ret nz`:
//
//     nexload2.asm:886-:888  nextRegResetData sets ten regs from $12,
//                            the fourth being $15 → 0x01
//     nexload2.asm:907-:908  nextRegResetData sets $42/$43 → 0x0F / 0
//     nexload2.asm:847       NR 0x43 ends at 0 after the palette resets
//
// The ULA palette 0x18 pair is the odd one out: nexload2 writes 0xE3 at
// ULA index 0x18 on NEITHER branch, so it is nexload.asm-only and
// follows the loader rather than the flag. NEXPR-V13-03..07 pin the
// V1.3 preserve branch; NEXPR-V13R-01/02 pin that NR 0x42 / 0x15 ARE
// still written on the V1.3 reset branch (or an over-eager `!is_v13()`
// gate would pass), and NEXPR-V13R-03 pins that pal[0x18] is NOT — the
// one write whose gate carries no flag term, so BOTH of its V1.3
// branches need their own row.
//
// Each register is set to a SENTINEL that differs both from jnext's
// power-on value and from the value the reset block writes, so the two
// branches are distinguishable in every row.

// Registers probed, with their sentinel and the value the gated reset
// block installs. EVERY sentinel differs from BOTH the emulator's
// power-on value and the value the reset block writes, so no row can
// pass because a sentinel write silently did nothing.
//
// NR 0x07 reads back as (actual << 4) | requested (emulator.cpp:1449),
// so the sentinel 0x01 (7 MHz) reads 0x11, the <= V1.2 flag-set branch's
// unconditional 14 MHz (nexload.asm:260 `Set14mhz`) reads 0x22 and the reset
// 0x03 reads 0x33 — and none is the power-on 0x00.
constexpr uint8_t kSentinel07 = 0x01, kKeep07 = 0x22, kReset07 = 0x33;
constexpr uint8_t kSentinel12 = 0x0A, kReset12 = 0x09;  // nexload.asm:367
constexpr uint8_t kSentinel13 = 0x0E, kReset13 = 0x0C;  // nexload.asm:368
constexpr uint8_t kSentinel14 = 0x5A, kReset14 = 0xE3;  // nexload.asm:369
constexpr uint8_t kSentinel16 = 0x77, kReset16 = 0x00;  // nexload.asm:371
constexpr uint8_t kSentinel4B = 0x2C, kReset4B = 0xE3;  // nexload.asm:405
// Always-run prologue registers (:266-:274).
constexpr uint8_t kSentinel42 = 0x3F, kAlways42 = 0x0F;  // nexload.asm:266
constexpr uint8_t kSentinel43 = 0x10, kAlways43 = 0x00;  // nexload.asm:267-268
// ...and where nexload.asm's gated reset block leaves it: the last palette it
// sweeps is the sprite first palette (`NEXTREG_nn 67,32`, :402).
constexpr uint8_t kReset43 = 0x20;
constexpr uint8_t kSentinel15 = 0x84, kAlways15 = 0x01;  // nexload.asm:274
constexpr uint8_t kSentinelPal18 = 0x99, kAlwaysPal18 = 0xE3;  // nexload.asm:269-270
// NR 0x40 (palette index) after the load.
//
// The sentinel is deliberately NOT 0x19. Writing the pal[0x18] sentinel
// through NR 0x41 auto-increments the index to 0x19 all by itself, so a
// fixture that stopped there would leave the index at exactly the value
// the flag-set branch is supposed to prove the PRODUCTION :269-:270
// pair put it at — and NEXPR-KEEP-07 would pass with that pair deleted.
// It did, and a reviewer caught it. Stamping a third, unrelated value
// over the index breaks that shared side effect, so KEEP-07 now fails
// both when the :269-:270 pair is removed and when the trailing
// NR 0x40 = 0 is un-gated.
constexpr uint8_t kSentinel40 = 0x7E;
constexpr uint8_t kReset40 = 0x00, kKeep40 = 0x19;
// NR 0x43's end state on the V1.3 reset branch (nexload2.asm:847). Same
// value as kAlways43, different oracle: that one is nexload.asm's
// unconditional prologue, this one is where nexload2's palette resets
// settle the register after the tilemap seed has borrowed it (GH #173).
constexpr uint8_t kV13Reset43 = 0x00;

// A minimal, screen-less, bank-less NEX carrying `preserve_regs` at
// header offset 134. No screen block means nothing downstream of the
// NextREG init can write a NextREG and mask the probe — in particular
// none of the set_loading_screen_display() paths run.
bool write_preserve_nex(const std::string& path, uint8_t preserve_regs, const char* version) {
    std::vector<uint8_t> file(512, 0x00);

    std::memcpy(file.data() + 0, "Next", 4);
    std::memcpy(file.data() + 4, version, 4);
    file[8]  = 0;     // ram_required: 768 KB
    file[9]  = 0;     // num_banks
    file[10] = 0;     // screen_flags: none (so no SCREEN_EXT2 / screen_flags2)
    file[11] = 0;     // border colour
    file[12] = 0x00; file[13] = 0xFF;  // SP = 0xFF00
    file[14] = 0x00; file[15] = 0x80;  // PC = 0x8000
    file[130] = 0;    // loading_bar off
    file[132] = 0;    // loading_delay
    file[133] = 0;    // start_delay
    file[134] = preserve_regs;
    // V1.3 fields (142-158, 508) stay zero: no copper block, no checksum,
    // banks_offset 0 (derived), screen_flags2 unused because bit 6 is clear.

    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
    return static_cast<bool>(f);
}

// Boot an emulator, stamp every probe register with its sentinel (this
// stands in for the machine state a launcher left behind), then run the
// real load() + apply().
struct PreserveFixture {
    Emulator emu;
    bool     ok = false;

    PreserveFixture(uint8_t preserve_regs, const char* tag, const char* version = "V1.2") {
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        emu.init(cfg);

        NextReg& nr = emu.nextreg();
        // ULA palette entry 0x18 first: it needs NR 0x43 pointing at the
        // ULA first palette, and NR 0x43's own sentinel is set last.
        nr.write(0x43, 0x00);
        nr.write(0x40, 0x18);
        nr.write(0x41, kSentinelPal18);
        // Then stamp the index with a value the pal[0x18] write cannot
        // have produced — see kSentinel40.
        nr.write(0x40, kSentinel40);

        nr.write(0x07, kSentinel07);
        nr.write(0x12, kSentinel12);
        nr.write(0x13, kSentinel13);
        nr.write(0x14, kSentinel14);
        nr.write(0x15, kSentinel15);
        nr.write(0x16, kSentinel16);
        nr.write(0x42, kSentinel42);
        nr.write(0x4B, kSentinel4B);
        nr.write(0x43, kSentinel43);

        const std::string path = fixture_path((std::string("preserve_") + tag).c_str());

        if (!write_preserve_nex(path, preserve_regs, version)) return;

        NexLoader loader;
        if (loader.load(path)) {
            ok = loader.apply(emu);
        }
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    // ULA first-palette entry 0x18, as the 8-bit RRRGGGBB the loader
    // wrote. Reading it through NR 0x41 needs NR 0x43 / NR 0x40 pointed
    // at it, so this MUTATES both — every caller reads those two
    // registers' own rows first.
    uint8_t ula_palette_18() {
        NextReg& nr = emu.nextreg();
        nr.write(0x43, 0x00);
        nr.write(0x40, 0x18);
        return nr.read(0x41);   // pure read: does not advance the index
    }
};

void check_nr(const char* id, PreserveFixture& f, uint8_t reg, uint8_t want,
              const char* desc, const char* asm_cite) {
    const uint8_t got = f.emu.nextreg().read(reg);
    check(id, desc, got == want,
          fmt("%s: NR 0x%02X = 0x%02X, want 0x%02X", asm_cite, reg, got, want));
}

void fail_all(std::initializer_list<const char*> ids) {
    for (const char* id : ids) {
        check(id, "NEX fixture failed to load/apply", false, "load+apply returned false");
    }
}

void test_preserve_nextregs() {
    // ── preserve_regs = 0 → nexload.asm:324-408 RUNS ─────────────────
    {
        PreserveFixture f(0, "reset");
        if (!f.ok) {
            fail_all({"NEXPR-RESET-01", "NEXPR-RESET-02", "NEXPR-RESET-03", "NEXPR-RESET-04",
                      "NEXPR-RESET-05", "NEXPR-RESET-06", "NEXPR-RESET-07", "NEXPR-ALWAYS-05",
                      "NEXPR-ALWAYS-06", "NEXPR-ALWAYS-07", "NEXPR-ALWAYS-08"});
        } else {
            check_nr("NEXPR-RESET-01", f, 0x07, kReset07,
                     "DONTRESETNEXTREGS=0: NR 0x07 is reset to turbo 28 MHz",
                     "nexload.asm:365");
            check_nr("NEXPR-RESET-02", f, 0x12, kReset12,
                     "DONTRESETNEXTREGS=0: NR 0x12 is reset to Layer 2 bank 9",
                     "nexload.asm:367");
            check_nr("NEXPR-RESET-03", f, 0x13, kReset13,
                     "DONTRESETNEXTREGS=0: NR 0x13 is reset to Layer 2 shadow bank 12",
                     "nexload.asm:368");
            check_nr("NEXPR-RESET-04", f, 0x14, kReset14,
                     "DONTRESETNEXTREGS=0: NR 0x14 is reset to transparent index 0xE3",
                     "nexload.asm:369");
            check_nr("NEXPR-RESET-05", f, 0x16, kReset16,
                     "DONTRESETNEXTREGS=0: NR 0x16 Layer 2 X-scroll is reset to 0",
                     "nexload.asm:371");
            check_nr("NEXPR-RESET-06", f, 0x4B, kReset4B,
                     "DONTRESETNEXTREGS=0: NR 0x4B sprite transparency index is reset to 0xE3",
                     "nexload.asm:405");
            check_nr("NEXPR-RESET-07", f, 0x40, kReset40,
                     "DONTRESETNEXTREGS=0: the palette index ends at 0 (the :396 / :411 "
                     "`.pa` sweeps inside the gated block leave it there)",
                     "nexload.asm:396");

            // The :266-:274 prologue runs in this branch too — control
            // rows for the ALWAYS group below, so a future over-eager
            // gate cannot pass by breaking only one branch.
            check_nr("NEXPR-ALWAYS-05", f, 0x42, kAlways42,
                     "DONTRESETNEXTREGS=0: NR 0x42 ULANext format = 0x0F",
                     "nexload.asm:266");
            check_nr("NEXPR-ALWAYS-06", f, 0x43, kReset43,
                     "DONTRESETNEXTREGS=0: NR 0x43 is written by the prologue AND left at "
                     "$20 (sprite first palette) by the reset block's last palette sweep "
                     "(measured under NextZXOS: $20 at entry)",
                     "nexload.asm:267, :402");
            check_nr("NEXPR-ALWAYS-07", f, 0x15, kAlways15,
                     "DONTRESETNEXTREGS=0: NR 0x15 = SLU priority + sprites visible",
                     "nexload.asm:274");
            const uint8_t pal = f.ula_palette_18();   // last: mutates NR 0x43 / 0x40
            check("NEXPR-ALWAYS-08",
                  "DONTRESETNEXTREGS=0: ULA palette entry 0x18 = 0xE3",
                  pal == kAlwaysPal18,
                  fmt("nexload.asm:269-270: ULA pal[0x18] = 0x%02X, want 0x%02X",
                      pal, kAlwaysPal18));
        }
    }

    // ── preserve_regs = 1 → nexload.asm:324-408 is SKIPPED ───────────
    {
        PreserveFixture f(1, "keep");
        if (!f.ok) {
            fail_all({"NEXPR-KEEP-01", "NEXPR-KEEP-02", "NEXPR-KEEP-03", "NEXPR-KEEP-04",
                      "NEXPR-KEEP-05", "NEXPR-KEEP-06", "NEXPR-KEEP-07", "NEXPR-ALWAYS-01",
                      "NEXPR-ALWAYS-02", "NEXPR-ALWAYS-03", "NEXPR-ALWAYS-04"});
        } else {
            check_nr("NEXPR-KEEP-01", f, 0x07, kKeep07,
                     "DONTRESETNEXTREGS=1 on a <= V1.2 file: NR 0x07 is 14 MHz — the 28 MHz "
                     "write is INSIDE the gated block (:365, GH #166) but `Set14mhz` runs "
                     "first, unconditionally (measured under NextZXOS: $22 at entry)",
                     "nexload.asm:260, :365");
            check_nr("NEXPR-KEEP-02", f, 0x12, kSentinel12,
                     "DONTRESETNEXTREGS=1: NR 0x12 Layer 2 bank survives the load (GH #166)",
                     "nexload.asm:323");
            check_nr("NEXPR-KEEP-03", f, 0x13, kSentinel13,
                     "DONTRESETNEXTREGS=1: NR 0x13 Layer 2 shadow bank survives (GH #166)",
                     "nexload.asm:323");
            check_nr("NEXPR-KEEP-04", f, 0x14, kSentinel14,
                     "DONTRESETNEXTREGS=1: NR 0x14 transparency colour survives (GH #166)",
                     "nexload.asm:323");
            check_nr("NEXPR-KEEP-05", f, 0x16, kSentinel16,
                     "DONTRESETNEXTREGS=1: NR 0x16 Layer 2 X-scroll survives (GH #166)",
                     "nexload.asm:323");
            check_nr("NEXPR-KEEP-06", f, 0x4B, kSentinel4B,
                     "DONTRESETNEXTREGS=1: NR 0x4B sprite transparency survives (GH #166)",
                     "nexload.asm:323");
            check_nr("NEXPR-KEEP-07", f, 0x40, kKeep40,
                     "DONTRESETNEXTREGS=1: the palette index is 0x18+1 — the auto-increment "
                     "of the UNCONDITIONAL :270 NR 0x41 write, over the fixture's own 0x7E "
                     "index sentinel, with nothing past `.dontresetregs` resetting it",
                     "nexload.asm:422");

            // The gate must NOT swallow nexload's unconditional
            // :266-:274 prologue. These four fail if the whole init
            // block is gated — the naive reading of the fix.
            check_nr("NEXPR-ALWAYS-01", f, 0x42, kAlways42,
                     "DONTRESETNEXTREGS=1: NR 0x42 is STILL written — its oracle is above "
                     "the gate",
                     "nexload.asm:266");
            check_nr("NEXPR-ALWAYS-02", f, 0x43, kAlways43,
                     "DONTRESETNEXTREGS=1: NR 0x43 is STILL written — its oracle is above "
                     "the gate",
                     "nexload.asm:267");
            check_nr("NEXPR-ALWAYS-03", f, 0x15, kAlways15,
                     "DONTRESETNEXTREGS=1: NR 0x15 is STILL written — its oracle is above "
                     "the gate",
                     "nexload.asm:274");
            const uint8_t pal = f.ula_palette_18();   // last: mutates NR 0x43 / 0x40
            check("NEXPR-ALWAYS-04",
                  "DONTRESETNEXTREGS=1: ULA palette entry 0x18 is STILL set to 0xE3 — "
                  "its oracle is above the gate and appears nowhere else",
                  pal == kAlwaysPal18,
                  fmt("nexload.asm:269-270: ULA pal[0x18] = 0x%02X, want 0x%02X",
                      pal, kAlwaysPal18));
        }
    }

    // ── V1.3 + PRESERVENEXTREG=1: the one register the two loaders
    //    disagree about (nexload2.asm:777 vs nexload.asm:365) ─────────
    {
        PreserveFixture f(1, "keep_v13", "V1.3");
        if (!f.ok) {
            fail_all({"NEXPR-V13-01", "NEXPR-V13-02", "NEXPR-V13-03", "NEXPR-V13-04",
                      "NEXPR-V13-05", "NEXPR-V13-06", "NEXPR-V13-07"});
        } else {
            check_nr("NEXPR-V13-01", f, 0x07, kReset07,
                     "PRESERVENEXTREG=1 on a V1.3 file STILL gets 28 MHz — nexload2 sets "
                     "NR 0x07 before its early return, and only a V1.3-capable loader can "
                     "load the file (GH #166)",
                     "nexload2.asm:777");
            check_nr("NEXPR-V13-02", f, 0x14, kSentinel14,
                     "PRESERVENEXTREG=1 on a V1.3 file still preserves everything else — "
                     "only NR 0x07 is exempt, not the whole block",
                     "nexload2.asm:781-783");

            // GH #171 — the four prologue registers. nexload.asm's :266-:274
            // prologue does not exist in nexload2, so on the V1.3 path these
            // are behind the SAME `ret nz` as the rest and must survive.
            check_nr("NEXPR-V13-03", f, 0x42, kSentinel42,
                     "PRESERVENEXTREG=1 on a V1.3 file preserves NR 0x42 — nexload2's only "
                     "write is in nextRegResetData, BELOW its gate (GH #171)",
                     "nexload2.asm:907-908");
            check_nr("NEXPR-V13-04", f, 0x43, kSentinel43,
                     "PRESERVENEXTREG=1 on a V1.3 file preserves NR 0x43 — nexload2 only "
                     "settles it at the END of the palette resets, BELOW its gate (GH #171)",
                     "nexload2.asm:847");
            check_nr("NEXPR-V13-05", f, 0x15, kSentinel15,
                     "PRESERVENEXTREG=1 on a V1.3 file preserves NR 0x15 — nexload2's only "
                     "write is nextRegResetData's fourth byte from $12, BELOW its gate "
                     "(GH #171)",
                     "nexload2.asm:886-888");
            check_nr("NEXPR-V13-06", f, 0x40, kSentinel40,
                     "PRESERVENEXTREG=1 on a V1.3 file leaves the palette INDEX at the "
                     "fixture's 0x7E: with the :269-:270 pair gone from this path there is "
                     "no auto-increment to bump it, and nothing resets it (GH #171)",
                     "nexload2.asm:781-783");
            const uint8_t pal = f.ula_palette_18();   // last: mutates NR 0x43 / 0x40
            check("NEXPR-V13-07",
                  "PRESERVENEXTREG=1 on a V1.3 file leaves ULA palette entry 0x18 alone — "
                  "nexload2 writes 0xE3 there on NEITHER branch, and this branch returns "
                  "before any palette reset (GH #171)",
                  pal == kSentinelPal18,
                  fmt("nexload2.asm:781-783: ULA pal[0x18] = 0x%02X, want the untouched "
                      "0x%02X (0xE3 = nexload.asm's prologue leaked onto the V1.3 path)",
                      pal, kSentinelPal18));
        }
    }

    // ── V1.3 + PRESERVENEXTREG=0: the same four registers ARE written,
    //    from nexload2's own reset data — so the V1.3 gate above must be
    //    a preserve gate, not a blanket "never on V1.3" (GH #171).
    //
    //    NR 0x43 IS probed here as of GH #173. It could not be before: the
    //    tilemap-palette seed (nex_loader.cpp, nexload2.asm:830-836) runs
    //    after the gate and used to leave the register at the $30 it
    //    borrowed, whereas the oracle settles it at 0. With that fixed,
    //    NEXPR-V13R-04 pins the oracle's value.
    {
        PreserveFixture f(0, "reset_v13", "V1.3");
        if (!f.ok) {
            fail_all({"NEXPR-V13R-01", "NEXPR-V13R-02", "NEXPR-V13R-03",
                      "NEXPR-V13R-04"});
        } else {
            check_nr("NEXPR-V13R-01", f, 0x42, kAlways42,
                     "PRESERVENEXTREG=0 on a V1.3 file DOES set NR 0x42 = 0x0F — nexload2's "
                     "nextRegResetData runs when the flag is clear (GH #171)",
                     "nexload2.asm:907-908");
            check_nr("NEXPR-V13R-02", f, 0x15, kAlways15,
                     "PRESERVENEXTREG=0 on a V1.3 file DOES set NR 0x15 = SLU + sprites "
                     "visible — nexload2's nextRegResetData runs when the flag is clear "
                     "(GH #171)",
                     "nexload2.asm:886-888");
            // GH #173. The seed at nexload2.asm:830-836 points NR 0x43 at the
            // tilemap palette ($30) to repaint it, but that is a WORKING
            // value: setupBeforeBlockLoading goes on to repaint the Layer 2
            // and Sprite palettes and closes at :843-:847 with
            //
            //   .resetSequentialPalLoop:
            //           nextreg PALETTE_VALUE_NR41,a
            //           inc     a
            //           jr      nz,.resetSequentialPalLoop
            //           nextreg PALETTE_CONTROL_NR43,a
            //
            // whose loop exits with A wrapped to 0 — so the register settles
            // at 0, and nextRegResetData (:907-908, `$42, 2` then `$0F, 0`)
            // says the same. This fixture declares no screen, so no palette
            // block follows to re-point it; NEXV13-PAL-06 covers the file
            // that does carry one, where the end state IS $30.
            check_nr("NEXPR-V13R-04", f, 0x43, kV13Reset43,
                     "PRESERVENEXTREG=0 on a V1.3 file settles NR 0x43 at 0 — the tilemap "
                     "palette seed borrows $30 and must hand it back (GH #173)",
                     "nexload2.asm:847");
            // The pal[0x18] pair is the ONE write that is loader-gated with no
            // flag term, so this branch needs its own row: nexload2's reset
            // path repaints all 256 ULA entries with ulaClassicPalette, whose
            // entry 8 is $00 — it never writes 0xE3 there — so apply() must
            // leave the entry alone here too, not just on the preserve branch.
            const uint8_t pal = f.ula_palette_18();   // last: mutates NR 0x43 / 0x40
            check("NEXPR-V13R-03",
                  "PRESERVENEXTREG=0 on a V1.3 file ALSO leaves ULA palette entry 0x18 "
                  "alone — nexload2's own palette reset writes ulaClassicPalette[8] = "
                  "$00 there, never nexload.asm's 0xE3 (GH #171)",
                  pal == kSentinelPal18,
                  fmt("nexload2.asm:832-836 (data :930-933): ULA pal[0x18] = 0x%02X, want "
                      "the untouched 0x%02X (0xE3 = nexload.asm's prologue leaked onto the "
                      "V1.3 reset path)",
                      pal, kSentinelPal18));
        }
    }
}

// ── NEXNR — read-modify-write NextREGs and nexload2's tilemap reset ────
//
// Peripherals 2 and 3 (NR 0x06 / 0x08) are read-modify-write in both loaders,
// with different masks, so the value found before the load decides what is
// left; each row seeds it (standing in for what NextZXOS had) and runs the
// real load() + apply() without a reset, as PreserveFixture does. Oracle:
// the loader source, and the probe NEX under NextZXOS for the measured
// results each row names.
struct SeededNrFixture {
    Emulator emu;
    bool ok = false;

    SeededNrFixture(const char* version, uint8_t preserve, uint8_t nr06, uint8_t nr08,
                    const char* tag) {
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        emu.init(cfg);
        NextReg& nr = emu.nextreg();
        nr.write(0x06, nr06);
        nr.write(0x08, nr08);
        nr.write(0x6E, 0x2D);   // not the reset $2C/$0C, not 0
        nr.write(0x6F, 0x2B);
        const std::string path = fixture_path((std::string("nr_") + tag).c_str());
        if (!write_preserve_nex(path, preserve, version)) return;
        NexLoader loader;
        if (loader.load(path)) ok = loader.apply(emu);
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
    uint8_t nr(uint8_t reg) { return emu.nextreg().read(reg); }
    // NR 0x08 read-back with bit 6 masked: that bit reads the COMMITTED
    // contention gate (zxnext.vhd:5906), which the write only reaches at the
    // next CPU bus-idle cycle (:5800-5823) — and nothing runs here.
    uint8_t nr08() { return static_cast<uint8_t>(nr(0x08) & ~0x40); }
};

void test_loader_nextregs() {
    // Seeds: NR 0x06 = $F3 (bits 7,6,5,4,1,0), NR 0x08 = $30 (bits 5,4) and
    // NR 0x08 = $00 (neither) — every bit either loader keeps or forces is
    // seeded both ways across the rows.
    {
        SeededNrFixture f("V1.2", 0, 0xF3, 0x30, "v12_a");
        check("NEXNR-01",
              "<= V1.2: NR 0x08 = (found & $10) | $CE — bit 4 (internal speaker) kept, "
              "bit 5 cleared, 7/6/3/2/1 set, 0 cleared (nexload.asm:351-361; measured "
              "$DE from NextZXOS's $FE); read with bit 6 masked",
              f.ok && f.nr08() == 0x9E, fmt("ok=%d NR08&BF=%02X want 9E", f.ok ? 1 : 0, f.nr08()));
        check("NEXNR-02",
              "<= V1.2: NR 0x06 = (found & ~$10) | $08 — bit 4 cleared, bit 3 set, the "
              "rest kept (nexload.asm:333-347)",
              f.ok && f.nr(0x06) == 0xEB, fmt("ok=%d NR06=%02X want EB", f.ok ? 1 : 0, f.nr(0x06)));
    }
    {
        SeededNrFixture f("V1.2", 0, 0xA0, 0x00, "v12_b");
        check("NEXNR-03",
              "<= V1.2: a clear speaker bit stays clear — NR 0x08 = $CE from $00 "
              "(nexload.asm:351-361); read with bit 6 masked",
              f.ok && f.nr08() == 0x8E, fmt("ok=%d NR08&BF=%02X want 8E", f.ok ? 1 : 0, f.nr08()));
    }
    {
        SeededNrFixture f("V1.3", 0, 0xF3, 0x30, "v13_a");
        check("NEXNR-04",
              "V1.3: NR 0x08 = (found | $DE) & $FE — bit 5 (stereo) kept, the speaker "
              "forced on (nexload2.asm:798-799; measured $FE from NextZXOS's $FE); read "
              "with bit 6 masked",
              f.ok && f.nr08() == 0xBE, fmt("ok=%d NR08&BF=%02X want BE", f.ok ? 1 : 0, f.nr08()));
        check("NEXNR-05",
              "V1.3: NR 0x06 = (found | $09) & $AD (nexload2.asm:793-794; measured $A9 "
              "from NextZXOS's $A8)",
              f.ok && f.nr(0x06) == 0xA9, fmt("ok=%d NR06=%02X want A9", f.ok ? 1 : 0, f.nr(0x06)));
        check("NEXNR-06",
              "V1.3: nextRegResetData zeroes NR 0x6E / 0x6F, the tilemap base and pattern "
              "addresses (nexload2.asm:924-925; measured 0/0 at entry)",
              f.ok && f.nr(0x6E) == 0x00 && f.nr(0x6F) == 0x00,
              fmt("ok=%d NR6E=%02X NR6F=%02X want 00 00", f.ok ? 1 : 0, f.nr(0x6E), f.nr(0x6F)));
    }
    {
        SeededNrFixture f("V1.3", 0, 0xA0, 0x00, "v13_b");
        check("NEXNR-07",
              "V1.3: a clear speaker bit is forced on — NR 0x08 = $DE from $00 "
              "(nexload2.asm:798-799); read with bit 6 masked",
              f.ok && f.nr08() == 0x9E, fmt("ok=%d NR08&BF=%02X want 9E", f.ok ? 1 : 0, f.nr08()));
    }
    {
        SeededNrFixture f("V1.3", 1, 0xF3, 0x30, "v13_keep");
        check("NEXNR-08",
              "V1.3 with PRESERVENEXTREG set: NR 0x06 / 0x08 / 0x6E / 0x6F all keep what "
              "was found (nexload2.asm:781-783 returns before them)",
              f.ok && f.nr(0x06) == 0xF3 && (f.nr(0x08) & 0x3F) == 0x30 &&
              f.nr(0x6E) == 0x2D && f.nr(0x6F) == 0x2B,
              fmt("ok=%d NR06=%02X NR08=%02X NR6E=%02X NR6F=%02X", f.ok ? 1 : 0,
                  f.nr(0x06), f.nr(0x08), f.nr(0x6E), f.nr(0x6F)));
    }
    // NEXNR-10/11 — the Layer 2 and sprite clip windows. Both loaders leave
    // them at 0,255,0,191 (nexload.asm:372-390; nexload2.asm nextRegResetData,
    // Y2 row 191,191,191,255); measured under NextZXOS: Y2 = 191 for both at
    // entry. Seeded with Y2 = $55 first, so a loader that wrote nothing fails.
    for (const char* version : {"V1.2", "V1.3"}) {
        const bool v13 = std::strcmp(version, "V1.3") == 0;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        auto emu = std::make_unique<Emulator>();
        emu->init(cfg);
        emu->layer2().set_clip_y2(0x55);
        emu->sprites().set_clip_y2(0x55);
        const std::string path = fixture_path(v13 ? "clip_v13" : "clip_v12");
        NexLoader loader;
        const bool ok = write_preserve_nex(path, 0, version) && loader.load(path) &&
                        loader.apply(*emu);
        std::error_code ec;
        std::filesystem::remove(path, ec);
        const Layer2& l2 = emu->layer2();
        const SpriteEngine& sp = emu->sprites();
        check(v13 ? "NEXNR-11" : "NEXNR-10",
              v13 ? "V1.3: Layer 2 and sprite clip windows are 0,255,0,191 at entry "
                    "(nexload2.asm nextRegResetData)"
                  : "<= V1.2: Layer 2 and sprite clip windows are 0,255,0,191 at entry "
                    "(nexload.asm:372-390)",
              ok && l2.clip_x1() == 0 && l2.clip_x2() == 255 && l2.clip_y1() == 0 &&
              l2.clip_y2() == 191 && sp.clip_x1() == 0 && sp.clip_x2() == 255 &&
              sp.clip_y1() == 0 && sp.clip_y2() == 191,
              fmt("ok=%d L2=%u,%u,%u,%u SPR=%u,%u,%u,%u", ok ? 1 : 0, l2.clip_x1(),
                  l2.clip_x2(), l2.clip_y1(), l2.clip_y2(), sp.clip_x1(), sp.clip_x2(),
                  sp.clip_y1(), sp.clip_y2()));
    }
    {
        SeededNrFixture f("V1.2", 0, 0xF3, 0x30, "v12_tm");
        check("NEXNR-09",
              "<= V1.2: NR 0x6E / 0x6F are nexload2's to reset, not nexload.asm's — they "
              "keep what was found",
              f.ok && f.nr(0x6E) == 0x2D && f.nr(0x6F) == 0x2B,
              fmt("ok=%d NR6E=%02X NR6F=%02X want 2D 2B", f.ok ? 1 : 0, f.nr(0x6E), f.nr(0x6F)));
    }
}

// ── NEXENT — the register state a directly loaded NEX enters with ─────
//
// Oracle: both loaders' own last instructions (nexload.asm for V1.0-V1.2,
// nexload2.asm for V1.3; jnext follows the one that really runs each version,
// as for NR 0x07 and BC), the NextZXOS DivMMC ROM's RST $20 that both jump
// through (enNxtmmc.rom $0020-$0025, $0071-$0076, $1FF9), and — for what
// neither sets — the environment, MEASURED: the distro SD image's NextZXOS
// booted in jnext, a probe NEX started with `.nexload` / `.nexload2` whose
// first instruction saves every register. Each row names the probe variant
// it reproduces; "source" rows follow the loader source where no probe could
// run (see the comment in NexLoader::apply(), step 4). Everything goes
// through Emulator::load_nex(), the --load / menu path, so BC (placed there)
// is the full path's value.
struct EntryOpts {
    const char* version = "V1.2";
    uint16_t pc = 0x8000;
    uint16_t sp = 0xBFF0;
    uint16_t file_handle = 0;
    uint8_t  preserve = 0;
    uint8_t  start_delay = 0;
    uint8_t  loading_bar = 0;
    uint8_t  bar_colour = 0x2A;
    uint8_t  screen_flags = 0;          // 0, 0x02 (ULA) or 0x10 (HiColour)
    std::vector<int> banks = {2};
    uint16_t cli_addr = 0;
    uint16_t cli_size = 0;
};

struct EntryResult {
    bool ok = false;
    Z80Registers r{};
    uint8_t nr_c0 = 0;
    uint8_t below_sp[3] = {0, 0, 0};   // bytes at SP-3, SP-2, SP-1
};

EntryResult load_entry(const EntryOpts& o, const char* tag) {
    EntryResult res;
    const std::string path = fixture_path(tag);
    std::vector<uint8_t> file(512, 0x00);
    std::memcpy(file.data(), "Next", 4);
    std::memcpy(file.data() + 4, o.version, 4);
    file[9]  = static_cast<uint8_t>(o.banks.size());
    file[10] = o.screen_flags;
    file[12] = static_cast<uint8_t>(o.sp); file[13] = static_cast<uint8_t>(o.sp >> 8);
    file[14] = static_cast<uint8_t>(o.pc); file[15] = static_cast<uint8_t>(o.pc >> 8);
    for (int b : o.banks) file[18 + b] = 1;
    file[130] = o.loading_bar;
    file[131] = o.bar_colour;
    file[133] = o.start_delay;
    file[134] = o.preserve;
    file[140] = static_cast<uint8_t>(o.file_handle);
    file[141] = static_cast<uint8_t>(o.file_handle >> 8);
    size_t screen = 0;
    if (o.screen_flags == 0x02) screen = 6912;
    if (o.screen_flags == 0x10) screen = 12288;
    if (std::strcmp(o.version, "V1.3") == 0) {
        const uint32_t banks_offset = static_cast<uint32_t>(512 + screen);
        for (int i = 0; i < 4; ++i) file[144 + i] = static_cast<uint8_t>(banks_offset >> (8 * i));
        file[148] = static_cast<uint8_t>(o.cli_addr); file[149] = static_cast<uint8_t>(o.cli_addr >> 8);
        file[150] = static_cast<uint8_t>(o.cli_size); file[151] = static_cast<uint8_t>(o.cli_size >> 8);
    }
    file.resize(file.size() + screen, 0x11);
    static const int order[] = {5, 2, 0, 1, 3, 4, 6, 7};
    for (int b : order)
        for (int want : o.banks)
            if (want == b) file.resize(file.size() + 16384, static_cast<uint8_t>(0x40 + b));
    if (o.file_handle != 0) for (int i = 0; i < 64; ++i) file.push_back(static_cast<uint8_t>(i));
    {
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
        if (!f) return res;
    }
    auto emu = std::make_unique<Emulator>();
    EmulatorConfig cfg;
    cfg.type = MachineType::ZXN_ISSUE2;
    cfg.rewind_buffer_frames = 0;
    cfg.allow_experimental_nex_v13 = true;   // V1.3 is opt-in (GH #228)
    res.ok = emu->init(cfg) && emu->load_nex(path);
    res.r = emu->cpu().get_registers();
    res.nr_c0 = emu->nextreg().read(0xC0);
    for (int i = 0; i < 3; ++i)
        res.below_sp[i] = emu->mmu().read(static_cast<uint16_t>(o.sp - 3 + i));
    std::error_code ec;
    std::filesystem::remove(path, ec);
    return res;
}

std::string entry_detail(const EntryResult& e) {
    const Z80Registers& r = e.r;
    return fmt("ok=%d AF=%04X BC=%04X DE=%04X HL=%04X IX=%04X IY=%04X SP=%04X PC=%04X "
               "AF'=%04X BC'=%04X DE'=%04X HL'=%04X I=%02X IM=%u IFF=%u/%u MEMPTR=%04X NRC0=%02X",
               e.ok ? 1 : 0, r.AF, r.BC, r.DE, r.HL, r.IX, r.IY, r.SP, r.PC,
               r.AF2, r.BC2, r.DE2, r.HL2, r.I, r.IM, r.IFF1, r.IFF2, r.MEMPTR, e.nr_c0);
}

// The environment NextZXOS leaves in the registers neither loader touches
// (measured, every probe variant).
bool nextzxos_environment(const Z80Registers& r) {
    return r.IY == 0x5C3A && r.I == 0x09 && r.IM == 1 &&
           r.AF2 == 0x0149 && r.BC2 == 0x0B00 && r.DE2 == 0x369B && r.HL2 == 0x339B;
}

void test_entry_state() {
    // Probe r12a: V1.2, file_handle 0, bank 2, no screen.
    const EntryResult a = load_entry(EntryOpts{}, "ent_r12a");
    check("NEXENT-01",
          "V1.2 enters with AF=$0044 (the RST $20 handler's `xor a`, enNxtmmc.rom $0072), "
          "HL = PC and MEMPTR = PC (`ld hl,(PCReg)` then the handler's `ret`, "
          "nexload.asm:589-590), SP = header SP (probe r12a)",
          a.ok && a.r.AF == 0x0044 && a.r.PC == 0x8000 && a.r.HL == 0x8000 &&
          a.r.MEMPTR == 0x8000 && a.r.SP == 0xBFF0, entry_detail(a));
    check("NEXENT-02",
          "V1.2 enters with interrupts disabled (nexload.asm:250 `di`; nothing on the way "
          "to the program re-enables them) (probe r12a)",
          a.ok && a.r.IFF1 == 0 && a.r.IFF2 == 0, entry_detail(a));
    check("NEXENT-03",
          "V1.2: IY, I, IM and the alternate set are NextZXOS's, which neither loader "
          "touches: IY=$5C3A I=$09 IM 1 AF'=$0149 BC'=$0B00 DE'=$369B HL'=$339B (probe r12a)",
          a.ok && nextzxos_environment(a.r), entry_detail(a));
    check("NEXENT-04",
          "NR 0xC0 bits 2:1 read IM 1 at entry, as the CPU is in it (probe r12a: NR 0xC0 "
          "IM field = 1)",
          a.ok && ((a.nr_c0 >> 1) & 0x03) == 1, entry_detail(a));
    check("NEXENT-05",
          "V1.2 DE=$6FA3: the bank loop's last `pop de` (D = slot 111, E = flags of "
          "`cp 112`), nexload.asm:537-545 (probe r12a)",
          a.ok && a.r.DE == 0x6FA3, entry_detail(a));
    check("NEXENT-06",
          "V1.2 IX=$8000: the last fread was bank 2's, `ld ix,$8000` (nexload.asm:529) "
          "(probe r12a)",
          a.ok && a.r.IX == 0x8000, entry_detail(a));

    check("NEXENT-19",
          "V1.2: the word below the entry SP holds PC — the RST $20 handler's "
          "`push hl` then `ret` (enNxtmmc.rom $0071, $1FF9) — and the byte below it "
          "keeps the bank's data (measured: SP-2..SP-1 = PC, SP-8..SP-3 untouched)",
          a.ok && a.below_sp[1] == 0x00 && a.below_sp[2] == 0x80 && a.below_sp[0] == 0x42,
          fmt("ok=%d [SP-3..SP-1]=%02X %02X %02X want 42 00 80", a.ok ? 1 : 0,
              a.below_sp[0], a.below_sp[1], a.below_sp[2]));

    {   // Probe r12i: loading bar on, colour $2A, no start delay.
        EntryOpts o; o.loading_bar = 1;
        const EntryResult e = load_entry(o, "ent_r12i");
        check("NEXENT-07",
              "V1.2 with the loading bar on: DE=$6F2A, E = the bar colour progress loads "
              "(nexload.asm:619) (probe r12i)",
              e.ok && e.r.DE == 0x6F2A, entry_detail(e));
    }
    {   // Probe r12e: start delay 2, loading bar on.
        EntryOpts o; o.start_delay = 2; o.loading_bar = 1;
        const EntryResult e = load_entry(o, "ent_r12e");
        check("NEXENT-08",
              "V1.2 with a start delay: DE=$6F00, the delay's rasterWait counts E to 0 "
              "(nexload.asm:575-577, :630) (probe r12e)",
              e.ok && e.r.DE == 0x6F00, entry_detail(e));
    }
    {   // Probe r12f: ULA screen, banks 2 and 3.
        EntryOpts o; o.screen_flags = 0x02; o.banks = {2, 3};
        const EntryResult e = load_entry(o, "ent_r12f");
        check("NEXENT-09",
              "V1.2 IX=$C000 when the last bank read is not 5 or 2 (bank 3, "
              "nexload.asm:539) (probe r12f)",
              e.ok && e.r.IX == 0xC000, entry_detail(e));
    }
    {   // Probe r12j: ULA screen only, code in it.
        EntryOpts o; o.screen_flags = 0x02; o.banks = {}; o.pc = 0x4000; o.sp = 0x7FF0;
        const EntryResult e = load_entry(o, "ent_r12j");
        check("NEXENT-10",
              "V1.2 with no bank: IX=$4000, the ULA screen's fread (nexload.asm:457), and "
              "DE=$6FA3 still (the bank loop runs anyway) (probe r12j)",
              e.ok && e.r.IX == 0x4000 && e.r.DE == 0x6FA3, entry_detail(e));
    }
    {   // Probe r12k: HiColour screen only.
        EntryOpts o; o.screen_flags = 0x10; o.banks = {}; o.pc = 0x4000; o.sp = 0x7FF0;
        const EntryResult e = load_entry(o, "ent_r12k");
        check("NEXENT-11",
              "V1.2 with a HiColour screen and no bank: IX=$6000, its second fread "
              "(nexload.asm:507) (probe r12k)",
              e.ok && e.r.IX == 0x6000, entry_detail(e));
    }
    {   // Probe r12d: DONTRESETNEXTREGS set.
        EntryOpts o; o.preserve = 1;
        const EntryResult e = load_entry(o, "ent_r12d");
        check("NEXENT-12",
              "V1.2 with DONTRESETNEXTREGS set enters with the same registers: the flag "
              "gates NextREG writes only (probe r12d)",
              e.ok && e.r.AF == 0x0044 && e.r.HL == 0x8000 && e.r.DE == 0x6FA3 &&
              e.r.IX == 0x8000 && e.r.IM == 1 && nextzxos_environment(e.r),
              entry_detail(e));
    }

    // V1.3 — nexload2.asm.
    {   // Probe r13a: file_handle 0, no CLI buffer.
        EntryOpts o; o.version = "V1.3";
        const EntryResult e = load_entry(o, "ent_r13a");
        check("NEXENT-13",
              "V1.3 enters like V1.2 through RST $20 (AF=$0044, HL = PC, IFF 0, the "
              "NextZXOS environment), BC=$00FF (probe r13a)",
              e.ok && e.r.AF == 0x0044 && e.r.HL == 0x8000 && e.r.SP == 0xBFF0 &&
              e.r.BC == 0x00FF && e.r.IFF1 == 0 && e.r.IFF2 == 0 &&
              nextzxos_environment(e.r) && ((e.nr_c0 >> 1) & 0x03) == 1,
              entry_detail(e));
        check("NEXENT-14",
              "V1.3 with no CLI buffer and file_handle 0: DE=0 (`ld de,(CLIBUFFER)`, "
              "nexload2.asm:379) and IX=0 (the F_CLOSE's `push hl : pop ix` with "
              "HL = FILEHANDLERET = 0, :391-395, :227) (probe r13a)",
              e.ok && e.r.DE == 0x0000 && e.r.IX == 0x0000, entry_detail(e));
    }
    {   // Probe r13e's layout: PC $4000, SP $7FF0, V1.3.
        EntryOpts o; o.version = "V1.3"; o.pc = 0x4000; o.sp = 0x7FF0; o.banks = {5};
        const EntryResult e = load_entry(o, "ent_sp13");
        check("NEXENT-20",
              "V1.3 through the same RST $20: PC $4000 is left at SP-2..SP-1 (probe r13e: "
              "00 40 below SP $7FF0), SP-3 keeps bank 5's data",
              e.ok && e.below_sp[1] == 0x00 && e.below_sp[2] == 0x40 && e.below_sp[0] == 0x45,
              fmt("ok=%d [SP-3..SP-1]=%02X %02X %02X want 45 00 40", e.ok ? 1 : 0,
                  e.below_sp[0], e.below_sp[1], e.below_sp[2]));
    }
    {   // Probe r13b: CLI buffer $A000, 16 bytes.
        EntryOpts o; o.version = "V1.3"; o.cli_addr = 0xA000; o.cli_size = 16;
        const EntryResult e = load_entry(o, "ent_r13b");
        check("NEXENT-15",
              "V1.3 with a CLI buffer: DE = address + size, where the copy's `ldir` "
              "leaves it (nexload2.asm:379-388), not the address its header comment "
              "promises (probe r13b: $A000/16 -> $A010)",
              e.ok && e.r.DE == 0xA010, entry_detail(e));
    }
    {   // Source: address set, size 0 — the ldir is skipped.
        EntryOpts o; o.version = "V1.3"; o.cli_addr = 0xA000; o.cli_size = 0;
        const EntryResult e = load_entry(o, "ent_cli0");
        check("NEXENT-16",
              "V1.3 with a CLI address but size 0: DE = the address, the size test "
              "skips the ldir (nexload2.asm:379-386; source, not probed)",
              e.ok && e.r.DE == 0xA000, entry_detail(e));
    }
    {   // Probe r13c: handle kept in BC, banks 2 and 3.
        EntryOpts o; o.version = "V1.3"; o.file_handle = 1; o.banks = {2, 3};
        const EntryResult e = load_entry(o, "ent_r13c");
        check("NEXENT-17",
              "V1.3 keeping the file open: IX=$C000, the last bank's F_READ (every bank "
              "is read at $C000, nexload2.asm:1002-1004) (probe r13c)",
              e.ok && e.r.IX == 0xC000, entry_detail(e));
    }
    {   // Probe r13e: handle kept, ULA screen only.
        EntryOpts o; o.version = "V1.3"; o.file_handle = 1; o.screen_flags = 0x02;
        o.banks = {}; o.pc = 0x4000; o.sp = 0x7FF0;
        const EntryResult e = load_entry(o, "ent_r13e");
        check("NEXENT-18",
              "V1.3 keeping the file open with no bank: IX=1, the position check's "
              "F_SEEK (nexload2.asm:337-341) (probe r13e)",
              e.ok && e.r.IX == 0x0001, entry_detail(e));
    }
}

} // namespace

// ── GH #228 — the experimental-V1.3 entry-point gate ─────────────────
//
// Oracle: the GH #228 policy decision itself — NEX V1.3 is an experimental
// format jnext does not officially support, so the user-facing entry points
// enforce V1.2 conformance and V1.3 loads only behind an explicit opt-in
// (--experimental-nex-v1.3 / the GUI warning's Proceed). This is a jnext
// policy, not a file-format or hardware behaviour, so there is no VHDL or
// reference-loader citation: the rows pin the policy's pure predicate, the
// pre-load probe, and the enforcement seam (Emulator::load_nex), including
// the contract that NexLoader itself stays fully V1.3-capable — the gate
// governs entry points, not the loader.
// ── GH #234 — the MMU map both loaders hand the entry code ────────────
//
// NexLoader::apply() did not model MMU0-5 at all: it relied on
// Emulator::init()'s reset defaults happening to hold bank 5 at $4000 and
// bank 2 at $8000. Both reference loaders set them EXPLICITLY, and the
// assumption stops holding the moment the machine the NEX lands on was not
// assembled by init() — a warm-started load (GH #234) measured MMU3 = 17
// (Layer 2's bank 8, left there by NextZXOS), and tilemap-demo, stencil-demo
// and odemo rendered a black frame while lores-demo lost the half of its
// picture that lives in bank 5's second 8 KB.
//
// ORACLES, and they gate DIFFERENTLY — the same per-loader split GH #166 and
// GH #171 found for NR 0x07/0x15/0x42/0x43:
//
//   nexload.asm:280-284   UNCONDITIONAL prologue, ABOVE the
//                         DONTRESETNEXTREGS gate at :323
//                           ld a,5*2 : NEXTREG_A MMU_REGISTER_2
//                           inc a    : NEXTREG_A MMU_REGISTER_3
//                           ld a,2*2 : NEXTREG_A MMU_REGISTER_4
//                           inc a    : NEXTREG_A MMU_REGISTER_5
//   nexload.asm:406-407   MMU0/1 := 255 (ROM), INSIDE the gated block
//   nexload2.asm:913-918  `nextRegResetData`, inside its own PRESERVENEXTREG
//                         gate: `db MMU0_NR50, 8` / `db $FF,$FF,10,11,4,5,0,1`
//
// Each row DISTURBS the map first — through the NextREG path, as a guest
// would — so it discriminates "apply() establishes this" from "the reset
// default happened to be right", which is the whole failure this closes.
void test_loader_mmu() {
    set_group("NEXMMU");

    struct MmuFixture {
        Emulator emu;
        bool     ok = false;
        // `disturb` is applied AFTER init() and BEFORE apply(), so what the
        // rows read back can only have come from apply() itself.
        MmuFixture(const char* tag, uint8_t preserve_regs, const char* version) {
            EmulatorConfig cfg;
            cfg.type = MachineType::ZXN_ISSUE2;
            cfg.rewind_buffer_frames = 0;
            emu.init(cfg);
            // Nothing the reset default holds: pages 20..25 are RAM banks
            // 10-12, which no part of a NEX load maps.
            for (uint8_t i = 0; i < 6; ++i)
                emu.nextreg().write(static_cast<uint8_t>(0x50 + i),
                                    static_cast<uint8_t>(20 + i));
            const std::string path = fixture_path(tag);
            if (write_nex_bank_fixture(path, 0x8000, 0xFF00, preserve_regs,
                                       /*entry_bank=*/3, /*bank_no=*/3, {}, 0, version)) {
                NexLoader loader;
                if (loader.load(path)) ok = loader.apply(emu);
            }
            std::error_code ec;
            std::filesystem::remove(path, ec);
        }
        uint8_t page(int slot) { return emu.mmu().get_page(slot); }
    };

    {
        MmuFixture f("mmu_v12_reset", 0, "V1.2");
        check("NEXMMU-01",
              "V1.2, DONTRESETNEXTREGS clear: MMU2-5 = bank 5, bank 2 "
              "(nexload.asm:280-283)",
              f.ok && f.page(2) == 10 && f.page(3) == 11 &&
                      f.page(4) == 4 && f.page(5) == 5,
              fmt("got %u %u %u %u", f.page(2), f.page(3), f.page(4), f.page(5)));
        check("NEXMMU-03",
              "V1.2, DONTRESETNEXTREGS clear: MMU0/1 = ROM "
              "(nexload.asm:406-407)",
              f.ok && f.page(0) == 0xFF && f.page(1) == 0xFF,
              fmt("got %u %u", f.page(0), f.page(1)));
        check("NEXMMU-07",
              "MMU6/7 are the header entry bank, not the loaders' scratch 0,1 "
              "(nexload.asm:557-558)",
              f.ok && f.page(6) == 3 * 2 && f.page(7) == 3 * 2 + 1,
              fmt("got %u %u", f.page(6), f.page(7)));
    }
    {
        MmuFixture f("mmu_v12_preserve", 1, "V1.2");
        check("NEXMMU-02",
              "V1.2, DONTRESETNEXTREGS SET: MMU2-5 still forced — the prologue "
              "is above the gate (nexload.asm:280-283 vs :323)",
              f.ok && f.page(2) == 10 && f.page(3) == 11 &&
                      f.page(4) == 4 && f.page(5) == 5,
              fmt("got %u %u %u %u", f.page(2), f.page(3), f.page(4), f.page(5)));
        check("NEXMMU-04",
              "V1.2, DONTRESETNEXTREGS SET: MMU0/1 NOT forced — :406-407 is "
              "inside the gated block, so the guest's mapping survives",
              f.ok && f.page(0) == 20 && f.page(1) == 21,
              fmt("got %u %u", f.page(0), f.page(1)));
    }
    {
        MmuFixture f("mmu_v13_reset", 0, "V1.3");
        check("NEXMMU-05",
              "V1.3, PRESERVENEXTREG clear: MMU0-5 = FF,FF,10,11,4,5 "
              "(nexload2.asm:913-918 nextRegResetData)",
              f.ok && f.page(0) == 0xFF && f.page(1) == 0xFF &&
                      f.page(2) == 10 && f.page(3) == 11 &&
                      f.page(4) == 4 && f.page(5) == 5,
              fmt("got %u %u %u %u %u %u", f.page(0), f.page(1), f.page(2),
                  f.page(3), f.page(4), f.page(5)));
    }
    {
        MmuFixture f("mmu_v13_preserve", 1, "V1.3");
        check("NEXMMU-06",
              "V1.3, PRESERVENEXTREG SET: MMU0-5 NOT forced — nexload2 has no "
              "prologue, its whole table sits inside the gate (:781-783)",
              f.ok && f.page(0) == 20 && f.page(1) == 21 && f.page(2) == 22 &&
                      f.page(3) == 23 && f.page(4) == 24 && f.page(5) == 25,
              fmt("got %u %u %u %u %u %u", f.page(0), f.page(1), f.page(2),
                  f.page(3), f.page(4), f.page(5)));
    }
}

void test_v13_gate() {
    set_group("NEXGATE");

    // Pure predicate, conforming side: everything up to and including V1.2
    // passes with no opt-in. 0x12 is the exact boundary.
    check("NEXGATE-01",
          "nex_version_needs_v13_optin: V1.0/V1.1/V1.2 (bcd 0x10/0x11/0x12) need no "
          "opt-in — V1.2 conformance is the supported envelope (GH #228)",
          !nex_version_needs_v13_optin(0x10) &&
          !nex_version_needs_v13_optin(0x11) &&
          !nex_version_needs_v13_optin(0x12),
          fmt("0x10=%d 0x11=%d 0x12=%d want 0/0/0",
              nex_version_needs_v13_optin(0x10) ? 1 : 0,
              nex_version_needs_v13_optin(0x11) ? 1 : 0,
              nex_version_needs_v13_optin(0x12) ? 1 : 0));

    // Pure predicate, gated side: 0x13 is the exact boundary, and anything
    // above is gated too (load() separately refuses > 0x13, so the opt-in
    // only ever admits exactly V1.3 among loadable files).
    check("NEXGATE-02",
          "nex_version_needs_v13_optin: V1.3 (bcd 0x13) and above (0x20, 0x99) need "
          "the opt-in (GH #228)",
          nex_version_needs_v13_optin(0x13) &&
          nex_version_needs_v13_optin(0x20) &&
          nex_version_needs_v13_optin(0x99),
          fmt("0x13=%d 0x20=%d 0x99=%d want 1/1/1",
              nex_version_needs_v13_optin(0x13) ? 1 : 0,
              nex_version_needs_v13_optin(0x20) ? 1 : 0,
              nex_version_needs_v13_optin(0x99) ? 1 : 0));

    // Malformed / unknown version strings pack (via nex_version_bcd) above
    // 0x12 and are therefore gated — refuse-by-default is the documented
    // posture for anything that does not verifiably conform to V1.2.
    {
        const uint8_t garbage = nex_version_bcd("Vx.y");
        const uint8_t query   = nex_version_bcd("V?.?");
        const uint8_t future  = nex_version_bcd("V2.0");
        check("NEXGATE-03",
              "malformed or unknown version strings ('Vx.y', 'V?.?', 'V2.0') pack above "
              "0x12 and are gated — refuse-by-default (GH #228)",
              nex_version_needs_v13_optin(garbage) &&
              nex_version_needs_v13_optin(query) &&
              nex_version_needs_v13_optin(future),
              fmt("bcd Vx.y=0x%02X V?.?=0x%02X V2.0=0x%02X — all must be > 0x12",
                  garbage, query, future));
    }

    // Pre-load probe on a real V1.2 file: version reported exactly.
    {
        const std::string path = fixture_path("gate_probe12");
        const bool built = write_nex_bank_fixture(path, kHdrPC, kHdrSP, 0, 0, 2, {});
        uint8_t bcd = 0xFF;
        char ver[5] = {0};
        const bool probed = built && NexLoader::probe_version(path, bcd, ver);
        check("NEXGATE-04",
              "probe_version on a V1.2 file: true, bcd 0x12, string \"V1.2\" (GH #228)",
              probed && bcd == 0x12 && std::strcmp(ver, "V1.2") == 0,
              fmt("built=%d probed=%d bcd=0x%02X ver='%s'", built ? 1 : 0,
                  probed ? 1 : 0, bcd, ver));
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    // Pre-load probe on a real V1.3 file.
    {
        const std::string path = fixture_path("gate_probe13");
        const bool built =
            write_nex_bank_fixture(path, kHdrPC, kHdrSP, 0, 0, 2, {}, 0, "V1.3");
        uint8_t bcd = 0;
        char ver[5] = {0};
        const bool probed = built && NexLoader::probe_version(path, bcd, ver);
        check("NEXGATE-05",
              "probe_version on a V1.3 file: true, bcd 0x13, string \"V1.3\" (GH #228)",
              probed && bcd == 0x13 && std::strcmp(ver, "V1.3") == 0,
              fmt("built=%d probed=%d bcd=0x%02X ver='%s'", built ? 1 : 0,
                  probed ? 1 : 0, bcd, ver));
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    // The probe answers false — never "gated" — for a non-NEX file and for a
    // file that cannot be read: those fall through to the full load(), whose
    // own error names the real problem.
    {
        const std::string bad = fixture_path("gate_notnex");
        std::ofstream f(bad, std::ios::binary | std::ios::trunc);
        f.write("NOPE1234", 8);
        f.close();
        uint8_t bcd = 0;
        char ver[5] = {0};
        const bool bad_probed  = NexLoader::probe_version(bad, bcd, ver);
        const bool gone_probed = NexLoader::probe_version(bad + ".missing", bcd, ver);
        check("NEXGATE-06",
              "probe_version is false for a non-NEX magic and for an unreadable path — "
              "the gate never fires on files the NEX loader would not parse (GH #228)",
              !bad_probed && !gone_probed,
              fmt("bad_magic=%d missing=%d want 0/0", bad_probed ? 1 : 0,
                  gone_probed ? 1 : 0));
        std::error_code ec;
        std::filesystem::remove(bad, ec);
    }

    // Enforcement seam: Emulator::load_nex refuses a V1.3 file under the
    // default config, while NexLoader::load() itself still accepts the very
    // same file — the gate governs the entry point, not the loader.
    {
        const std::string path = fixture_path("gate_refuse13");
        const bool built =
            write_nex_bank_fixture(path, kHdrPC, kHdrSP, 0, 0, 2, {}, 0, "V1.3");

        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        Emulator emu;
        const bool refused = built && emu.init(cfg) && !emu.load_nex(path);

        NexLoader loader;
        const bool loader_ok = built && loader.load(path);

        check("NEXGATE-07",
              "Emulator::load_nex refuses a V1.3 file without the opt-in, yet "
              "NexLoader::load() accepts the same file — the gate sits at the entry "
              "seam, the V1.3 loader stays functional (GH #228)",
              refused && loader_ok,
              fmt("built=%d entry_refused=%d loader_load=%d want 1/1/1", built ? 1 : 0,
                  refused ? 1 : 0, loader_ok ? 1 : 0));
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    // The opt-in admits the same V1.3 file.
    {
        const std::string path = fixture_path("gate_allow13");
        const bool built =
            write_nex_bank_fixture(path, kHdrPC, kHdrSP, 0, 0, 2, {}, 0, "V1.3");

        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        cfg.allow_experimental_nex_v13 = true;
        Emulator emu;
        const bool loaded = built && emu.init(cfg) && emu.load_nex(path);
        check("NEXGATE-08",
              "with allow_experimental_nex_v13 (--experimental-nex-v1.3 / GUI Proceed) "
              "Emulator::load_nex loads the identical V1.3 file (GH #228)",
              loaded,
              fmt("built=%d loaded=%d want 1/1", built ? 1 : 0, loaded ? 1 : 0));
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    // Control: V1.0/V1.1/V1.2 load through the same entry point with NO
    // opt-in — the gate changed nothing for conforming files.
    {
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        bool all_ok = true;
        std::string detail;
        for (const char* ver : {"V1.0", "V1.1", "V1.2"}) {
            const std::string path = fixture_path("gate_conform");
            const bool built =
                write_nex_bank_fixture(path, kHdrPC, kHdrSP, 0, 0, 2, {}, 0, ver);
            Emulator emu;
            const bool loaded = built && emu.init(cfg) && emu.load_nex(path);
            if (!loaded) {
                all_ok = false;
                detail = fmt("%s: built=%d loaded=%d", ver, built ? 1 : 0, loaded ? 1 : 0);
            }
            std::error_code ec;
            std::filesystem::remove(path, ec);
        }
        check("NEXGATE-09",
              "control: V1.0, V1.1 and V1.2 files load via Emulator::load_nex without "
              "any opt-in — conforming behaviour is unchanged (GH #228)",
              all_ok, detail);
    }

    // The GUI keys its probe on the same dispatch emulator_apply_load() uses:
    // .nex and unknown extensions reach load_nex, the seven named formats do
    // not, and the match is case-insensitive like the dispatch itself.
    check("NEXGATE-10",
          "emulator_load_routes_to_nex: true for .nex/.NEX/unknown/none, false for "
          "every extension with its own emulator_apply_load branch (GH #228)",
          emulator_load_routes_to_nex("a.nex") &&
          emulator_load_routes_to_nex("a.NEX") &&
          emulator_load_routes_to_nex("a.xyz") &&
          emulator_load_routes_to_nex("noext") &&
          !emulator_load_routes_to_nex("a.tap") &&
          !emulator_load_routes_to_nex("a.tzx") &&
          !emulator_load_routes_to_nex("a.sna") &&
          !emulator_load_routes_to_nex("a.szx") &&
          !emulator_load_routes_to_nex("a.z80") &&
          !emulator_load_routes_to_nex("a.wav") &&
          !emulator_load_routes_to_nex("a.rzx") &&
          !emulator_load_routes_to_nex("a.TAP"),
          fmt("nex=%d NEX=%d xyz=%d noext=%d tap=%d tzx=%d sna=%d szx=%d z80=%d wav=%d rzx=%d TAP=%d",
              emulator_load_routes_to_nex("a.nex") ? 1 : 0,
              emulator_load_routes_to_nex("a.NEX") ? 1 : 0,
              emulator_load_routes_to_nex("a.xyz") ? 1 : 0,
              emulator_load_routes_to_nex("noext") ? 1 : 0,
              emulator_load_routes_to_nex("a.tap") ? 1 : 0,
              emulator_load_routes_to_nex("a.tzx") ? 1 : 0,
              emulator_load_routes_to_nex("a.sna") ? 1 : 0,
              emulator_load_routes_to_nex("a.szx") ? 1 : 0,
              emulator_load_routes_to_nex("a.z80") ? 1 : 0,
              emulator_load_routes_to_nex("a.wav") ? 1 : 0,
              emulator_load_routes_to_nex("a.rzx") ? 1 : 0,
              emulator_load_routes_to_nex("a.TAP") ? 1 : 0));
}

namespace {

// ── GH #454: what apply() writes to bank 5 and the border ────────────
//
// Oracle: nexload.asm (V1.0-V1.2). Its only clear is, above the
// DONTRESETNEXTREGS gate (:323), on every load:
//     :319  xor a:out (254),a                      border 0
//     :320  ld hl,$5800:ld de,$5801:ld bc,$2ff:ld (hl),0:ldir
// i.e. attributes $5800-$5AFF = 0. The lines at :271-:272 / :276-:278 are
// commented out; no full bank-5 clear exists. The header border is written
// only past `or a:jp z,.skpbmp` on LOADSCR (:424-:425, :512). Every
// expectation below was also measured by running the real nexload on the
// emulated card (probe NEX files that dump bank 5 to a magic port).
//
// Bank 5 is seeded with 0xC3 before apply(), which is the warm-start
// situation: apply() finds a resident machine, not zeroed RAM. The border
// is preset to 6 so "kept" and "set to 0" can be told apart.

constexpr uint8_t kSentinel = 0xC3;

void write_bank5_byte(Mmu& mmu, size_t off, uint8_t v) {
    constexpr int      TEMP_SLOT = 7;
    constexpr uint16_t SLOT_BASE = 0xE000;
    const uint8_t saved = mmu.get_page(TEMP_SLOT);
    mmu.set_page(TEMP_SLOT, static_cast<uint8_t>(10 + off / 0x2000));
    mmu.write(static_cast<uint16_t>(SLOT_BASE + (off % 0x2000)), v);
    mmu.set_page(TEMP_SLOT, saved);
}

struct B5Opts {
    uint8_t screen_flag = 0;
    size_t  screen_bytes = 0;
    bool    with_palette = false;
    uint8_t border = 5;
    uint8_t dont_reset_regs = 0;
    bool    with_bank5 = false;
};

struct B5Fixture {
    Emulator emu;
    bool     ok = false;

    B5Fixture(const B5Opts& o, const char* tag) {
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        emu.init(cfg);
        for (size_t i = 0; i < 0x4000; ++i) write_bank5_byte(emu.mmu(), i, kSentinel);
        emu.ula().set_border(6);

        const size_t pal = o.with_palette ? 512u : 0u;
        std::vector<uint8_t> file(512, 0x00);
        std::memcpy(file.data() + 0, "Next", 4);
        std::memcpy(file.data() + 4, "V1.1", 4);
        file[9]  = o.with_bank5 ? 1 : 0;
        file[10] = o.screen_flag;
        file[11] = o.border;
        file[12] = 0x00; file[13] = 0xFF;   // SP
        file[14] = 0x00; file[15] = 0x80;   // PC
        if (o.with_bank5) file[18 + 5] = 1;
        file[134] = o.dont_reset_regs;
        file.resize(512 + pal + o.screen_bytes + (o.with_bank5 ? 16384u : 0u), 0x00);
        for (int i = 0; i < static_cast<int>(pal / 2); ++i) {
            file[512 + i * 2]     = pal_lo(i);
            file[512 + i * 2 + 1] = pal_hi(i);
        }
        for (size_t i = 0; i < o.screen_bytes; ++i) file[512 + pal + i] = payload_byte(i);
        if (o.with_bank5)
            for (size_t i = 0; i < 16384; ++i)
                file[512 + pal + o.screen_bytes + i] = payload_byte(i + 7);

        const std::string path = fixture_path(tag);
        {
            std::ofstream f(path, std::ios::binary | std::ios::trunc);
            if (!f) return;
            f.write(reinterpret_cast<const char*>(file.data()),
                    static_cast<std::streamsize>(file.size()));
        }
        NexLoader loader;
        if (loader.load(path)) ok = loader.apply(emu);
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    uint8_t at(uint16_t addr) { return read_bank5(emu.mmu(), addr - 0x4000u); }

    // First address in [lo, hi] whose byte is not `want`, or -1.
    int first_not(uint16_t lo, uint16_t hi, uint8_t want) {
        for (uint32_t a = lo; a <= hi; ++a)
            if (at(static_cast<uint16_t>(a)) != want) return static_cast<int>(a);
        return -1;
    }
    int first_not_payload(uint16_t lo, uint16_t hi, size_t src_off) {
        for (uint32_t a = lo; a <= hi; ++a)
            if (at(static_cast<uint16_t>(a)) != payload_byte(src_off + (a - lo))) return static_cast<int>(a);
        return -1;
    }
};

std::string bad_str(const char* what, int a, uint8_t got) {
    return a < 0 ? std::string(what) + " ok"
                 : fmt("%s: first bad $%04X = %02X", what, a, got);
}

void test_bank5_clear() {
    set_group("NEXB5");

    {
        B5Fixture f(B5Opts{}, "b5a");
        const int bad = f.ok ? f.first_not(0x4000, 0x57FF, kSentinel) : 0x4000;
        check("NEXB5-01", "V1.1 no screen: pixels $4000-$57FF are kept (nexload.asm clears only the attributes, :320; :271-:272 are commented out)",
              f.ok && bad < 0, bad_str("pixels", bad, f.ok ? f.at(static_cast<uint16_t>(bad)) : 0));
        const int bad2 = f.ok ? f.first_not(0x5800, 0x5AFF, 0x00) : 0x5800;
        check("NEXB5-02", "V1.1 no screen: attributes $5800-$5AFF are set to 0 (nexload.asm:320 ld (hl),0:ldir, bc=$2ff)",
              f.ok && bad2 < 0, bad_str("attrs", bad2, f.ok ? f.at(static_cast<uint16_t>(bad2)) : 0));
        const int bad3 = f.ok ? f.first_not(0x5B00, 0x7FFF, kSentinel) : 0x5B00;
        check("NEXB5-03", "V1.1 no screen: $5B00-$7FFF (system variables and the rest of bank 5) are kept (nexload.asm writes nothing there)",
              f.ok && bad3 < 0, bad_str("sysvars", bad3, f.ok ? f.at(static_cast<uint16_t>(bad3)) : 0));
        check("NEXB5-05", "V1.1 no screen, header border 5, border preset 6: border is 0 (nexload.asm:319 sets it; :424 skips :425/:512 without a screen)",
              f.ok && f.emu.ula().get_border() == 0,
              fmt("border=%d (want 0)", f.emu.ula().get_border()));
    }
    {
        B5Opts o; o.dont_reset_regs = 1;
        B5Fixture f(o, "b5k");
        const int pix = f.ok ? f.first_not(0x4000, 0x57FF, kSentinel) : 0x4000;
        const int att = f.ok ? f.first_not(0x5800, 0x5AFF, 0x00) : 0x5800;
        const int sys = f.ok ? f.first_not(0x5B00, 0x7FFF, kSentinel) : 0x5B00;
        check("NEXB5-04", "V1.1 DONTRESETNEXTREGS=1: the attribute clear and border 0 still happen, pixels and $5B00-$7FFF kept (nexload.asm:319-320 sit above the :323 gate)",
              f.ok && pix < 0 && att < 0 && sys < 0 && f.emu.ula().get_border() == 0,
              fmt("pix=%d attrs=%d sys=%d border=%d", pix, att, sys, f.emu.ula().get_border()));
    }
    {
        B5Opts o; o.screen_flag = 0x02; o.screen_bytes = 6912;
        B5Fixture f(o, "b5u");
        const int scr = f.ok ? f.first_not_payload(0x4000, 0x5AFF, 0) : 0x4000;
        const int sys = f.ok ? f.first_not(0x5B00, 0x7FFF, kSentinel) : 0x5B00;
        check("NEXB5-06", "V1.1 ULA screen, header border 5: border is 5, $4000-$5AFF is the file payload, $5B00-$7FFF kept (nexload.asm:425, :457, :512)",
              f.ok && scr < 0 && sys < 0 && f.emu.ula().get_border() == 5,
              fmt("scr=%d sys=%d border=%d (want 5)", scr, sys, f.emu.ula().get_border()));
    }
    {
        B5Opts o; o.screen_flag = 0x04; o.screen_bytes = 12288; o.with_palette = true;
        B5Fixture f(o, "b5l");
        const int lo = f.ok ? f.first_not_payload(0x4000, 0x57FF, 0) : 0x4000;
        const int hi = f.ok ? f.first_not_payload(0x6000, 0x77FF, 6144) : 0x6000;
        const int at = f.ok ? f.first_not(0x5800, 0x5AFF, 0x00) : 0x5800;
        const int k1 = f.ok ? f.first_not(0x5B00, 0x5FFF, kSentinel) : 0x5B00;
        const int k2 = f.ok ? f.first_not(0x7800, 0x7FFF, kSentinel) : 0x7800;
        check("NEXB5-07", "V1.1 LoRes screen: halves land at $4000 and $6000, $5800-$5AFF is 0, $5B00-$5FFF and $7800-$7FFF kept (nexload.asm:320, :472, :474)",
              f.ok && lo < 0 && hi < 0 && at < 0 && k1 < 0 && k2 < 0,
              fmt("lo=%d hi=%d attrs=%d k1=%d k2=%d", lo, hi, at, k1, k2));
    }
    {
        B5Opts o; o.with_bank5 = true;
        B5Fixture f(o, "b5b");
        const int bad = f.ok ? f.first_not_payload(0x4000, 0x7FFF, 7) : 0x4000;
        check("NEXB5-08", "V1.1 file carrying bank 5: all 16 KB is the bank payload, loaded after the clear (nexload.asm:525 ld ix,$4000:ld bc,$4000)",
              f.ok && bad < 0, fmt("first bad $%04X", bad));
    }
    {
        // LOADSCR = 0x80 (NOPAL alone) is non-zero, so nexload.asm:424 does not
        // skip :425; :426 skips the palette, no block loads, :512 writes the border.
        B5Opts o; o.screen_flag = 0x80; o.border = 5;
        B5Fixture f(o, "b5n");
        check("NEXB5-09", "V1.1 LOADSCR=0x80 (NOPAL only, no block), header border 5, preset 6: border is 5 (nexload.asm:424-426, :512 test the whole LOADSCR byte)",
              f.ok && f.emu.ula().get_border() == 5,
              fmt("border=%d (want 5)", f.emu.ula().get_border()));
    }
    {
        // The loaders write the raw header byte (nexload.asm:512 out (254),a).
        // 0x15 = border 5 plus OUT 0xFE bit 4 (the EAR latch): IN 0xFE bit 6 reads
        // it back ORed (an idle Next reads 0xBF, bit 6 clear).
        B5Opts o; o.screen_flag = 0x02; o.screen_bytes = 6912; o.border = 0x15;
        B5Fixture f(o, "b5r");
        const uint8_t in_fe = f.ok ? f.emu.port().in(0x00FE) : 0;
        check("NEXB5-10", "V1.1 ULA screen, header border 0x15: border is 5 and the raw byte reaches port 0xFE, so the EAR latch reads back in IN 0xFE bit 6 (nexload.asm:512 writes the unmasked byte)",
              f.ok && f.emu.ula().get_border() == 5 && (in_fe & 0x40) != 0,
              fmt("border=%d (want 5) IN 0xFE=%02X (bit 6 want set)", f.emu.ula().get_border(), in_fe));
    }
}

} // namespace

// GH #556 — the first four header bytes. The NEXLOAD that NextZXOS ships (v18,
// header check at 0x20E4-0x2106; source ancestor tbblue nexload.asm:289-291)
// reads 512 bytes and gates on the version digits alone; it never looks at the
// "Next" magic, so a file it runs must load here (owner D-M1). The version gate
// stays the only header check.
void test_nex_magic() {
    set_group("NEXMAG");

    auto put_magic = [](const std::string& path, const char* four) {
        std::fstream f(path, std::ios::binary | std::ios::in | std::ios::out);
        f.seekp(0);
        f.write(four, 4);
    };
    auto capture = [](const std::function<void()>& body) { return capture_emulator_log(body); };

    {   // NEXMAG-01
        const std::string path = fixture_path("mag_upper");
        const bool built = write_nex_bank_fixture(path, 0x9123, 0xFE00, 0, 3, 3, {});
        put_magic(path, "NEXT");
        NexLoader loader;
        const bool ok = built && loader.load(path);
        check("NEXMAG-01",
              "a V1.2 header whose first bytes are \"NEXT\" loads, PC and SP as written (NEXLOAD v18 0x20E4-0x2106 never reads them)",
              ok && loader.header().pc == 0x9123 && loader.header().sp == 0xFE00,
              fmt("built=%d ok=%d", built, ok));
        std::error_code ec; std::filesystem::remove(path, ec);
    }
    {   // NEXMAG-02
        const std::string path = fixture_path("mag_zero");
        const bool built = write_nex_bank_fixture(path, 0x8000, 0xFF00, 0, 3, 3, {});
        const char zero4[4] = {0, 0, 0, 0};
        put_magic(path, zero4);
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        Emulator emu;
        bool ok = false;
        const std::string log = capture([&] { ok = built && emu.init(cfg) && emu.load_nex(path); });
        // Bank 3 (8K pages 6/7) holds the payload; the loader maps it at 0xC000.
        const bool bytes = ok && emu.mmu().peek(0xC000) == payload_byte(0) &&
                           emu.mmu().peek(0xC001) == payload_byte(1);
        const bool warned = log.find("not 'Next'") != std::string::npos &&
                            log.find("00 00 00 00") != std::string::npos;
        check("NEXMAG-02",
              "magic 00 00 00 00 with a V1.2 header and one bank loads, the bank bytes are in RAM, and a warning names the magic",
              ok && bytes && warned,
              fmt("built=%d ok=%d bytes=%d warned=%d", built, ok, bytes, warned));
        std::error_code ec; std::filesystem::remove(path, ec);
    }
    {   // NEXMAG-03
        const std::string path = fixture_path("mag_v99");
        const bool built = write_nex_bank_fixture(path, 0x8000, 0xFF00, 0, 3, 3, {}, 0, "V9.9");
        put_magic(path, "XXXX");
        NexLoader loader;
        bool ok = true;
        const std::string log = capture([&] { ok = loader.load(path); });
        check("NEXMAG-03",
              "magic XXXX with version V9.9 is refused by the version gate, and the message names the version, not the magic",
              built && !ok && log.find("V9.9") != std::string::npos &&
                  log.find("invalid magic") == std::string::npos,
              fmt("built=%d ok=%d", built, ok));
        std::error_code ec; std::filesystem::remove(path, ec);
    }
    {   // NEXMAG-04
        const std::string path = fixture_path("mag_probe13");
        const bool built = write_nex_bank_fixture(path, 0x8000, 0xFF00, 0, 3, 3, {}, 0, "V1.3");
        put_magic(path, "NEXT");
        uint8_t bcd = 0; char ver[5] = {0};
        const bool probed = built && NexLoader::probe_version(path, bcd, ver);
        check("NEXMAG-04",
              "probe_version on a 512-byte+ \"NEXTV1.3\" file is true with bcd 0x13, so the V1.3 opt-in prompt is still offered",
              probed && bcd == 0x13 && std::strcmp(ver, "V1.3") == 0,
              fmt("built=%d probed=%d bcd=0x%02X", built, probed, bcd));
        std::error_code ec; std::filesystem::remove(path, ec);
    }
    {   // NEXMAG-05
        const std::string path = fixture_path("mag_short");
        { std::ofstream f(path, std::ios::binary | std::ios::trunc);
          std::string h = "NextV1.2"; h.resize(100, '\0'); f.write(h.data(), 100); }
        uint8_t bcd = 0; char ver[5] = {0};
        const bool probed = NexLoader::probe_version(path, bcd, ver);
        check("NEXMAG-05",
              "probe_version on a 100-byte \"NextV1.2\" file is false: shorter than the 512-byte header load() needs",
              !probed, fmt("probed=%d", probed));
        std::error_code ec; std::filesystem::remove(path, ec);
    }

    // NEXMAG-06..10: NexLoader::preboot_check called directly (the GUI's and the CLI's pre-boot
    // seam), on 600-byte-plus fixtures: its contract is what NexLoader::load() refuses, so the
    // version boundary (V1.3 loads, V1.4 does not) and the two magic rules are each pinned.
    using PB = NexLoader::PreBoot;
    auto pre = [&](const char* tag, const char* magic, const char* ver, bool nex_ext,
                   uint8_t& bcd, size_t cut = 0) {
        const std::string path = fixture_path(tag);
        bool built = write_nex_bank_fixture(path, 0x8000, 0xFF00, 0, 3, 3, {}, 0, ver);
        if (built) put_magic(path, magic);
        if (built && cut) std::filesystem::resize_file(path, cut);
        char v[5] = {0};
        bcd = 0xFF;
        const PB r = built ? NexLoader::preboot_check(path, nex_ext, bcd, v) : PB::NotNex;
        std::error_code ec; std::filesystem::remove(path, ec);
        return r;
    };
    {
        uint8_t b1 = 0, b2 = 0;
        const PB a1 = pre("pb_v13_nex", "Next", "V1.3", true, b1);
        const PB a2 = pre("pb_v13_oth", "Next", "V1.3", false, b2);
        check("NEXMAG-06",
              "preboot_check on a 600-byte+ NextV1.3 file is Ok with bcd 0x13, for a .nex and for an unowned extension (V1.3 is what load() takes; the opt-in path stays reachable)",
              a1 == PB::Ok && a2 == PB::Ok && b1 == 0x13 && b2 == 0x13,
              fmt("a1=%d a2=%d b1=0x%02X b2=0x%02X", (int)a1, (int)a2, b1, b2));
    }
    {
        uint8_t b = 0;
        const PB r = pre("pb_v14", "Next", "V1.4", true, b);
        check("NEXMAG-07",
              "preboot_check on a NextV1.4 file is TooNew with bcd 0x14 (above what load() takes)",
              r == PB::TooNew && b == 0x14, fmt("r=%d b=0x%02X", (int)r, b));
    }
    {
        uint8_t b = 0;
        const PB r = pre("pb_511", "Next", "V1.2", true, b, 511);
        check("NEXMAG-08",
              "preboot_check on a 511-byte file is NotNex (shorter than the 512-byte header load() needs)",
              r == PB::NotNex, fmt("r=%d", (int)r));
    }
    {
        uint8_t b = 0;
        const PB r = pre("pb_unowned", "XXXX", "V1.2", false, b);
        check("NEXMAG-09",
              "preboot_check for an extension nothing owns without the Next bytes is NotNex, whatever the version field says",
              r == PB::NotNex, fmt("r=%d", (int)r));
    }
    {
        uint8_t b = 0;
        const PB r = pre("pb_nex_nomagic", "XXXX", "V1.2", true, b);
        check("NEXMAG-10",
              "preboot_check for a .nex without the Next bytes is Ok with bcd 0x12 (the NEXLOAD NextZXOS ships never reads them)",
              r == PB::Ok && b == 0x12, fmt("r=%d b=0x%02X", (int)r, b));
    }
}

// ── GH #573: where the classic Layer 2 loading screen lands ──────────
//
// nexload.asm:100-103 (LAYER_2_PAGE_0/1/2 = 9/10/11) and :441-443 read the
// screen into banks 9,10,11 = MMU pages 18..23; :367 then shows bank 9
// (NR 0x12). Pages 16/17 (bank 8) are never written by the screen block.

struct L2Fixture {
    Emulator emu;
    bool     ok = false;

    L2Fixture(const char* tag, bool with_bank9) {
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        emu.init(cfg);
        for (uint8_t pg : {16, 17, 22, 23}) {
            const uint8_t saved = emu.mmu().get_page(7);
            emu.mmu().set_page(7, pg);
            for (size_t i = 0; i < 0x2000; ++i)
                emu.mmu().write(static_cast<uint16_t>(0xE000 + i), kSentinel);
            emu.mmu().set_page(7, saved);
        }

        const std::string path = fixture_path(tag);
        if (!write_nex_fixture(path, NexHeader::SCREEN_LAYER2 | NexHeader::SCREEN_NO_PAL,
                               49152)) return;
        if (with_bank9) {
            // Append bank 9 (16 KB of 0x5A) after the screen and flag it.
            std::fstream f(path, std::ios::binary | std::ios::in | std::ios::out);
            f.seekp(9);  f.put(1);
            f.seekp(18 + 9);  f.put(1);
            f.seekp(0, std::ios::end);
            const std::vector<char> bank(16384, 0x5A);
            f.write(bank.data(), static_cast<std::streamsize>(bank.size()));
        }
        NexLoader loader;
        if (loader.load(path)) ok = loader.apply(emu);
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
};

void test_l2_screen_banks() {
    {
        L2Fixture f("l2_01", false);
        if (!f.ok) {
            check("NEXL2-01", "NEX fixture failed to load/apply", false, "load+apply returned false");
            check("NEXL2-02", "NEX fixture failed to load/apply", false, "load+apply returned false");
            check("NEXL2-03", "NEX fixture failed to load/apply", false, "load+apply returned false");
        } else {
            Mmu& m = f.emu.mmu();
            const uint8_t a = read_page(m, 18, 0), b = read_page(m, 20, 0),
                          c = read_page(m, 22, 0), d = read_page(m, 23, 0x1FFF);
            check("NEXL2-01",
                  "a V1.2 Layer 2 screen lands in banks 9-11 = pages 18-23 "
                  "(nexload.asm:100-103, :441-443)",
                  a == payload_byte(0) && b == payload_byte(16384) &&
                      c == payload_byte(32768) && d == payload_byte(49151),
                  fmt("p18[0]=%02x p20[0]=%02x p22[0]=%02x p23[1FFF]=%02x", a, b, c, d));
            const uint8_t e = read_page(m, 16, 0), g = read_page(m, 16, 0x1FFF),
                          h = read_page(m, 17, 0), i = read_page(m, 17, 0x1FFF);
            check("NEXL2-02",
                  "a V1.2 Layer 2 screen does not write bank 8 = pages 16/17 "
                  "(nexload.asm:441-443 reads nothing below page 18)",
                  e == kSentinel && g == kSentinel && h == kSentinel && i == kSentinel,
                  fmt("p16[0]=%02x p16[1FFF]=%02x p17[0]=%02x p17[1FFF]=%02x want c3", e, g, h, i));
            const int nr12 = f.emu.nextreg().read(0x12) & 0x7F;
            const uint8_t pg = static_cast<uint8_t>(nr12 * 2);
            const uint8_t j = read_page(m, pg, 0), k = read_page(m, static_cast<uint8_t>(pg + 5), 0x1FFF);
            check("NEXL2-03",
                  "the screen sits in the bank NR 0x12 points to after apply "
                  "(nexload.asm:367 + :441-443)",
                  j == payload_byte(0) && k == payload_byte(49151),
                  fmt("NR12=%d page %u[0]=%02x page %u[1FFF]=%02x", nr12, pg, j, pg + 5u, k));
        }
    }
    {
        L2Fixture f("l2_05", true);
        if (!f.ok) {
            check("NEXL2-05", "NEX fixture failed to load/apply", false, "load+apply returned false");
        } else {
            Mmu& m = f.emu.mmu();
            const uint8_t a = read_page(m, 18, 0), b = read_page(m, 19, 0x1FFF),
                          c = read_page(m, 20, 0);
            check("NEXL2-05",
                  "a V1.2 file with a Layer 2 screen AND bank 9: the bank data wins in "
                  "pages 18/19, the screen stays in 20.. (nexload.asm :441-443 then :520-545)",
                  a == 0x5A && b == 0x5A && c == payload_byte(16384),
                  fmt("p18[0]=%02x p19[1FFF]=%02x p20[0]=%02x", a, b, c));
        }
    }
}

// NEXB-ENTRY: NexLoader::entry_state(), the one source of the entry registers,
// the no-handle BC and the MMU slot table (shared by apply(), load_nex() and
// anything that starts the same program on another target). Oracle: nexload.asm
// / nexload2.asm as cited at NexLoader::entry_state(), the measured NextZXOS
// values (NEXENT group), and the NEX spec. Files: the committed z88dk fixtures
// and nexw::build() output only.
bool entry_of(const nexw::Spec& spec, const char* tag, NexEntryState& out) {
    const std::string path = fixture_path(tag);
    NexLoader nl;
    const bool ok = nexw::write(path, spec) && nl.load(path);
    if (ok) out = nl.entry_state();
    std::error_code ec;
    std::filesystem::remove(path, ec);
    return ok;
}

bool entry_of_file(const std::string& path, NexEntryState& out) {
    NexLoader nl;
    if (!nl.load(path)) return false;
    out = nl.entry_state();
    return true;
}

std::string slots_str(const NexEntryState& e) {
    std::string s;
    for (uint8_t v : e.slot_pages) s += fmt("%02X ", v);
    return s;
}

std::string z88dk_nex(const char* dir) {
#ifdef JNEXT_Z88DK_FIXTURE_DIR
    return std::string(JNEXT_Z88DK_FIXTURE_DIR) + "/master/" + dir + "/prog.nex";
#else
    (void)dir;
    return {};
#endif
}

void test_entry_source() {
    {
        NexEntryState e;
        const bool ok = entry_of_file(z88dk_nex("sccz80-debug"), e);
        const NexEntryRegs& r = e.regs;
        check("NEXB-ENTRY-01",
              "z88dk sccz80-debug (V1.1, bank 2): entry PC=HL=$8000 SP=$FF58 AF=$0044 BC=0 "
              "DE=$6FA3 (nexload.asm:537-545) IX=$8000 (last bank 2) IY=$5C3A I=$09 IM 1 "
              "AF'=$0149 BC'=$0B00 DE'=$369B HL'=$339B; slots FF FF 0A 0B 04 05 00 01",
              ok && e.has_entry && r.pc == 0x8000 && r.hl == 0x8000 && r.sp == 0xFF58 &&
              r.af == 0x0044 && r.bc == 0x0000 && r.de == 0x6FA3 && r.ix == 0x8000 &&
              r.iy == 0x5C3A && r.i == 0x09 && r.im == 1 && r.af2 == 0x0149 &&
              r.bc2 == 0x0B00 && r.de2 == 0x369B && r.hl2 == 0x339B &&
              e.slot_pages == std::array<uint8_t, 8>{0xFF, 0xFF, 0x0A, 0x0B, 0x04, 0x05, 0x00, 0x01},
              ok ? slots_str(e) + fmt("pc=%04X sp=%04X de=%04X ix=%04X", r.pc, r.sp, r.de, r.ix)
                 : "load failed");
    }
    {
        NexEntryState fx, a, b;
        const bool ok_fx = entry_of_file(z88dk_nex("sdcc-banked-run"), fx);
        nexw::Spec s;
        s.banks = {2, 10};
        s.entry_bank = 10;
        const bool ok_a = entry_of(s, "entb02a", a);
        s.entry_bank = 200;
        const bool ok_b = entry_of(s, "entb02b", b);
        check("NEXB-ENTRY-02",
              "z88dk sdcc-banked-run (banks 2, 10): IX=$C000 (last bank loaded is 10); slots 6/7 "
              "= 2*entry_bank, +1 as uint8_t: entry bank 10 -> $14 $15, entry bank 200 -> $90 $91",
              ok_fx && ok_a && ok_b && fx.regs.ix == 0xC000 &&
              a.slot_pages[6] == 0x14 && a.slot_pages[7] == 0x15 &&
              b.slot_pages[6] == 0x90 && b.slot_pages[7] == 0x91,
              fmt("ix=%04X a=%02X/%02X b=%02X/%02X", fx.regs.ix, a.slot_pages[6], a.slot_pages[7],
                  b.slot_pages[6], b.slot_pages[7]));
    }
    {
        NexEntryState cli, h1, h0;
        nexw::Spec s;
        s.version = "V1.3";
        s.cli_addr = 0xA000;
        s.cli_size = 16;
        const bool ok_cli = entry_of(s, "entb03a", cli);
        nexw::Spec one;
        one.version = "V1.3";
        one.file_handle = 1;
        const bool ok_h1 = entry_of(one, "entb03b", h1);
        nexw::Spec none;
        none.version = "V1.3";
        none.banks = {};
        none.file_handle = 1;
        const bool ok_h0 = entry_of(none, "entb03c", h0);
        check("NEXB-ENTRY-03",
              "V1.3 (nexload2.asm:379-388, :227): CLI buffer $A000/16 with handle 0 -> DE=$A010 "
              "IX=0 BC=$00FF; handle 1 with one bank -> IX=$C000; handle 1 with no bank -> IX=1",
              ok_cli && ok_h1 && ok_h0 && cli.regs.de == 0xA010 && cli.regs.ix == 0x0000 &&
              cli.regs.bc == 0x00FF && h1.regs.ix == 0xC000 && h0.regs.ix == 0x0001,
              fmt("de=%04X ix=%04X bc=%04X h1.ix=%04X h0.ix=%04X", cli.regs.de, cli.regs.ix,
                  cli.regs.bc, h1.regs.ix, h0.regs.ix));
    }
    {
        NexEntryState delay, bar, both, pc0;
        nexw::Spec s;
        s.start_delay = 3;
        const bool ok_d = entry_of(s, "entb04a", delay);
        nexw::Spec b;
        b.loading_bar = 1;
        b.bar_colour = 0x55;
        const bool ok_b = entry_of(b, "entb04b", bar);
        nexw::Spec d2 = b;
        d2.start_delay = 3;
        const bool ok_2 = entry_of(d2, "entb04d", both);
        nexw::Spec z;
        z.pc = 0;
        const bool ok_z = entry_of(z, "entb04c", pc0);
        check("NEXB-ENTRY-04",
              "V1.2 DE low byte (nexload.asm:575-577, :616-631): start delay 3 -> $00; loading "
              "bar on, colour $55, no start delay -> $55; both -> $00 (the delay counts E down); "
              "header PC 0 -> has_entry false",
              ok_d && ok_b && ok_2 && ok_z && (both.regs.de & 0xFF) == 0x00 && (delay.regs.de & 0xFF) == 0x00 &&
              (bar.regs.de & 0xFF) == 0x55 && !pc0.has_entry,
              fmt("delay.de=%04X bar.de=%04X pc0.has_entry=%d", delay.regs.de, bar.regs.de,
                  pc0.has_entry ? 1 : 0));
    }
}

// GH #519 - NexLoader::bank_data(): the 16 KB of a bank as the file stores them. Oracle: the
// NEX format spec's bank order (5, 2, 0, 1, 3, 4, 6, 7 ...), written out here by hand, and
// apply(), which puts bank N into pages 2N and 2N+1.
std::vector<uint8_t> bank_pattern(int bank) {
    std::vector<uint8_t> v(16384);
    for (size_t i = 0; i < v.size(); ++i)
        // The two 8 KB halves differ (i >> 13), so a half taken from the wrong place cannot match.
        v[i] = static_cast<uint8_t>((i * 7u + (i >> 8) * 3u + (i >> 13) * 29u + static_cast<unsigned>(bank) * 13u + 1u) & 0xFF);
    return v;
}

void test_bank_data() {
    // The spec's order of the banks this fixture holds: 5 first, then 2, 0, 3, then 111.
    const int order[] = {5, 2, 0, 3, 111};
    std::vector<uint8_t> file(512, 0x00);
    std::memcpy(file.data() + 0, "Next", 4);
    std::memcpy(file.data() + 4, "V1.2", 4);
    file[9]  = 5;
    file[12] = 0x00; file[13] = 0xFF;   // SP
    file[14] = 0x00; file[15] = 0x80;   // PC
    for (const int b : order) file[18 + b] = 1;
    for (const int b : order) {
        const std::vector<uint8_t> p = bank_pattern(b);
        file.insert(file.end(), p.begin(), p.end());
    }
    const std::string path = fixture_path("bankdata");
    {
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
    }
    NexLoader before;
    const bool null_before = before.bank_data(5) == nullptr;
    NexLoader loader;
    const bool loaded = loader.load(path);
    bool each = loaded;
    std::string bad;
    for (const int b : order) {
        const uint8_t* d = loaded ? loader.bank_data(b) : nullptr;
        const std::vector<uint8_t> want = bank_pattern(b);
        if (!d || std::memcmp(d, want.data(), want.size()) != 0) { each = false; bad += " " + std::to_string(b); }
    }
    bool same_as_apply = false;
    if (loaded) {
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        emu.init(cfg);
        same_as_apply = loader.apply(emu);
        for (const int b : order) {
            const uint8_t* d = loader.bank_data(b);
            const uint8_t* lo = emu.mmu().nr_page_ptr(static_cast<uint8_t>(b * 2));
            const uint8_t* hi = emu.mmu().nr_page_ptr(static_cast<uint8_t>(b * 2 + 1));
            same_as_apply = same_as_apply && d && lo && hi && std::memcmp(d, lo, 8192) == 0 &&
                            std::memcmp(d + 8192, hi, 8192) == 0;
        }
    }
    check("NEXB-DATA-01", "bank_data(b) returns each present bank's 16 KB at its place in the spec's bank order (5, 2, 0, 3, 111), "
                          "and the same bytes apply() writes to pages 2b and 2b+1",
          loaded && each && same_as_apply && null_before,
          "banks off:" + bad + " loaded=" + std::to_string(loaded) + " apply=" + std::to_string(same_as_apply) +
              " nullbefore=" + std::to_string(null_before));
    check("NEXB-DATA-02", "bank_data() is null for a bank the header does not list, for 112 and for -1, and before load()",
          loaded && loader.bank_data(1) == nullptr && loader.bank_data(4) == nullptr &&
              loader.bank_data(110) == nullptr && loader.bank_data(112) == nullptr &&
              loader.bank_data(-1) == nullptr && null_before);
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

int main() {
    std::printf("NEX loader screen-ingest tests (issue #68)\n\n");

    set_group("NEXSCR");

    // NEXSCR-LORES-01/02/03 — nexload.asm:472,:474
    test_split_screen("lores", NexHeader::SCREEN_LORES,
                      "NEXSCR-LORES-01", "NEXSCR-LORES-02", "NEXSCR-LORES-03",
                      "nexload.asm:472", "nexload.asm:474",
                      /*with_palette=*/true);   // LoRes without NO_PAL: palette is mandatory

    // NEXSCR-HIRES-01/02/03 — nexload.asm:488,:490
    test_split_screen("hires", NexHeader::SCREEN_HIRES,
                      "NEXSCR-HIRES-01", "NEXSCR-HIRES-02", "NEXSCR-HIRES-03",
                      "nexload.asm:488", "nexload.asm:490");

    // NEXSCR-HICOL-01/02/03 — nexload.asm:505,:507
    test_split_screen("hicol", NexHeader::SCREEN_HICOLOUR,
                      "NEXSCR-HICOL-01", "NEXSCR-HICOL-02", "NEXSCR-HICOL-03",
                      "nexload.asm:505", "nexload.asm:507");

    // NEXSCR-ULA-01 — control row. The classic 6912-byte ULA screen is a
    // SINGLE contiguous fread (nexload.asm:457 `ld ix,$4000 : ld bc,$1b00`),
    // so it must NOT be split: bytes 0x1800-0x1AFF are the ULA attribute
    // block and belong at bank-5 0x1800, exactly where the split formats
    // leave a hole. This row fails if the split is over-generalised.
    {
        constexpr size_t ULA_SIZE = 6912;
        LoadedFixture f(NexHeader::SCREEN_ULA, ULA_SIZE, "ula");
        if (!f.ok) {
            check("NEXSCR-ULA-01", "NEX fixture failed to load/apply", false,
                  "load+apply returned false");
        } else {
            size_t bad = 0; uint8_t got = 0, want = 0;
            bool ok = bank5_matches_payload(f.emu.mmu(), 0x0000, 0, ULA_SIZE, bad, got, want);
            check("NEXSCR-ULA-01",
                  "SCREEN_ULA stays one contiguous 6912-byte run at bank-5 "
                  "0x0000-0x1AFF, attributes included (nexload.asm:457)",
                  ok,
                  fmt("nexload.asm:457: bank5[0x%04zX]=0x%02X want 0x%02X", bad, got, want));
        }
    }

    // =================================================================
    // NEXPAL — the 512-byte loading-screen palette block (issue #156)
    //
    // nexload.asm:426-427 gates the palette read on the screen KIND, not
    // on Layer 2 alone:
    //
    //   ld a,(IsLoadingScr):and 128:jr nz,.skppal      ; NO_PAL   → skip
    //   ld a,(IsLoadingScr):and %11010:jr nz,.skppal   ; ULA|HIRES|HICOL → skip
    //   ld ix,$c200:ld bc,$200:call fread              ; else 512 bytes
    //
    // so a LoRes screen carries one too. jnext counted it for Layer 2
    // only, so every LoRes-with-palette NEX had its screen AND its banks
    // read 512 bytes early. The discriminating real-world evidence is the
    // size of ped7g's own conformance pair (github.com/ped7g/
    // ZXSpectrumNextMisc, nexload2/):
    //
    //   tmLoRes.nex      29696 = 512 hdr + 512 pal + 12288 LoRes + 16384 bank
    //   tmLoResNoPal.nex 29184 = 512 hdr +   0     + 12288 LoRes + 16384 bank
    //
    // The 512-byte delta between two otherwise identical files IS the
    // palette block, and it is present exactly when NO_PAL is clear.
    // =================================================================

    set_group("NEXPAL");

    struct RegionCase {
        const char* id;
        const char* tag;
        uint8_t     flags;
        size_t      screen_bytes;
        bool        with_palette;
        uint64_t    expect_offset;
        const char* desc;
    };

    // payload_offset() is the first byte after the header-described
    // region, i.e. 512 + palette + screen (these fixtures declare no
    // banks), so it reads out the loader's palette accounting directly.
    static const RegionCase kRegionCases[] = {
        {"NEXPAL-01", "palregion_lores", NexHeader::SCREEN_LORES, 12288, true, 512 + 512 + 12288,
         "LoRes screen WITHOUT NO_PAL carries a 512-byte palette block "
         "(nexload.asm:426-427; tmLoRes.nex 29696 vs tmLoResNoPal.nex 29184)"},
        {"NEXPAL-02", "palregion_loresnp",
         static_cast<uint8_t>(NexHeader::SCREEN_LORES | NexHeader::SCREEN_NO_PAL), 12288, false,
         512 + 12288,
         "LoRes screen WITH NO_PAL (bit 7) carries no palette block "
         "(nexload.asm:426 `and 128:jr nz,.skppal`)"},
        {"NEXPAL-03", "palregion_l2", NexHeader::SCREEN_LAYER2, 49152, true, 512 + 512 + 49152,
         "Layer 2 screen without NO_PAL still carries its palette block "
         "(control row — behaviour predates issue #156)"},
        {"NEXPAL-04", "palregion_ula", NexHeader::SCREEN_ULA, 6912, false, 512 + 6912,
         "a ULA screen NEVER carries a palette, NO_PAL clear or not "
         "(nexload.asm:427 `and %11010` — bit 1 is in the mask)"},
        {"NEXPAL-05", "palregion_hires", NexHeader::SCREEN_HIRES, 12288, false, 512 + 12288,
         "a Timex HiRes screen NEVER carries a palette (nexload.asm:427, bit 3 in %11010)"},
        {"NEXPAL-06", "palregion_hicol", NexHeader::SCREEN_HICOLOUR, 12288, false, 512 + 12288,
         "a Timex HiColour screen NEVER carries a palette (nexload.asm:427, bit 4 in %11010)"},
    };

    for (const RegionCase& c : kRegionCases) {
        LoadedFixture f(c.flags, c.screen_bytes, c.tag, c.with_palette);
        if (!f.ok) {
            check(c.id, c.desc, false, "load+apply returned false");
            continue;
        }
        check(c.id, c.desc, f.payload_offset == c.expect_offset,
              fmt("payload_offset=%llu want %llu",
                  static_cast<unsigned long long>(f.payload_offset),
                  static_cast<unsigned long long>(c.expect_offset)));
    }

    // NEXPAL-07 — the content check that a size-only test cannot make: with
    // the palette counted, the LoRes screen data starts AFTER it, so bank-5
    // 0x0000 holds payload_byte(0), not pal_lo(0). Pre-fix this row read the
    // palette bytes as screen pixels.
    {
        LoadedFixture f(NexHeader::SCREEN_LORES, 12288, "palskip_lores", /*with_palette=*/true);
        if (!f.ok) {
            check("NEXPAL-07", "NEX fixture failed to load/apply", false,
                  "load+apply returned false");
        } else {
            size_t bad = 0; uint8_t got = 0, want = 0;
            const bool ok = bank5_matches_payload(f.emu.mmu(), 0x0000, 0, 6144, bad, got, want);
            check("NEXPAL-07",
                  "LoRes screen data is read AFTER the 512-byte palette block, so bank-5 "
                  "0x0000 holds screen byte 0 and not palette byte 0 (nexload.asm:428,:472)",
                  ok,
                  fmt("bank5[0x%04zX]=0x%02X want 0x%02X (pal_lo(0)=0x%02X — a match here means "
                      "the palette was ingested as pixels)", bad, got, want, pal_lo(0)));
        }
    }

    // NEXPAL-08/09 — WHICH palette bank the block lands in. nexload.asm:429-433:
    //   ld a,(IsLoadingScr):and 4:jr z,.nlores
    //   NEXTREG_nn PALETTE_CONTROL_REGISTER,%00000001 : jr .nl2   ; LoRes → ULA palette
    // .nlores
    //   NEXTREG_nn PALETTE_CONTROL_REGISTER,%00010000             ; else  → Layer 2 palette
    // LoRes reads the ULA palette, so its loading-screen palette must go there.
    {
        LoadedFixture f(NexHeader::SCREEN_LORES, 12288, "paltarget_lores", /*with_palette=*/true);
        if (!f.ok) {
            check("NEXPAL-08", "NEX fixture failed to load/apply", false, "load+apply returned false");
            check("NEXPAL-09", "NEX fixture failed to load/apply", false, "load+apply returned false");
        } else {
            auto& pal = f.emu.palette();
            int bad_idx = -1;
            for (int i = 0; i < 256; ++i) {
                if (pal.ula_rgb333(false, static_cast<uint8_t>(i)) != pal_expected_rgb333(i)) {
                    bad_idx = i;
                    break;
                }
            }
            check("NEXPAL-08",
                  "a LoRes loading-screen palette lands in the ULA-first palette, all 256 "
                  "entries (nexload.asm:430 NR 0x43 = %00000001)",
                  bad_idx < 0,
                  bad_idx < 0 ? std::string{}
                              : fmt("ULA pal[%d]=0x%03X want 0x%03X", bad_idx,
                                    pal.ula_rgb333(false, static_cast<uint8_t>(bad_idx)),
                                    pal_expected_rgb333(bad_idx)));

            // Discriminator: if the target selection is wrong the same bytes
            // land in the Layer 2 palette instead. Entry 1 is chosen because
            // pal_lo(1)=0xAF is not a Layer 2 default value.
            const uint8_t l2_entry1 = pal.layer2_rgb8(1);
            const uint8_t leaked    = pal_lo(1);
            check("NEXPAL-09",
                  "a LoRes loading-screen palette does NOT touch the Layer 2 palette "
                  "(nexload.asm:430 selects NR 0x43 = %00000001, not %00010000)",
                  l2_entry1 != leaked,
                  fmt("Layer2 pal[1]=0x%02X == pal_lo(1)=0x%02X — the LoRes palette leaked "
                      "into the Layer 2 bank", l2_entry1, leaked));
        }
    }

    // NEXPAL-10 — the Layer 2 side of the same selector (control row).
    {
        LoadedFixture f(NexHeader::SCREEN_LAYER2, 49152, "paltarget_l2", /*with_palette=*/true);
        if (!f.ok) {
            check("NEXPAL-10", "NEX fixture failed to load/apply", false, "load+apply returned false");
        } else {
            auto& pal = f.emu.palette();
            int bad_idx = -1;
            for (int i = 0; i < 256; ++i) {
                // layer2_rgb8() returns the 8-bit RRRGGGBB form of the stored
                // 9-bit entry, which is exactly the first of the two NR 0x44
                // bytes the file supplies.
                if (pal.layer2_rgb8(static_cast<uint8_t>(i)) != pal_lo(i)) {
                    bad_idx = i;
                    break;
                }
            }
            check("NEXPAL-10",
                  "a Layer 2 loading-screen palette lands in the Layer2-first palette "
                  "(nexload.asm:432 NR 0x43 = %00010000)",
                  bad_idx < 0,
                  bad_idx < 0 ? std::string{}
                              : fmt("Layer2 pal[%d]=0x%02X want 0x%02X", bad_idx,
                                    pal.layer2_rgb8(static_cast<uint8_t>(bad_idx)),
                                    pal_lo(bad_idx)));
        }
    }

    // =================================================================
    // NEXDISP — the display-mode writes that end every loading-screen
    // block. Loading the pixels is only half of what nexload.asm does;
    // without these three writes the screen sits in RAM invisible, which
    // is what jnext did for every non-ULA kind (issue #156: tmHiCol,
    // tmHiRes, tmLoRes and tmLoResNoPal all rendered a black screen).
    // =================================================================

    set_group("NEXDISP");

    struct DisplayCase {
        const char*   id;
        NexScreenKind kind;
        uint8_t       hires_colour;
        uint8_t       want_123b;
        uint8_t       want_nr15;
        uint8_t       want_ff;
        const char*   desc;
    };

    static const DisplayCase kDisplayCases[] = {
        {"NEXDISP-L2-01", NexScreenKind::LAYER2, 0x00, 0x02, 0x01, 0x00,
         "Layer 2 screen: port $123B=2 (L2 visible), NR $15=SLU|SPRITES, Timex mode 0 "
         "(nexload.asm:444-446)"},
        {"NEXDISP-ULA-01", NexScreenKind::ULA, 0x00, 0x00, 0x01, 0x00,
         "ULA screen: port $123B=0 (L2 off), NR $15=SLU|SPRITES, Timex mode 0 "
         "(nexload.asm:459-461)"},
        {"NEXDISP-LORES-01", NexScreenKind::LORES, 0x00, 0x00, 0x81, 0x03,
         "LoRes screen: NR $15 bit 7 LORES_ENABLE set (nexload.asm:145,:476) and "
         "Timex mode 3 (nexload.asm:477)"},
        {"NEXDISP-HIRES-01", NexScreenKind::HIRES, 0x00, 0x00, 0x01, 0x06,
         "Timex HiRes screen: port $FF = 6 when HIRESCOL is 0 (nexload.asm:493)"},
        {"NEXDISP-HIRES-02", NexScreenKind::HIRES, 0xFF, 0x00, 0x01, 0x3E,
         "Timex HiRes ink colour comes from HIRESCOL bits 5:3 only: "
         "0xFF -> (0xFF & %111000) | 6 = 0x3E (nexload.asm:493 `and %111000:or 6`)"},
        {"NEXDISP-HICOL-01", NexScreenKind::HICOLOUR, 0x00, 0x00, 0x01, 0x02,
         "Timex HiColour screen: port $FF = 2 (nexload.asm:510)"},
    };

    for (const DisplayCase& c : kDisplayCases) {
        const NexScreenDisplay d = nex_loading_screen_display(c.kind, c.hires_colour);
        check(c.id, c.desc,
              d.port_123b == c.want_123b && d.nr_15 == c.want_nr15 && d.port_ff == c.want_ff,
              fmt("got {$123B=0x%02X NR$15=0x%02X $FF=0x%02X} want {0x%02X 0x%02X 0x%02X}",
                  d.port_123b, d.nr_15, d.port_ff, c.want_123b, c.want_nr15, c.want_ff));
    }

    // =================================================================
    // NEXORD — end-to-end: the writes above must actually reach the
    // machine, and must SURVIVE the NextREG-init block.
    //
    // nexload.asm resets the registers FIRST (:321-410, the
    // `.dontresetregs` fallthrough, which includes `NEXTREG_nn 21,1`) and
    // runs the loading-screen block AFTER (:424-511), so the screen block
    // has the last word. jnext used to run them the other way round: the
    // init block's NR $15 = 0x01 wiped the LoRes enable bit, and its
    // NR $40/$41 pair (ULA palette entry 0x18 = 0xE3) overwrote one entry
    // of a LoRes screen's palette.
    // =================================================================

    set_group("NEXORD");

    // Port 0xFF readback: Ula::get_screen_mode_reg() is the raw byte last
    // written to port 0xFF (zxula.vhd:191 `screen_mode_s <= i_port_ff_reg(2:0)`).
    struct EndToEndCase {
        const char* id;
        const char* tag;
        uint8_t     flags;
        size_t      screen_bytes;
        bool        with_palette;
        uint8_t     want_nr15;
        uint8_t     want_ff;
        bool        want_l2_enabled;
        const char* desc;
    };

    static const EndToEndCase kEndToEnd[] = {
        {"NEXORD-01", "e2e_ula", NexHeader::SCREEN_ULA, 6912, false, 0x01, 0x00, false,
         "after a ULA loading screen the machine is in Timex mode 0 with NR $15 = 0x01 "
         "(nexload.asm:459-461)"},
        {"NEXORD-02", "e2e_lores", NexHeader::SCREEN_LORES, 12288, true, 0x81, 0x03, false,
         "after a LoRes loading screen NR $15 KEEPS bit 7 and Timex mode is 3 — the "
         "NextREG-init block must not run after the screen block (nexload.asm:476-477)"},
        {"NEXORD-03", "e2e_hires", NexHeader::SCREEN_HIRES, 12288, false, 0x01, 0x06, false,
         "after a HiRes loading screen the machine is in Timex mode 6 (nexload.asm:493)"},
        {"NEXORD-04", "e2e_hicol", NexHeader::SCREEN_HICOLOUR, 12288, false, 0x01, 0x02, false,
         "after a HiColour loading screen the machine is in Timex mode 2 (nexload.asm:510)"},
        {"NEXORD-05", "e2e_l2", NexHeader::SCREEN_LAYER2, 49152, true, 0x01, 0x00, true,
         "after a Layer 2 loading screen Layer 2 is VISIBLE — port $123B bit 1 "
         "(nexload.asm:444)"},
    };

    for (const EndToEndCase& c : kEndToEnd) {
        LoadedFixture f(c.flags, c.screen_bytes, c.tag, c.with_palette);
        if (!f.ok) {
            check(c.id, c.desc, false, "load+apply returned false");
            continue;
        }
        const uint8_t nr15 = f.emu.nextreg().read(0x15);
        const uint8_t ff   = f.emu.renderer().ula().get_screen_mode_reg();
        const bool    l2   = f.emu.layer2().enabled();
        check(c.id, c.desc,
              nr15 == c.want_nr15 && ff == c.want_ff && l2 == c.want_l2_enabled,
              fmt("got {NR$15=0x%02X $FF=0x%02X L2en=%d} want {0x%02X 0x%02X %d}",
                  nr15, ff, l2 ? 1 : 0, c.want_nr15, c.want_ff, c.want_l2_enabled ? 1 : 0));
    }

    // NEXORD-06 — the palette-clobber half of the same ordering bug. The
    // NextREG-init block writes ULA palette entry 0x18 = 0xE3; if it runs
    // AFTER the screen block it destroys entry 24 of a LoRes screen's
    // palette. nexload.asm writes that pair unconditionally at :269-270,
    // long before the screen block, and loads the screen
    // palette second (:428-438), so the FILE wins.
    {
        LoadedFixture f(NexHeader::SCREEN_LORES, 12288, "ord_palclobber", /*with_palette=*/true);
        if (!f.ok) {
            check("NEXORD-06", "NEX fixture failed to load/apply", false, "load+apply returned false");
        } else {
            const uint16_t got  = f.emu.palette().ula_rgb333(false, 0x18);
            const uint16_t want = pal_expected_rgb333(0x18);
            // 0xE3 is what the NextREG-init block writes to this entry.
            const uint16_t clobber = static_cast<uint16_t>(static_cast<uint16_t>(0xE3) << 1);
            check("NEXORD-06",
                  "ULA palette entry 0x18 holds the LoRes screen's own colour, not the 0xE3 "
                  "the NextREG-init block writes — init runs BEFORE the screen block "
                  "(nexload.asm:269-270 then :428-438)",
                  got == want,
                  fmt("ULA pal[0x18]=0x%03X want 0x%03X%s", got, want,
                      got == clobber ? " (== the NR-init 0xE3 write: ordering regressed)" : ""));
        }
    }

    // NEXORD-07 — control row: a NEX with NO loading screen must not touch
    // the display at all. nexload.asm:424 `ld a,(...LOADSCR):or a:jp z,.skpbmp`
    // jumps clean over the whole block, border write included. This row
    // fails if the display setup is hoisted out of the per-kind blocks.
    {
        LoadedFixture f(0x00, 0, "e2e_noscreen", /*with_palette=*/false);
        if (!f.ok) {
            check("NEXORD-07", "NEX fixture failed to load/apply", false, "load+apply returned false");
        } else {
            const uint8_t ff = f.emu.renderer().ula().get_screen_mode_reg();
            check("NEXORD-07",
                  "a NEX with screen_flags == 0 leaves Timex mode untouched — the whole "
                  "loading-screen block is skipped (nexload.asm:424)",
                  ff == 0x00 && !f.emu.layer2().enabled(),
                  fmt("$FF=0x%02X L2en=%d want 0x00 / 0", ff, f.emu.layer2().enabled() ? 1 : 0));
        }
    }

    // =================================================================
    // NEXVER — the loader-version gate (issue #156).
    //
    // nexload.asm:290-291 packs the header's version string to BCD and
    // refuses only a file from the FUTURE:
    //
    //   ld a,(V_MAJOR):sub '0':and %1111:SWAPNIB:ld b,a
    //   ld a,(V_MINOR):and %1111:or b:ld b,a
    //   ld a,(LoaderVersion):cp b:jp c,loaderUpdate
    //
    // `jp c` fires when LoaderVersion < file version. jnext used to warn
    // and load anyway, which silently mis-parses a newer layout — the
    // exact V1.3 failure mode #156 documents. ped7g ships
    // nexload2/loaderVersion.nex ("V9.9") to test precisely this gate.
    // =================================================================

    set_group("NEXVER");

    check("NEXVER-01",
          "\"V1.2\" packs to BCD 0x12 (nexload.asm:290 major<<4 | minor)",
          nex_version_bcd("V1.2") == 0x12,
          fmt("got 0x%02X want 0x12", nex_version_bcd("V1.2")));

    check("NEXVER-02",
          "\"V9.9\" packs to BCD 0x99 — the value nexload2/loaderVersion.nex carries",
          nex_version_bcd("V9.9") == 0x99,
          fmt("got 0x%02X want 0x99", nex_version_bcd("V9.9")));

    struct VersionCase {
        const char* id;
        const char* tag;
        const char  version[5];
        bool        want_load;
        const char* desc;
    };

    static const VersionCase kVersionCases[] = {
        {"NEXVER-03", "ver_v10", "V1.0", true,
         "V1.0 (older than the loader) loads — nexload.asm refuses only on carry, "
         "i.e. only when the loader is BEHIND the file"},
        {"NEXVER-04", "ver_v12", "V1.2", true,
         "V1.2 (exactly the supported version) loads — `cp` leaves NC on equality"},
        {"NEXVER-05", "ver_v13", "V1.3", true,
         "V1.3 LOADS: issue #162 decodes its three screen kinds and raised "
         "kNexLoaderVersionBcd to 0x13, so the gate no longer refuses it. ped7g's "
         "nexload2/`s p a c e.nex` — a V1.3 file with screen_flags=0x00 and no banks, "
         "briefly refused while the ceiling was 0x12 — loads again. The gate itself is "
         "still pinned by NEXVER-06/07 below; the V1.3 screen kinds have their own "
         "suite in nex_v13_test"},
        {"NEXVER-06", "ver_v99", "V9.9", false,
         "V9.9 is REFUSED — nexload2/loaderVersion.nex, the conformance file for this gate"},
        {"NEXVER-07", "ver_junk", "XXXX", false,
         "a malformed version string packs to a large BCD and is refused, which is the "
         "safe direction (it used to warn and load anyway)"},
    };

    for (const VersionCase& c : kVersionCases) {
        const std::string path =
            (std::filesystem::temp_directory_path() /
             (std::string("jnext_nexver_") + c.tag + "_" +
              std::to_string(::getpid()) + ".nex")).string();
        // Header-only NEX: no screen, no banks, so a well-formed file is
        // exactly 512 bytes and nothing but the version gate can reject it.
        if (!write_nex_fixture(path, 0x00, 0)) {
            check(c.id, c.desc, false, "fixture write failed");
            continue;
        }
        {
            std::fstream f(path, std::ios::binary | std::ios::in | std::ios::out);
            f.seekp(4);
            f.write(c.version, 4);
        }
        NexLoader loader;
        const bool loaded = loader.load(path);
        std::error_code ec;
        std::filesystem::remove(path, ec);
        check(c.id, c.desc, loaded == c.want_load,
              fmt("version \"%s\" (BCD 0x%02X): load()=%d want %d",
                  c.version, nex_version_bcd(c.version), loaded ? 1 : 0, c.want_load ? 1 : 0));
    }

    // =================================================================
    // NEXCORE — the core-version requirement (nexload.asm:308-316).
    //
    // Field-ordered compare: major, then minor, then subminor, refusing
    // only when a field is strictly greater. NexLoader WARNS rather than
    // refuses (nexload.asm:311 `cp 8:jp z,.ok` skips the whole check on
    // an emulator, and jnext's advertised core version is nominal), so
    // these rows pin the comparison itself.
    // =================================================================

    set_group("NEXCORE");

    struct CoreCase {
        const char* id;
        uint8_t     maj, min, sub;
        bool        want_ok;
        const char* desc;
    };

    static const CoreCase kCoreCases[] = {
        {"NEXCORE-01", 3, 2, 3, true,
         "a requirement equal to the advertised core is met (nexload.asm:316 `jr z,.ok`)"},
        {"NEXCORE-02", 15, 15, 255, false,
         "15.15.255 is NOT met — the requirement nexload2/coreVersion.nex carries"},
        {"NEXCORE-03", 3, 3, 0, false,
         "equal major, greater minor is not met (nexload.asm:315, the `.o1` field)"},
        {"NEXCORE-04", 3, 2, 4, false,
         "equal major and minor, greater subminor is not met (nexload.asm:316)"},
        {"NEXCORE-05", 1, 15, 255, true,
         "a LOWER major wins outright even with higher minor/subminor — the compare is "
         "field-ordered, not a tuple sum (nexload.asm:314 `jr .ok`). This is the value "
         "nexload2/empty.nex and preserveNextRegs.nex actually carry"},
        {"NEXCORE-06", 3, 1, 5, true,
         "3.01.05 is met — the value ped7g's bigpic/A_drvHID/test8xN NEX files carry, so "
         "a stricter compare would refuse working corpus files"},
    };

    for (const CoreCase& c : kCoreCases) {
        const bool got = nex_core_version_ok(c.maj, c.min, c.sub);
        check(c.id, c.desc, got == c.want_ok,
              fmt("core %u.%02u.%02u vs advertised %u.%02u.%02u: ok=%d want %d",
                  c.maj, c.min, c.sub, kJnextCoreMajor, kJnextCoreMinor, kJnextCoreSubminor,
                  got ? 1 : 0, c.want_ok ? 1 : 0));
    }

    // NEXCORE-07 — the mirror must not drift. kJnextCore{Major,Minor,
    // Subminor} in nex_loader.h duplicate NR 0x01 / NR 0x0E, whose real
    // home is NextReg::reset() (src/port/nextreg.cpp:226,:293). Read them
    // off a live Emulator so a change in one place fails here rather than
    // silently making the warning lie.
    {
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        emu.init(cfg);
        const uint8_t nr01 = emu.nextreg().read(0x01);
        const uint8_t nr0e = emu.nextreg().read(0x0E);
        const uint8_t want01 =
            static_cast<uint8_t>((kJnextCoreMajor << 4) | (kJnextCoreMinor & 0x0F));
        check("NEXCORE-07",
              "kJnextCore{Major,Minor,Subminor} still match the live NR 0x01 / NR 0x0E "
              "(nex_loader.h mirrors NextReg::reset(); this row is the anti-drift pin)",
              nr01 == want01 && nr0e == kJnextCoreSubminor,
              fmt("NR$01=0x%02X (want 0x%02X) NR$0E=0x%02X (want 0x%02X)",
                  nr01, want01, nr0e, kJnextCoreSubminor));
    }

    // NEXCORE-08/09 (GH #630) — with --experimental-core-30303 the advertised core is 3.03.03,
    // so a 3.03.0 requirement is met; without it the 3.02.03 compare is unchanged.
    {
        const bool met_on  = nex_core_version_ok(3, 3, 3, 3, 3, 3);
        const bool met_off = nex_core_version_ok(3, 3, 0);
        const bool over    = nex_core_version_ok(3, 3, 4, 3, 3, 3);
        check("NEXCORE-08",
              "advertised 3.03.03: 3.03.03 is met, 3.03.04 is not; advertised 3.02.03 still refuses 3.03.00",
              met_on && !met_off && !over,
              fmt("on=%d off=%d over=%d", met_on ? 1 : 0, met_off ? 1 : 0, over ? 1 : 0));
    }
    {
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        cfg.experimental_core_30303 = true;
        emu.init(cfg);
        NexLoader loader;
        loader.set_advertised_core(3, 3, 3);
        const uint8_t nr01 = emu.nextreg().read(0x01);
        const uint8_t nr0e = emu.nextreg().read(0x0E);
        const uint8_t want01 = static_cast<uint8_t>((loader.advertised_core_major() << 4) |
                                                    (loader.advertised_core_minor() & 0x0F));
        check("NEXCORE-09",
              "the 3.03.03 advertised by the loader matches the live NR 0x01 / NR 0x0E with the option on",
              nr01 == want01 && nr0e == loader.advertised_core_subminor(),
              fmt("NR$01=0x%02X (want 0x%02X) NR$0E=0x%02X (want 0x%02X)",
                  nr01, want01, nr0e, loader.advertised_core_subminor()));
    }

    // =================================================================
    // NEXPR — HEADER_DONTRESETNEXTREGS gating (GH #166).
    //
    // nexload.asm:323 -> :422 for <= V1.2; nexload2.asm:781-783 for
    // V1.3. See the block comment above test_preserve_nextregs() for
    // the boundary derivation and why the two loaders disagree about
    // NR 0x07 (GH #166) and about the whole :266-:274 prologue (GH #171).
    // =================================================================

    set_group("NEXPR");
    test_preserve_nextregs();

    // ── GH #164 — header PC = 0 is "load only, do not execute" ────────

    set_group("NEXPC0");

    // NEXPC0-01/02 — reset branch (preserve_regs = 0).
    {
        AppliedFixture f(0x0000, /*preserve_regs=*/0, /*entry_bank=*/3, "reset_pc0");
        const Z80Registers r = f.emu.cpu().get_registers();
        check("NEXPC0-01",
              "PC=0, preserve_regs=0: the entry-state block is skipped — PC and SP "
              "keep their pre-load values and the header SP is NOT applied "
              "(nexload.asm:581 .returnToBasic, :597-600 ld sp,(oldStack))",
              f.ok && r.PC == kSeedPC && r.SP == kSeedSP,
              fmt("apply=%d PC=0x%04X want 0x%04X, SP=0x%04X want 0x%04X",
                  f.ok ? 1 : 0, r.PC, kSeedPC, r.SP, kSeedSP));
    }
    {
        AppliedFixture f(kHdrPC, /*preserve_regs=*/0, /*entry_bank=*/3, "reset_pcnz");
        const Z80Registers r = f.emu.cpu().get_registers();
        check("NEXPC0-02",
              "control: PC!=0, preserve_regs=0 still establishes the entry state and takes "
              "PC/SP from the header (nexload.asm:580 — the non-zero branch; AF=$0044 "
              "and IM 1 as in NEXENT-01/03)",
              f.ok && r.PC == kHdrPC && r.SP == kHdrSP && r.AF == 0x0044 && r.IM == 1,
              fmt("apply=%d PC=0x%04X want 0x%04X, SP=0x%04X want 0x%04X, AF=0x%04X IM=%u",
                  f.ok ? 1 : 0, r.PC, kHdrPC, r.SP, kHdrSP, r.AF, r.IM));
    }

    // NEXPC0-03/04 — preserve branch (preserve_regs != 0).
    {
        AppliedFixture f(0x0000, /*preserve_regs=*/1, /*entry_bank=*/3, "pres_pc0");
        const Z80Registers r = f.emu.cpu().get_registers();
        check("NEXPC0-03",
              "PC=0, preserve_regs=1: PC and SP keep their pre-load values — the "
              "load-only path is taken in the register-preserving branch too "
              "(the oracle's launch decision is not version- or flag-specific)",
              f.ok && r.PC == kSeedPC && r.SP == kSeedSP,
              fmt("apply=%d PC=0x%04X want 0x%04X, SP=0x%04X want 0x%04X",
                  f.ok ? 1 : 0, r.PC, kSeedPC, r.SP, kSeedSP));
    }
    {
        AppliedFixture f(kHdrPC, /*preserve_regs=*/1, /*entry_bank=*/3, "pres_pcnz");
        const Z80Registers r = f.emu.cpu().get_registers();
        check("NEXPC0-04",
              "control: PC!=0, preserve_regs=1 takes PC/SP from the header; BC is not "
              "apply()'s to set (Emulator::load_nex places it)",
              f.ok && r.PC == kHdrPC && r.SP == kHdrSP && r.BC == kSeedBC,
              fmt("apply=%d PC=0x%04X want 0x%04X, SP=0x%04X want 0x%04X, BC=0x%04X want 0x%04X",
                  f.ok ? 1 : 0, r.PC, kHdrPC, r.SP, kHdrSP, r.BC, kSeedBC));
    }

    // NEXPC0-05/06 — entry_bank mapping, reversed by .returnToBasicTidy.
    {
        AppliedFixture f(0x0000, /*preserve_regs=*/0, /*entry_bank=*/3, "eb_pc0");
        const uint8_t p6 = f.emu.mmu().get_page(6);
        const uint8_t p7 = f.emu.mmu().get_page(7);
        check("NEXPC0-05",
              "PC=0: entry_bank is NOT mapped to MMU slots 6/7 — $C000 keeps the "
              "mapping the load found, because .returnToBasicTidy remaps it from "
              "BANKM (nexload.asm:602-604; nexload2.asm:529-535)",
              f.ok && p6 == kSeedP6 && p7 == kSeedP7,
              fmt("apply=%d slot6=%u want %u, slot7=%u want %u",
                  f.ok ? 1 : 0, p6, kSeedP6, p7, kSeedP7));
    }
    {
        AppliedFixture f(kHdrPC, /*preserve_regs=*/0, /*entry_bank=*/3, "eb_pcnz");
        const uint8_t p6 = f.emu.mmu().get_page(6);
        const uint8_t p7 = f.emu.mmu().get_page(7);
        check("NEXPC0-06",
              "control: PC!=0 maps entry_bank 3 to MMU slots 6/7 (pages 6,7) — "
              "nexload.asm:555-558 .entryBankSMC",
              f.ok && p6 == 6 && p7 == 7,
              fmt("apply=%d slot6=%u want 6, slot7=%u want 7", f.ok ? 1 : 0, p6, p7));
    }

    // NEXPC0-07/08/09 — end-to-end through Emulator::load_nex(), which is
    // the real `--load` path (reset, then apply). These are the rows that
    // matter: the ped7g fixture tmNoStart.nex is byte-identical to
    // tmNoPic.nex except for this header field, and it loads bank 2
    // expecting it to survive. Before the fix, entering at $0000 ran the
    // ROM reset sequence and 16330 of those 16384 bytes were gone within
    // five frames (measured on the real binary via --delayed-snapshot).
    {
        constexpr int    FRAMES = 10;
        constexpr size_t BANK   = 16384;
        const std::string path = fixture_path("e2e_pc0");

        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        Emulator emu;
        const bool built = write_nex_bank_fixture(path, 0x0000, kHdrSP, 0, 0, 2, {});
        const bool ok    = built && emu.init(cfg) && emu.load_nex(path);

        const Z80Registers before = emu.cpu().get_registers();
        for (int i = 0; i < FRAMES; ++i) emu.run_frame();
        const Z80Registers after = emu.cpu().get_registers();

        size_t bad = BANK; uint8_t got = 0, want = 0;
        bool survived = ok;
        for (size_t i = 0; i < BANK && survived; ++i) {
            const uint8_t g = read_page(emu.mmu(), static_cast<uint8_t>(4 + i / 0x2000),
                                        i % 0x2000);
            const uint8_t w = payload_byte(i);
            if (g != w) { survived = false; bad = i; got = g; want = w; }
        }
        check("NEXPC0-07",
              "end-to-end: a PC=0 NEX's bank 2 is byte-identical after 10 frames — "
              "nothing the file did not ask for ran over it (GH #164, tmNoStart.nex)",
              survived,
              fmt("load=%d bank2[0x%04zX]=0x%02X want 0x%02X", ok ? 1 : 0, bad, got, want));

        check("NEXPC0-08",
              "end-to-end: no instruction is fetched over those 10 frames — R and PC "
              "are unchanged, so the CPU is parked and not merely pointed elsewhere",
              ok && after.R == before.R && after.PC == before.PC,
              fmt("load=%d R %02X->%02X, PC %04X->%04X",
                  ok ? 1 : 0, before.R, after.R, before.PC, after.PC));

        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
    {
        // Control for NEXPC0-08: the identical harness with a non-zero PC
        // MUST see the CPU run, otherwise "R unchanged" would prove
        // nothing. Bank 2 sits at $8000-$BFFF in the reset mapping, so a
        // `JR $` planted at its start executes forever at PC=$8000: R
        // advances, PC does not, and nothing is written.
        constexpr int FRAMES = 10;
        const std::string path = fixture_path("e2e_pcnz");

        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        Emulator emu;
        const bool built = write_nex_bank_fixture(path, kHdrPC, kHdrSP, 0, 0, 2,
                                                  {0x18, 0xFE});  // JR $
        const bool ok    = built && emu.init(cfg) && emu.load_nex(path);

        const Z80Registers before = emu.cpu().get_registers();
        for (int i = 0; i < FRAMES; ++i) emu.run_frame();
        const Z80Registers after = emu.cpu().get_registers();

        check("NEXPC0-09",
              "control: the same harness with PC=$8000 DOES execute — R advances "
              "while PC stays on the planted JR $, proving NEXPC0-08's probe is live",
              ok && after.R != before.R && before.PC == kHdrPC && after.PC == kHdrPC,
              fmt("load=%d R %02X->%02X, PC %04X->%04X (want PC pinned at %04X)",
                  ok ? 1 : 0, before.R, after.R, before.PC, after.PC, kHdrPC));

        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    // NEXPC0-10 — the parked state is machine state, so it must travel with
    // a snapshot. Without it a rewind silently un-parks a load-only NEX and
    // the CPU starts running at the reset vector mid-session — the very
    // thing GH #164 is about, reintroduced through the back door.
    {
        constexpr int    FRAMES = 10;
        constexpr size_t BANK   = 16384;
        const std::string path = fixture_path("state_pc0");

        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        Emulator emu;
        const bool built = write_nex_bank_fixture(path, 0x0000, kHdrSP, 0, 0, 2, {});
        const bool ok    = built && emu.init(cfg) && emu.load_nex(path);

        StateWriter measure;
        emu.save_state(measure);
        std::vector<uint8_t> buf(measure.position());
        StateWriter w(buf.data(), buf.size());
        emu.save_state(w);

        // Un-park by hand, then restore: only a serialised flag can put it back.
        emu.set_cpu_parked(false);
        StateReader r(buf.data(), buf.size());
        const bool restored = emu.load_state(r);

        const Z80Registers before = emu.cpu().get_registers();
        for (int i = 0; i < FRAMES; ++i) emu.run_frame();
        const Z80Registers after = emu.cpu().get_registers();

        size_t bad = BANK; uint8_t got = 0, want = 0;
        bool survived = ok && restored;
        for (size_t i = 0; i < BANK && survived; ++i) {
            const uint8_t g = read_page(emu.mmu(), static_cast<uint8_t>(4 + i / 0x2000),
                                        i % 0x2000);
            const uint8_t w2 = payload_byte(i);
            if (g != w2) { survived = false; bad = i; got = g; want = w2; }
        }
        check("NEXPC0-10",
              "the parked state survives a save_state/load_state round trip — after "
              "restore the CPU still executes nothing and bank 2 is still intact, so "
              "a rewind cannot un-park a load-only NEX",
              survived && after.R == before.R && after.PC == before.PC,
              fmt("load=%d restore=%d R %02X->%02X PC %04X->%04X bank2[0x%04zX]=0x%02X want 0x%02X",
                  ok ? 1 : 0, restored ? 1 : 0, before.R, after.R, before.PC, after.PC,
                  bad, got, want));

        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    // NEXPC0-11 — a park must not be permanent from the user's side. The
    // machine is deliberately left with nothing running, so the ONLY way
    // out is a reset; if that did not clear the flag, loading a PC=0 NEX
    // would wedge jnext until the user quit it. Both user resets are driven
    // through their production paths (GH #239): the HARD reset (Reset button,
    // F1) is the frontend cold boot, which reconstructs the Emulator; the
    // SOFT reset (F4, NR 0x02 bit 0) re-runs init(), which clears the flag.
    {
        constexpr int FRAMES = 10;
        const std::string path = fixture_path("reset_pc0");

        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        Emulator emu;
        const bool built = write_nex_bank_fixture(path, 0x0000, kHdrSP, 0, 0, 2, {});
        const bool ok    = built && emu.init(cfg) && emu.load_nex(path);
        const bool parked_after_load = emu.cpu_parked();

        emulator_frontend_cold_boot(emu, emu.config(), std::string(), ColdBootHooks{});
        const bool parked_after_hard = emu.cpu_parked();
        Z80Registers before = emu.cpu().get_registers();
        for (int i = 0; i < FRAMES; ++i) emu.run_frame();
        const bool ran_after_hard = emu.cpu().get_registers().R != before.R;

        const bool reloaded = emu.load_nex(path);
        const bool parked_after_reload = emu.cpu_parked();
        emu.soft_reset();
        const bool parked_after_soft = emu.cpu_parked();
        before = emu.cpu().get_registers();
        for (int i = 0; i < FRAMES; ++i) emu.run_frame();
        const bool ran_after_soft = emu.cpu().get_registers().R != before.R;

        check("NEXPC0-11",
              "either reset un-parks the machine — the CPU runs again afterwards, so "
              "a load-only NEX cannot wedge jnext (hard reset: the frontend cold "
              "boot; soft reset: init() clears the flag)",
              ok && parked_after_load && !parked_after_hard && ran_after_hard &&
                  reloaded && parked_after_reload && !parked_after_soft && ran_after_soft,
              fmt("load=%d parked_after_load=%d parked_after_hard=%d ran=%d | "
                  "reload=%d parked=%d parked_after_soft=%d ran=%d",
                  ok ? 1 : 0, parked_after_load ? 1 : 0, parked_after_hard ? 1 : 0,
                  ran_after_hard ? 1 : 0, reloaded ? 1 : 0, parked_after_reload ? 1 : 0,
                  parked_after_soft ? 1 : 0, ran_after_soft ? 1 : 0));

        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    // LOADER-REINIT-NEX — load_nex() returns a RUNNING machine to power-on
    // state before applying the file ("regardless of whether the emulator was
    // already running or freshly started", Emulator::load_nex), with an
    // in-place init(config_) (GH #239: it used to call the in-place
    // Emulator::reset(), since removed). Every other NEX row loads into a
    // freshly initialised machine, where that is a no-op, so deleting it left
    // the suite green. The fixture carries bank 2 only; bank 30 (physical
    // pages 60/61) is dirtied first and can read back zero only if the load
    // re-initialised (init() zero-fills RAM).
    // Mutation-tested: deleting load_nex()'s init(config_) turns it red.
    // Siblings for load_sna/load_szx/load_z80 live in mmu_integration_test.
    {
        const std::string path = fixture_path("reinit");
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        Emulator emu;
        const bool built = write_nex_bank_fixture(path, 0x8000, kHdrSP, 0, 0, 2, {});
        const bool up    = emu.init(cfg);
        for (int i = 0; i < 3; ++i) emu.run_frame();          // a running machine
        int dirt_before = 0, dirt_after = 0;
        for (uint16_t pg = 60; pg < 62; ++pg) {
            std::fill(emu.ram().page_ptr(pg), emu.ram().page_ptr(pg) + 8192, 0xC3);
            for (int i = 0; i < 8192; ++i) dirt_before += emu.ram().page_ptr(pg)[i] != 0;
        }
        const bool loaded = built && up && emu.load_nex(path);
        for (uint16_t pg = 60; pg < 62; ++pg)
            for (int i = 0; i < 8192; ++i) dirt_after += emu.ram().page_ptr(pg)[i] != 0;
        check("LOADER-REINIT-NEX",
              "load_nex() re-initialises a running machine before applying the "
              "file: RAM the .nex does not carry reads back zero",
              loaded && dirt_before == 16384 && dirt_after == 0,
              fmt("loaded=%d bank-30 non-zero bytes before=%d after=%d (want 16384, 0)",
                  loaded ? 1 : 0, dirt_before, dirt_after));
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    // ── NEXPC0-12..16 — a park must never become a silent hang ───────
    //
    // The park stops instruction fetch indefinitely, so every entry point
    // that hands the machine content it is expected to EXECUTE has to
    // resume it (Emulator::resume_from_park), or it would succeed, report
    // success, and then do nothing forever with no error and no
    // indication. That is strictly worse than the wrong-but-visible cold
    // boot this whole change replaces, so it is a hard requirement, not a
    // nicety. It was a REGRESSION: before GH #164 a PC=0 NEX fell through
    // to a running (if corrupting) ROM boot, so a tape did eventually
    // load.
    //
    // Each row is its own call site and each can be deleted
    // independently, so each gets its own row. Every one parks via a REAL
    // PC=0 NEX through the real `--load` path, then asserts the CPU
    // actually advanced afterwards — R (incremented on every M1) is the
    // probe, and NEXPC0-09 above already proved that probe is live.
    {
        struct ResumeCase {
            const char* id;
            const char* what;
            const char* desc;
        };

        // Park a real machine on a load-only NEX; returns false if setup failed.
        auto park = [&](Emulator& emu, const std::string& nex_path) -> bool {
            EmulatorConfig cfg;
            cfg.type = MachineType::ZXN_ISSUE2;
            cfg.rewind_buffer_frames = 0;
            return write_nex_bank_fixture(nex_path, 0x0000, kHdrSP, 0, 0, 2, {}) &&
                   emu.init(cfg) && emu.load_nex(nex_path) && emu.cpu_parked();
        };

        auto run_and_check = [&](const ResumeCase& c, bool setup_ok, Emulator& emu,
                                 const Z80Registers& before, int frames) {
            for (int i = 0; i < frames; ++i) emu.run_frame();
            const Z80Registers after = emu.cpu().get_registers();
            check(c.id, c.desc,
                  setup_ok && !emu.cpu_parked() && after.R != before.R,
                  fmt("setup=%d still_parked=%d R %02X->%02X PC %04X->%04X",
                      setup_ok ? 1 : 0, emu.cpu_parked() ? 1 : 0,
                      before.R, after.R, before.PC, after.PC));
        };

        {   // NEXPC0-12 — TAP. The one the reviewer proved: reachable from
            // Tape > Open with nothing in between (gui/main_window.cpp).
            const std::string nex = fixture_path("resume_tap");
            const std::string tap = tape_fixture_path("resume", "tap");
            Emulator emu;
            bool ok = park(emu, nex) && write_tap_fixture(tap) && emu.load_tap(tap, true);
            const Z80Registers before = emu.cpu().get_registers();
            run_and_check({"NEXPC0-12", "TAP",
                           "attaching a TAP to a parked machine resumes it — neither the ROM "
                           "LD-BYTES trap nor the phantom typist can fire while the CPU is "
                           "parked, so the tape would otherwise never load (GH #164)"},
                          ok, emu, before, 500);
            std::error_code ec;
            std::filesystem::remove(nex, ec);
            std::filesystem::remove(tap, ec);
        }
        {   // NEXPC0-13 — TZX, same GUI menu, same mechanisms.
            const std::string nex = fixture_path("resume_tzx");
            const std::string tzx = tape_fixture_path("resume", "tzx");
            Emulator emu;
            bool ok = park(emu, nex) && write_tzx_fixture(tzx) && emu.load_tzx(tzx, true);
            const Z80Registers before = emu.cpu().get_registers();
            run_and_check({"NEXPC0-13", "TZX",
                           "attaching a TZX to a parked machine resumes it (GH #164)"},
                          ok, emu, before, 300);
            std::error_code ec;
            std::filesystem::remove(nex, ec);
            std::filesystem::remove(tzx, ec);
        }
        {   // NEXPC0-14 — WAV: always real-time, so it depends on the guest
            // running even more directly than the fast-load formats.
            const std::string nex = fixture_path("resume_wav");
            const std::string wav = tape_fixture_path("resume", "wav");
            Emulator emu;
            bool ok = park(emu, nex) && write_wav_fixture(wav) && emu.load_wav(wav);
            const Z80Registers before = emu.cpu().get_registers();
            run_and_check({"NEXPC0-14", "WAV",
                           "attaching a WAV to a parked machine resumes it (GH #164)"},
                          ok, emu, before, 300);
            std::error_code ec;
            std::filesystem::remove(nex, ec);
            std::filesystem::remove(wav, ec);
        }
        {   // NEXPC0-15 — inject_binary. NOT reported by review; found by
            // asking the same "what assumes the CPU advances" question of
            // every entry point. `--inject` names an entry address and sets
            // PC to it, so a parked CPU would sit at that address forever.
            const std::string nex = fixture_path("resume_inject");
            const std::string bin =
                (std::filesystem::temp_directory_path() /
                 ("jnext_nexpc0_resume_" + std::to_string(::getpid()) + ".bin")).string();
            Emulator emu;
            bool ok = park(emu, nex);
            if (ok) {
                std::ofstream o(bin, std::ios::binary | std::ios::trunc);
                const char code[2] = {0x18, static_cast<char>(0xFE)};   // JR $
                o.write(code, 2);
                ok = static_cast<bool>(o);
            }
            if (ok) ok = emu.inject_binary(bin, 0x9000, 0x9000);
            const Z80Registers before = emu.cpu().get_registers();
            run_and_check({"NEXPC0-15", "inject",
                           "--inject on a parked machine resumes it — it names an entry point "
                           "and sets PC to it, which a parked CPU would never reach (GH #164)"},
                          ok, emu, before, 100);
            std::error_code ec;
            std::filesystem::remove(nex, ec);
            std::filesystem::remove(bin, ec);
        }
        {   // NEXPC0-16 — the debugger's Step. Also not reported by review.
            // execute_single_instruction() delegates to the SAME shared body
            // run_frame() uses, which honours the park, so every Step was a
            // silent no-op and the debugger looked broken rather than the
            // machine looking parked. No "Parked" affordance exists yet.
            const std::string nex = fixture_path("resume_step");
            Emulator emu;
            const bool ok = park(emu, nex);
            const Z80Registers before = emu.cpu().get_registers();
            for (int i = 0; i < 5; ++i) emu.execute_single_instruction();
            const Z80Registers after = emu.cpu().get_registers();
            check("NEXPC0-16",
                  "a debugger single-step on a parked machine resumes it and actually "
                  "executes — the most explicit possible request to advance the CPU must "
                  "not be a silent no-op (GH #164)",
                  ok && !emu.cpu_parked() && after.R != before.R,
                  fmt("setup=%d still_parked=%d R %02X->%02X PC %04X->%04X",
                      ok ? 1 : 0, emu.cpu_parked() ? 1 : 0,
                      before.R, after.R, before.PC, after.PC));
            std::error_code ec;
            std::filesystem::remove(nex, ec);
        }
        {   // NEXPC0-18 — RZX playback with NO embedded snapshot. The sixth
            // and last resume call site, and the one this suite missed on
            // the first pass: five rows for six sites, caught by counting
            // rather than by any test failing. Nothing else covers it —
            // none of rzx-playback-func / rzx-record-func /
            // cold-boot-load-rzx-func combines RZX with a parked machine,
            // so disabling this call site alone left the suite fully green.
            //
            // The snapshot-bearing path needs no resume: it routes through
            // load_sna/load_szx, which reset and un-park by themselves.
            // Only a snapshot-less recording drives the CURRENT machine,
            // which is exactly what a parked one would refuse to be.
            const std::string nex = fixture_path("resume_rzx");
            const std::string rzx = tape_fixture_path("resume", "rzx");
            Emulator emu;
            bool ok = park(emu, nex) && write_rzx_fixture(rzx, 400) && emu.load_rzx(rzx);
            const Z80Registers before = emu.cpu().get_registers();
            run_and_check({"NEXPC0-18", "RZX",
                           "starting RZX playback with no embedded snapshot on a parked "
                           "machine resumes it — playback drives the CURRENT machine, so a "
                           "parked one would replay nothing forever (GH #164)"},
                          ok, emu, before, 50);
            std::error_code ec;
            std::filesystem::remove(nex, ec);
            std::filesystem::remove(rzx, ec);
        }
    }

    // NEXPC0-17 — the G156 boot hold is not armed for a load-only file.
    // The park pre-empts it permanently, so arming it would leave a
    // countdown ticking towards an entry that never happens.
    {
        const std::string parked_path  = fixture_path("hold_pc0");
        const std::string running_path = fixture_path("hold_pcnz");
        constexpr uint8_t START_DELAY = 40;

        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;

        Emulator parked;
        const bool p_ok =
            write_nex_bank_fixture(parked_path, 0x0000, kHdrSP, 0, 0, 2, {}, START_DELAY) &&
            parked.init(cfg) && parked.load_nex(parked_path);
        const uint32_t parked_hold = parked.boot_hold_frames_remaining();

        Emulator running;
        const bool r_ok =
            write_nex_bank_fixture(running_path, kHdrPC, kHdrSP, 0, 0, 2,
                                   {0x18, 0xFE}, START_DELAY) &&
            running.init(cfg) && running.load_nex(running_path);
        const uint32_t running_hold = running.boot_hold_frames_remaining();

        check("NEXPC0-17",
              "start_delay does NOT arm the G156 boot hold for a load-only file (the park "
              "pre-empts it permanently), while the identical file with a non-zero PC "
              "still arms it — the control proves the fixture really carries a delay",
              p_ok && r_ok && parked_hold == 0 && running_hold == START_DELAY,
              fmt("load pc0=%d pcnz=%d; hold parked=%u want 0, running=%u want %u",
                  p_ok ? 1 : 0, r_ok ? 1 : 0, parked_hold, running_hold,
                  static_cast<unsigned>(START_DELAY)));

        std::error_code ec;
        std::filesystem::remove(parked_path, ec);
        std::filesystem::remove(running_path, ec);
    }

    // GH #573 — classic Layer 2 screen destination.
    set_group("NEXL2");
    test_l2_screen_banks();

    // The register state at entry.
    set_group("NEXENT");
    test_entry_state();

    // Read-modify-write NextREGs, per loader.
    set_group("NEXNR");
    test_loader_nextregs();

    // GH #234 — the MMU map both loaders establish before entry.
    test_loader_mmu();

    // GH #228 — the experimental-V1.3 entry-point gate.
    test_v13_gate();
    test_nex_magic();

    // GH #454 - what apply() clears in bank 5, and the border.
    test_bank5_clear();

    // NexLoader::entry_state(): the one source of the entry state.
    set_group("NEXB-ENTRY");
    test_entry_source();

    // GH #519 - bank_data().
    set_group("NEXB");
    test_bank_data();

    std::printf("\nTotal: %4d  Passed: %4d  Failed: %4d  Skipped:    0\n",
                g_total, g_pass, g_fail);
    return g_fail > 0 ? 1 : 0;
}
