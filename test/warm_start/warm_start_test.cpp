// Warm-start tests (GH #234, the structural fix for GH #72).
//
// Two halves, both offline:
//
//   WSC-*  the on-disk cache — where it lives, what it stores, and the four
//          keys that invalidate it. The cache-key rows are the point of the
//          suite: a stale recording silently served to the wrong machine is
//          the worst failure this mechanism can have, because the machine it
//          produces LOOKS booted. Every one of the four keys therefore gets a
//          row in the refusing direction, not just the accepting one.
//
//   WSR-*  the residency criterion and the three ways the entry point can
//          decline. A SUCCESSFUL recording needs an SD image with firmware on
//          it, so record -> cache -> restore end to end is the
//          `warm-start-func` regression row; every FAILING path is reachable
//          here, including the one that really boots (WSR-RES-07, against a
//          card with no firmware on it).
//
//          `ensure_warm_start_state()` returns a bare bool and gives the same
//          `false` from all three guards, so the rows read the LOG to say
//          which one spoke — a ringbuffer sink on the emulator logger, the
//          same mechanism log_gate_test and log_test already use. Without it
//          the three rows pass for whichever guard happens to catch the
//          fixture, which is the illusory-discrimination bug WSR-RES-01 and
//          WSC-INV-02 each had.
//
// Row index:
//   WSC-PATH-01   cache_dir() is <config-dir>/warm-start, from $JNEXT_CONFIG_DIR
//   WSC-PATH-02   unset/empty override falls back to $HOME/.jnext/warm-start
//   WSC-PATH-03   cache_path() is per machine type (no two share a file)
//   WSC-RT-01     store() then load() round-trips the exact bytes
//   WSC-RT-02     store() creates the cache directory when it does not exist
//   WSC-RT-03     store() leaves no .tmp file behind
//   WSC-RT-04     a second store() replaces in place — one file per machine
//   WSC-HDR-01    file length is kHeaderBytes + the STORED (compressed) length
//   WSC-HDR-02    the SD image's size and mtime sit at their documented offsets
//   WSC-HDR-03    the recording-procedure version sits at offset 72 (GH #481)
//   WSC-Z-01      the stored payload is DEFLATED, and its length is the header's
//   WSC-Z-02      a corrupted compressed payload is REFUSED as an inflate failure
//   WSC-Z-03      a payload that inflates SHORT of its declared length is REFUSED
//   WSC-Z-04      a previous-generation (JNEXTWS1) file is REFUSED at the magic
//   WSC-Z-05      a header declaring an empty compressed payload is REFUSED
//   WSC-Z-06      an over-long stored length is REFUSED before it sizes a read
//   WSC-INV-01    a different SD image mtime is REFUSED
//   WSC-INV-02    a different machine type is REFUSED
//   WSC-INV-03    a bumped state-format version is REFUSED
//   WSC-INV-04    a different state-stream length is REFUSED
//   WSC-INV-05    a truncated payload is REFUSED
//   WSC-INV-06    a wrong magic is REFUSED
//   WSC-INV-07    a missing file is REFUSED
//   WSC-INV-08    a file shorter than the header is REFUSED
//   WSC-INV-09    a refused load leaves the caller's buffer untouched
//   WSC-INV-10    all thirteen refusal branches state a DISTINCT reason
//   WSC-INV-12    a different recording-procedure version is REFUSED (GH #481)
//   WSC-INV-13    a pre-#481 file (version 0 at offset 72) is REFUSED, so an old
//                 cache is re-recorded rather than served
//   WSC-STORE-01  store() refuses a header that disagrees with its payload
//   WSR-CTX-01..08  the capture criterion (GH #481): the real-chain statement
//                 context is accepted, and each of its six questions refuses
//                 alone, naming itself (C1 K and S, C2, C3, C4, C5, C6)
//   WSR-RDY-06..16, 18..23  every clause of the recipe's tests pinned by a calm screen
//                 that meets all the other clauses (SP, SPACE, re-send, menu,
//                 Command Line, statement)
//   WSR-RDY-01..05, 17  the recipe drives on the machine's state: a slow welcome, 60 Hz,
//                 a disabled welcome, a machine that never arrives, a custom menu
//   WSR-CMT-01..09  the recipe waits (to frame 800) for the firmware's machine-type commit
//                 before it looks at the machine: a loading machine gets no checkpoint and no
//                 key, the give-up is counted from the checkpoint, 60 Hz, the boundary
//   WSR-RCP-01..04  the recording recipe tick (GH #481): SPACE only over a
//                 resident welcome program, the schedule in emulated time, and
//                 the exact key sequence typed
//   WSR-RES-01    a non-Next machine is refused, naming the machine
//   WSR-RES-02    a Next that never booted is refused although the two
//                 FIRMWARE-LESS checks pass — the case with no symptom
//   WSR-RES-03    ensure_warm_start_state() declines on a non-Next BY THE
//                 MACHINE-TYPE GUARD (log-tapped; the bool cannot say)
//   WSR-RES-04    …declines with no SD image BY THE NO-SD GUARD
//   WSR-RES-05    …and through that SAME guard on every call
//   WSR-RES-06    checks 1 and 2 DID pass on that machine — asserted
//                 directly, not inferred from the refusal message
//   WSR-RES-07    a firmware-less CARD declines after a real boot,
//                 named as such, and caches nothing
//   WSR-RES-10    …and it is refused by the residency check at frame 400, not
//                 after the whole recipe by the capture criterion (GH #481)
//   WSR-RES-08    that verdict is latched per image — no second boot
//   WSR-RES-09    …and the non-Next decline is at DEBUG severity, not warn
//                 or error: it is not a refusal, and it is on every legacy
//                 run. The severity is pinned, not just the text
//   WSR-LATCH-01  …but the fallback is still ANNOUNCED, once, on the load
//                 that inherits the verdict and not on the one that took it
//   WSR-LATCH-02  …and on every later load
//   WSR-DEF-01    a .nex load takes the warm-start path WITH NO FLAG — the
//                 feature is the behaviour, not an option
//   WSR-SWAP-01   a live SD-card change (GH #93) drops the recorded machine:
//                 it was booted off the card that just left
//   WSR-SWAP-02   …and lifts the per-image failure latch, so the card now in
//                 the slot is asked again rather than refused unasked
//   WSR-ROM3-01   the warm-start handover pages ROM 3 AND tells the DivMMC
//                 (GH #301): its ROM 3 feeder follows the MMU, not the
//                 recording
//   WSR-ROM3-02   …so the program's RST $08 automaps at $0008 through the
//                 ROM3-only entry point NextZXOS leaves (NR 0xB9 = 0)

#include "core/emulator.h"
#include "core/emulator_config.h"
#include "core/log.h"
#include "core/warm_start_cache.h"
#include "core/sha256.h"
#include "peripheral/sd_card.h"
#include "peripheral/sd_write_journal.h"
#include "core/saveable.h"

#include <spdlog/sinks/ringbuffer_sink.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <fstream>
#include <set>
#include <string>
#include <vector>

#include <unistd.h>   // getpid()
#include "../row_id.h"
#include "../test_portable.h"

namespace {

int g_pass = 0, g_fail = 0, g_total = 0;

void check(const char* id, const char* desc, bool cond,
           const std::string& detail = {}) {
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

/// A ring sink hung off one logger for the life of a scope, with the logger's
/// level restored on the way out. Same mechanism as log_gate_test / log_test,
/// which is the point: it is what lets the WSR-RES-03/04/05 rows name WHICH
/// guard declined, where the bare `bool` that `ensure_warm_start_state()`
/// returns cannot. Each guard already logs a distinct line before returning.
struct LogTap {
    std::shared_ptr<spdlog::logger>                    log;
    std::shared_ptr<spdlog::sinks::ringbuffer_sink_mt> ring;
    spdlog::level::level_enum                          saved;

    explicit LogTap(std::shared_ptr<spdlog::logger> l)
        : log(std::move(l)),
          ring(std::make_shared<spdlog::sinks::ringbuffer_sink_mt>(256)),
          saved(log->level()) {
        log->sinks().push_back(ring);
        // The tap must see EVERY level, not the ones a default logger happens
        // to pass. The machine-type decline is `debug` on purpose (it is not a
        // refusal of anything the user asked for — GH #234 by-default), so a
        // tap left at `info` would read zero of those lines and WSR-RES-03
        // would fail for a reason that has nothing to do with the guard.
        log->set_level(spdlog::level::trace);
    }
    ~LogTap() { log->set_level(saved); log->sinks().pop_back(); }

    int count(const char* needle) const {
        int n = 0;
        for (const auto& line : ring->last_formatted())
            if (line.find(needle) != std::string::npos) ++n;
        return n;
    }

    /// As count(), but only messages logged AT `lvl`.
    ///
    /// Reads `last_raw()` rather than the rendered text: the level arrives as
    /// the enum spdlog was called with, not as a `[debug]` substring that a
    /// pattern change could rename or a payload could counterfeit. That is
    /// what lets WSR-RES-09 pin a SEVERITY — the text of a line is pinned by
    /// several rows already, and none of them would notice it being promoted
    /// to `warn`.
    int count_at(spdlog::level::level_enum lvl, const char* needle) const {
        int n = 0;
        for (const auto& msg : ring->last_raw()) {
            if (msg.level != lvl) continue;
            const std::string payload(msg.payload.data(), msg.payload.size());
            if (payload.find(needle) != std::string::npos) ++n;
        }
        return n;
    }
};

// The line each decline emits, one per guard. They must stay DISTINCT — that
// is what the rows below lean on, and WSR-RES-08 asserts it rather than
// trusting it.
constexpr const char* kWhyMachineType = "only the Next boots firmware";
constexpr const char* kWhyNoSdImage   = "no SD image is mounted";
constexpr const char* kWhyNotRecorded = "Not recording";
// GH #234 by-default: the per-image failure verdict is latched, but the
// SENTENCE is not. Every load that silently gets the synthetic machine is a
// load whose result the user cannot explain, and there is no longer a flag on
// the command line to remind them a warm start was even attempted.
constexpr const char* kWhyLatched     = "already refused earlier in this session";

/// Formatted failure detail. NOT called `fmt`: including a spdlog sink
/// brings the `fmt` namespace into scope and a local `fmt()` is then
/// ambiguous — the collision log_gate_test's own header comment records.
std::string det(const char* f, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(buf, sizeof(buf), f, ap);
    va_end(ap);
    return buf;
}

std::string g_dir;
int g_persist_calls = 0;

/// Every refusal `warm_start::load()` produces anywhere in this suite, in the
/// order it was produced. WSC-INV-10 asserts they are all distinct: the
/// cache's whole recovery story is that a refusal tells the user WHICH key
/// moved, and two branches sharing a sentence is that story quietly failing.
/// File-scope because the refusal rows live in two different scopes (the
/// compression rows refuse before the identity rows do) and a ledger that saw
/// only one of them would under-state the denominator.
std::vector<std::string> g_refusals;

void set_config_dir(const std::string& d) {
    jtp::set_env("JNEXT_CONFIG_DIR", d.c_str());
}

// The SD-image key the cache stores is (size, mtime) (GH #396). Rows that
// only need "a key" vary the mtime with a letter; the size is fixed.
constexpr uint64_t kFakeSdBytes = 1073741824ull;
int64_t mt(char fill) { return static_cast<int64_t>(fill); }

/// The smallest NEX `NexLoader::load()` accepts: a 512-byte header declaring
/// one 16 KB bank, plus that bank. Enough to reach Emulator::load_nex() ->
/// init_for_load_from_file(), which is the seam WSR-DEF-01 is about. Modelled
/// on nex_loader_test's own fixture writer; kept local because what this row
/// needs is a file that LOADS, not one that renders anything.
bool write_min_nex(const std::string& path,
                   const std::vector<uint8_t>& code = {}) {
    constexpr size_t kBank = 16384;
    std::vector<uint8_t> file(512 + kBank, 0x00);
    // `code` lands at the start of bank 2, i.e. at the entry point $8000.
    std::copy(code.begin(), code.end(), file.begin() + 512);
    std::memcpy(file.data() + 0, "Next", 4);
    std::memcpy(file.data() + 4, "V1.2", 4);
    file[8]  = 0;      // ram_required: 768 KB
    file[9]  = 1;      // num_banks
    file[10] = 0;      // screen_flags: no loading screen
    file[11] = 7;      // border
    file[12] = 0x00; file[13] = 0xFF;   // SP
    file[14] = 0x00; file[15] = 0x80;   // PC
    file[18 + 2] = 1;  // bank 2 present
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(reinterpret_cast<const char*>(file.data()),
            static_cast<std::streamsize>(file.size()));
    return static_cast<bool>(f);
}

std::vector<uint8_t> payload(size_t n, uint8_t seed) {
    std::vector<uint8_t> v(n);
    for (size_t i = 0; i < n; ++i) v[i] = static_cast<uint8_t>(seed + i * 7);
    return v;
}

warm_start::Identity make_id(int64_t sd_mtime, uint8_t mtype, size_t bytes) {
    warm_start::Identity id;
    id.sd_image_bytes  = kFakeSdBytes;
    id.sd_image_mtime  = sd_mtime;
    id.machine_type    = mtype;
    id.format_version  = warm_start::kFormatVersion;
    id.plain_bytes     = bytes;
    return id;
}

/// The key `Emulator::ensure_warm_start_state` computes for a card: the
/// image's size and its raw `file_clock` mtime ticks.
warm_start::Identity make_card_id(const std::string& card, uint8_t mtype, size_t bytes) {
    std::error_code e;
    auto id = make_id(0, mtype, bytes);
    id.sd_image_bytes = std::filesystem::file_size(card, e);
    id.sd_image_mtime = static_cast<int64_t>(
        std::filesystem::last_write_time(card, e).time_since_epoch().count());
    return id;
}

std::vector<uint8_t> read_file(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)),
                                std::istreambuf_iterator<char>());
}

/// Little-endian u64 straight out of a header image. Written here rather than
/// exported from warm_start_cache.cpp on purpose: a row that decoded the file
/// with the writer's own helper would agree with it by construction, which is
/// no assertion at all about the byte order on disk.
uint64_t le64(const std::vector<uint8_t>& buf, size_t off) {
    if (off + 8 > buf.size()) return 0;
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | buf[off + static_cast<size_t>(i)];
    return v;
}

/// Overwrite `n` bytes at `off` of a file in place.
void poke(const std::string& p, size_t off, const uint8_t* data, size_t n) {
    std::fstream f(p, std::ios::binary | std::ios::in | std::ios::out);
    f.seekp(static_cast<std::streamoff>(off));
    f.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(n));
}
void poke_u64(const std::string& p, size_t off, uint64_t v) {
    uint8_t b[8];
    for (int i = 0; i < 8; ++i) b[i] = static_cast<uint8_t>(v >> (8 * i));
    poke(p, off, b, 8);
}


// ── GH #481 fixtures: the NextZXOS statement context in a synthetic Next ──
//
// Oracle: the real chain executed inside jnext (boot NextZXOS, Command Line,
// `.nexload` of a probe that dumps bank 5 at entry), and the 48K ROM's own
// CHANNEL-DATA at $15AF. The values below are those measured values: CHANS
// $5CB6, STRMS[2] 6, CURCHL $5CBB, TV_FLAG 0, ERR_NR $FF, PPC $FFFE.
constexpr uint16_t kSvErrNr = 0x5C3A, kSvTvFlag = 0x5C3C, kSvStrms2 = 0x5C1A,
                   kSvChans = 0x5C4F, kSvCurchl = 0x5C51, kSvPpc = 0x5C45,
                   kSvProg = 0x5C53, kSvVars = 0x5C4B;
constexpr uint8_t kChannelData[10] = {0xF4, 0x09, 0xA8, 0x10, 0x4B,
                                      0xF4, 0x09, 0xC4, 0x15, 0x53};

void sv_put16(Emulator& e, uint16_t a, uint16_t v) {
    uint8_t* b5 = e.mmu().bank5_vram();
    b5[a - 0x4000]     = static_cast<uint8_t>(v);
    b5[a - 0x4000 + 1] = static_cast<uint8_t>(v >> 8);
}

void make_next(Emulator& e) {
    EmulatorConfig c;
    c.type = MachineType::ZXN_ISSUE2;
    c.rewind_buffer_frames = 0;
    e.init(c);
}

void set_statement_context(Emulator& e) {
    uint8_t* b5 = e.mmu().bank5_vram();
    std::memcpy(e.ram().page_ptr(6) + 0x15AF, kChannelData, 10);
    sv_put16(e, kSvChans, 0x5CB6);
    std::memcpy(b5 + (0x5CB6 - 0x4000), kChannelData, 10);
    sv_put16(e, kSvStrms2, 6);
    sv_put16(e, kSvCurchl, 0x5CBB);
    b5[kSvTvFlag - 0x4000] = 0x00;
    b5[kSvErrNr - 0x4000]  = 0xFF;
    sv_put16(e, kSvPpc, 0xFFFE);
}

/// Keys held this frame, as a sorted list of row*8+col, read through the
/// port-0xFE row scan the guest uses.
std::vector<int> held_keys(Emulator& e) {
    std::vector<int> k;
    for (int r = 0; r < 8; ++r) {
        const uint8_t v = e.keyboard().read_rows(static_cast<uint8_t>(~(1 << r)));
        for (int c = 0; c < 5; ++c)
            if (!(v & (1 << c))) k.push_back(r * 8 + c);
    }
    return k;
}


// ── GH #481 follow-up: a model of NextZXOS for the recipe's state machine ──
//
// The recipe (Emulator::warm_start_recipe_tick) presses a key only when the
// machine has been idle in the state that takes it. This stands in for the
// machine, from the measured states of the real one: while it is not idle the
// PC moves and keys are ignored (and counted); idle, it sits at one PC and SP
// with the sysvars of that screen. The values are the measured ones:
// welcome PROG $5DFA / VARS $8688, ERR_NR $FF, PPC $0078; menu ERR_NR $2F,
// PPC 0, TV_FLAG $20; Command Line TV_FLAG $21; executing PRINT ;: PAUSE 0
// ERR_NR $FF, PPC $FFFE, TV_FLAG 0.
struct FakeZxos {
    int  welcome_ready = 400;   // frame at which the welcome is up and waiting; 0 = never
    bool welcome_off   = false; // NextZXOS's own welcome disabled: boots to the menu
    int  welcome_draw  = 0;     // frames the resident welcome is still drawing (PC moving)
    int  menu_lag      = 30;    // frames to draw the menu after SPACE (or after boot)
    bool calculator_second = false;   // DOWN+ENTER opens Calculator, not the Command Line
    bool program_second = false;      // DOWN+ENTER launches a program that keeps running (not the Command Line)
    bool hz60          = false;
    // observations
    int  ignored = 0;           // key-downs the machine was too busy to take
    int  spaces = 0;
    int  typed = 0;
    int  frame = 0;
    // internal
    enum S { BOOT, WELCOME, MENU_LOAD, MENU, CL_LOAD, CL, EXEC, CALC, PROGRAM } st = BOOT;
    int  t = 0, cursor = 0;
    std::vector<int> prev;
    std::vector<std::vector<int>> seq;   // every key-down the machine saw, in order
};

/// Run the recipe against the model for up to `frames` frames. Returns the
/// state the model ended in.
FakeZxos::S run_fake(Emulator& e, FakeZxos& z, int frames)
{
    make_next(e);
    set_statement_context(e);   // K/S, ROM 3 records and CURCHL, as the real machine has them
    uint32_t units = 0;
    auto sv = [&](uint16_t prog, uint16_t vars, uint8_t err, uint16_t ppc, uint8_t tv) {
        sv_put16(e, kSvProg, prog); sv_put16(e, kSvVars, vars); sv_put16(e, kSvPpc, ppc);
        e.mmu().bank5_vram()[kSvErrNr - 0x4000]  = err;
        e.mmu().bank5_vram()[kSvTvFlag - 0x4000] = tv;
    };
    auto cpu = [&](uint16_t pc, uint16_t sp) {
        Z80Registers r = e.cpu().get_registers(); r.PC = pc; r.SP = sp; e.cpu().set_registers(r);
    };
    auto K = [](int r, int c) { return r * 8 + c; };
    for (int f = 0; f < frames && !e.warm_start_recipe_done(); ++f) {
        z.frame = f;
        e.keyboard().tick_auto_type();
        const std::vector<int> now = held_keys(e);
        const bool down = !now.empty() && now != z.prev;   // a new key-down this frame
        z.prev = now;
        if (down) z.seq.push_back(now);
        const bool space = down && now == std::vector<int>{K(7, 0)};
        const bool dn    = down && now == std::vector<int>{K(0, 0), K(4, 4)};
        const bool enter = down && now == std::vector<int>{K(6, 0)};
        ++z.t;
        switch (z.st) {
        case FakeZxos::BOOT:
            cpu(static_cast<uint16_t>(0x1000 + f), 0x5BE7); sv(0x5CCB, 0x5CCB, 0x00, 0, 0x01);
            if (z.welcome_off && f >= z.welcome_ready && z.welcome_ready) { z.st = FakeZxos::MENU_LOAD; z.t = 0; }
            else if (!z.welcome_off && z.welcome_ready && f >= z.welcome_ready) { z.st = FakeZxos::WELCOME; z.t = 0; }
            if (down) ++z.ignored;
            break;
        case FakeZxos::WELCOME:
            if (z.t <= z.welcome_draw) {   // resident, but still drawing: busy, keys are lost
                cpu(static_cast<uint16_t>(0x4000 + f), 0xFF3F); sv(0x5DFA, 0x8688, 0xFF, 0x0078, 0x01);
                if (down) ++z.ignored;
                break;
            }
            cpu(0x0C8F, 0xFF3F); sv(0x5DFA, 0x8688, 0xFF, 0x0078, 0x01);
            if (space) { ++z.spaces; z.st = FakeZxos::MENU_LOAD; z.t = 0; }
            else if (down) ++z.ignored;
            break;
        case FakeZxos::MENU_LOAD:
            cpu(static_cast<uint16_t>(0x2000 + f), 0x5BE7); sv(0x5CCB, 0x5CCB, 0x2F, 0, 0x20);
            if (down) ++z.ignored;
            if (z.t >= z.menu_lag) { z.st = FakeZxos::MENU; z.t = 0; }
            break;
        case FakeZxos::MENU:
            cpu(0x0C8F, 0x5BF3); sv(0x5CCB, 0x5CCB, 0x2F, 0, 0x20);
            if (space) ++z.spaces;   // would open page 2 on the real menu: counted as a fault below
            if (dn) z.cursor = 1;
            else if (enter) {
                if (z.cursor == 1) { z.st = z.program_second ? FakeZxos::PROGRAM : z.calculator_second ? FakeZxos::CALC : FakeZxos::CL_LOAD; z.t = 0; }
            }
            break;
        case FakeZxos::CL_LOAD:
            cpu(static_cast<uint16_t>(0x3000 + f), 0x5BF3); sv(0x5CCB, 0x5CCB, 0x2F, 0, 0x21);
            if (down) ++z.ignored;
            if (z.t >= 20) { z.st = FakeZxos::CL; z.t = 0; }
            break;
        case FakeZxos::CL:
            cpu(0x0C8F, 0x5BF9); sv(0x5CCB, 0x5CCB, 0x2F, 0, 0x21);
            if (down) ++z.typed;
            if (z.typed >= 15) { z.st = FakeZxos::EXEC; z.t = 0; }
            break;
        case FakeZxos::CALC:
            cpu(0x0C8F, 0x5BA1); sv(0x5CCB, 0x5CCB, 0x19, 0, 0x20);
            break;
        case FakeZxos::PROGRAM:
            // Measured: a menu entry that runs a program leaves a BASIC statement
            // executing (ERR_NR $FF, PPC $FFFE, TV_FLAG 0) with the PC moving.
            cpu(static_cast<uint16_t>(0x8000 + f), 0x5FD2); sv(0x5CCB, 0x5CCB, 0xFF, 0xFFFE, 0x00);
            break;
        case FakeZxos::EXEC:
            cpu(0x0C8F, 0xFF4D); sv(0x5CCB, 0x5CCB, 0xFF, 0xFFFE, 0x00);
            break;
        }
        const uint32_t before = units;
        units += Emulator::warm_start_frame_units(z.hz60);
        Emulator::warm_start_recipe_tick(e, before, units);
    }
    return z.st;
}


// ── Calm-screen fixtures for the recipe's clauses (GH #481 follow-up) ──────
//
// Each fixture holds the machine on ONE screen (a fixed PC, SP and sysvars, as a
// HALT-waiting NextZXOS shows) for some frames and records the key-downs the
// recipe made. A clause of a state predicate is pinned by a screen that meets
// every other clause and not that one: the recipe must leave it alone.
struct Scr { uint16_t pc, sp, prog, vars; uint8_t err; uint16_t ppc; uint8_t tv; };
constexpr Scr kScrWelcome = {0x0C8F, 0xFF3F, 0x5DFA, 0x8688, 0xFF, 0x0078, 0x01};
constexpr Scr kScrMenu    = {0x0C8F, 0x5BF3, 0x5CCB, 0x5CCB, 0x2F, 0x0000, 0x20};
constexpr Scr kScrCmdLine = {0x0C8F, 0x5BF9, 0x5CCB, 0x5CCB, 0x2F, 0x0000, 0x21};

struct Hold {
    Emulator e;
    uint32_t units = 2400 - 6;   // the first frame crosses T0
    std::vector<std::vector<int>> seq;
    std::vector<int> prev;
    Hold() { make_next(e); }
    void on(const Scr& c, int frames) {
        for (int f = 0; f < frames; ++f) {
            e.keyboard().tick_auto_type();
            const std::vector<int> now = held_keys(e);
            if (!now.empty() && now != prev) seq.push_back(now);
            prev = now;
            Z80Registers r = e.cpu().get_registers(); r.PC = c.pc; r.SP = c.sp; e.cpu().set_registers(r);
            sv_put16(e, kSvProg, c.prog); sv_put16(e, kSvVars, c.vars); sv_put16(e, kSvPpc, c.ppc);
            e.mmu().bank5_vram()[kSvErrNr - 0x4000]  = c.err;
            e.mmu().bank5_vram()[kSvTvFlag - 0x4000] = c.tv;
            const uint32_t before = units;
            units += 6;
            Emulator::warm_start_recipe_tick(e, before, units);
        }
    }
    /// Hold `c` until the recipe is done or `max` frames pass; returns the frames used.
    int until_done(const Scr& c, int max) {
        int n = 0;
        while (n < max && !e.warm_start_recipe_done()) { on(c, 1); ++n; }
        return n;
    }
    static std::vector<int> key(int r, int c) { return {r * 8 + c}; }
    static std::vector<int> space() { return key(7, 0); }
    static std::vector<int> down() { return {0 * 8 + 0, 4 * 8 + 4}; }
    static std::vector<int> enter() { return key(6, 0); }
};

}  // namespace

// The product joins path components with std::filesystem, i.e. with the host's
// own separator; the expectation is spelled with '/'. On POSIX they are the same
// string and the rows compare it exactly. On Windows they name the same
// directory but spell it differently, so there -- and only there -- the rows
// compare as paths (GH #214).
bool same_path(const std::string& a, const std::string& b)
{
#ifdef _WIN32
    return std::filesystem::path(a) == std::filesystem::path(b);
#else
    return a == b;
#endif
}

int main()
{
    g_dir = (std::filesystem::temp_directory_path() /
             ("jnext_warmstart_" + std::to_string(::getpid()))).string();
    std::error_code ec;
    std::filesystem::create_directories(g_dir, ec);
    set_config_dir(g_dir);

    std::printf("Warm-start tests (GH #234)\n\n");

    // ── Paths ────────────────────────────────────────────────────────
    {
        check("WSC-PATH-01", "cache_dir() is <config-dir>/warm-start",
              same_path(warm_start::cache_dir(), g_dir + "/warm-start"),
              warm_start::cache_dir());

        // HOME, then USERPROFILE, then "." -- sdcard's home_dir() (GH #316): a native
        // Windows session, and wine, have USERPROFILE and no HOME.
        const char* home = std::getenv("HOME");
        if (!(home && *home)) home = std::getenv("USERPROFILE");
        jtp::unset_env("JNEXT_CONFIG_DIR");
        const std::string unset_dir = warm_start::cache_dir();
        set_config_dir("");
        const std::string empty_dir = warm_start::cache_dir();
        set_config_dir(g_dir);
        const std::string want_home =
            std::string(home && *home ? home : ".") + "/.jnext/warm-start";
        check("WSC-PATH-02",
              "unset or empty $JNEXT_CONFIG_DIR falls back to $HOME/.jnext",
              same_path(unset_dir, want_home) && same_path(empty_dir, want_home),
              unset_dir + " / " + empty_dir);

        check("WSC-PATH-03", "cache_path() differs per machine type",
              warm_start::cache_path(0) != warm_start::cache_path(1) &&
              warm_start::cache_path(0).rfind(warm_start::cache_dir(), 0) == 0,
              warm_start::cache_path(0) + " vs " + warm_start::cache_path(1));
    }

    // ── GH #656: one cache file per board; issue 2 keeps its names ───
    {
        const std::string dir = warm_start::cache_dir() + "/";
        std::set<std::string> names;
        std::string issue2;
        for (const bool boot : {false, true})
            for (const Board board : {Board::Issue2, Board::Issue4, Board::Issue5})
                for (const bool x : {false, true}) {
                    warm_start::Identity id;
                    id.machine_type = 0;
                    id.boot = boot;
                    id.board = board;
                    id.experimental_core_30303 = x;
                    const std::string p = warm_start::cache_path(id);
                    names.insert(p);
                    if (board == Board::Issue2) issue2 += p.substr(dir.size()) + " ";
                }
        check("FPB-29", "warm-start and boot cache names differ for every board and option (12 names); issue 2 names "
                        "are warm-start-m0[-x30303].jwss and boot-m0[-x30303].jwss",
              names.size() == 12 && issue2 == "warm-start-m0.jwss warm-start-m0-x30303.jwss "
                                              "boot-m0.jwss boot-m0-x30303.jwss ",
              std::to_string(names.size()) + " " + issue2);
    }

    // ── experimental core 3.03.03 (GH #630): its own cache file ──────
    {
        auto on_id  = make_id(mt('a'), 0, 4096);
        auto off_id = on_id;
        on_id.experimental_core_30303 = true;
        const std::string pon  = warm_start::cache_path(on_id);
        const std::string poff = warm_start::cache_path(off_id);
        check("WSC-PATH-04", "the option has its own cache file, same directory, same machine type",
              pon != poff && poff == warm_start::cache_path(off_id.machine_type) &&
                  pon.rfind(warm_start::cache_dir(), 0) == 0 &&
                  pon.size() > 12 && pon.compare(pon.size() - 12, 12, "-x30303.jwss") == 0,
              pon + " vs " + poff);

        std::filesystem::remove_all(warm_start::cache_dir(), ec);
        const auto s_off = payload(4096, 0x21);
        const auto s_on  = payload(4096, 0x57);
        std::string why;
        std::vector<uint8_t> back;
        const bool st_off = warm_start::store(off_id, s_off, why);
        const bool miss   = !warm_start::load(on_id, back, why);   // nothing stored under the option yet
        check("WSC-X30303-01", "a state cached without the option is never loaded under it",
              st_off && miss, why);

        const bool st_on = warm_start::store(on_id, s_on, why);
        std::vector<uint8_t> b_off, b_on;
        const bool l_off = warm_start::load(off_id, b_off, why);
        const bool l_on  = warm_start::load(on_id, b_on, why);
        check("WSC-X30303-02", "both caches coexist and each loads its own bytes",
              st_on && l_off && l_on && b_off == s_off && b_on == s_on, why);
        std::filesystem::remove_all(warm_start::cache_dir(), ec);
    }

    // ── Round trip ───────────────────────────────────────────────────
    const auto state = payload(4096, 0x11);
    const auto id    = make_id(mt('a'), 0, state.size());
    {
        std::filesystem::remove_all(warm_start::cache_dir(), ec);
        std::string why;
        const bool stored = warm_start::store(id, state, why);
        check("WSC-RT-02", "store() creates the cache directory",
              stored && std::filesystem::is_directory(warm_start::cache_dir()), why);

        std::vector<uint8_t> back;
        const bool loaded = warm_start::load(id, back, why);
        check("WSC-RT-01", "store() then load() round-trips the exact bytes",
              loaded && back == state, why);

        check("WSC-RT-03", "no .tmp file is left behind",
              !std::filesystem::exists(warm_start::cache_path(0) + ".tmp"));

        std::error_code sz_ec;
        const auto on_disk = std::filesystem::file_size(warm_start::cache_path(0), sz_ec);
        const auto hdr_raw = read_file(warm_start::cache_path(0));
        const uint64_t hdr_plain  = le64(hdr_raw, 16);   // kOffPlainBytes
        const uint64_t hdr_stored = le64(hdr_raw, 88);   // kOffStoredBytes
        check("WSC-HDR-01",
              "file length is kHeaderBytes + the STORED (compressed) length, and the "
              "header's plain length is the uncompressed stream",
              !sz_ec && on_disk == warm_start::kHeaderBytes + hdr_stored &&
                  hdr_plain == state.size(),
              sz_ec ? sz_ec.message()
                    : det("%ju on disk, plain=%ju stored=%ju", (uintmax_t)on_disk,
                          (uintmax_t)hdr_plain, (uintmax_t)hdr_stored));

        const auto raw = read_file(warm_start::cache_path(0));
        check("WSC-HDR-02",
              "the header carries the image's size and mtime at offsets 24 and 32",
              raw.size() > 88 && le64(raw, 24) == id.sd_image_bytes &&
                  static_cast<int64_t>(le64(raw, 32)) == id.sd_image_mtime);
        check("WSC-HDR-03",
              "the header carries kRecordingVersion as u32 LE at offset 72",
              raw.size() > 76 && warm_start::kRecordingVersion != 0 &&
                  static_cast<uint32_t>(le64(raw, 72) & 0xFFFFFFFFu) ==
                      warm_start::kRecordingVersion);

        // ── Compression (GH #234 by-default) ────────────────────────
        //
        // The payload is deflated and the 96-byte header is not. Round-tripping
        // (WSC-RT-01) proves the bytes survive, which a no-op "compressor" that
        // copied its input would satisfy just as well — so these rows assert
        // the compression actually happened, and that every way it can go wrong
        // is REFUSED rather than half-inflated into the caller's buffer.
        {
            const std::string p0 = warm_start::cache_path(0);
            const auto raw = read_file(p0);
            const uint64_t stored = le64(raw, 88);
            // The payload on disk must be both SMALLER than the plain stream
            // and DIFFERENT from its opening bytes. Size alone would be
            // satisfied by a truncation; a prefix comparison alone would be
            // satisfied by an XOR. Together they say "deflated".
            const bool smaller = stored < state.size();
            const bool not_a_copy =
                raw.size() > warm_start::kHeaderBytes + 8 &&
                std::memcmp(raw.data() + warm_start::kHeaderBytes, state.data(), 8) != 0;
            check("WSC-Z-01",
                  "the stored payload is DEFLATED — smaller than the plain stream and "
                  "not a copy of it — and the header's stored length is what is on disk",
                  smaller && not_a_copy &&
                      raw.size() == warm_start::kHeaderBytes + stored,
                  det("plain=%zu stored=%ju", state.size(), (uintmax_t)stored));

            // A corrupted deflate stream. One byte in the middle of the
            // payload, so the length fields still agree and the ONLY thing
            // left to catch it is the inflate.
            {
                const uint8_t junk = static_cast<uint8_t>(
                    raw[warm_start::kHeaderBytes + stored / 2] ^ 0xFFu);
                poke(p0, warm_start::kHeaderBytes + static_cast<size_t>(stored / 2),
                     &junk, 1);
                std::vector<uint8_t> out;
                std::string why;
                const bool rejected = !warm_start::load(id, out, why);
                if (rejected) g_refusals.push_back(why);
                check("WSC-Z-02",
                      "a corrupted compressed payload is refused AS AN INFLATE "
                      "failure, with nothing handed to the caller",
                      rejected && why.find("does not inflate") != std::string::npos &&
                          out.empty(),
                      why);
                warm_start::store(id, state, why);
            }

            // A stream that inflates SHORT of the length its header declares.
            // zlib's uncompress() is happy here — it reached Z_STREAM_END with
            // room to spare — so the only thing that catches it is the explicit
            // "did I get exactly what was promised" comparison. Built by
            // recording a shorter state and then raising the plain-length field
            // to match what the caller will ask for; the caller's own length
            // check therefore passes and this row is the one left standing.
            {
                std::string why;
                const auto shortstate = payload(1024, 0x33);
                warm_start::store(make_id(mt('a'), 0, shortstate.size()),
                                  shortstate, why);
                poke_u64(p0, 16, state.size());          // kOffPlainBytes
                std::vector<uint8_t> out;
                const bool rejected = !warm_start::load(id, out, why);
                if (rejected) g_refusals.push_back(why);
                check("WSC-Z-03",
                      "a payload that inflates to FEWER bytes than its header declares "
                      "is refused, naming both lengths",
                      rejected && why.find("inflates to") != std::string::npos &&
                          out.empty(),
                      why);
                warm_start::store(id, state, why);
            }

            // The file-layout generation digit is part of the magic. An old
            // v1 cache holds a RAW state stream where this build expects a
            // deflate stream, so it has to be refused at the magic — the first
            // and cheapest check — rather than fed to the inflater. WSC-INV-06
            // corrupts byte 0 and would survive a compare that stopped at 7
            // bytes; this one moves only the digit.
            {
                const uint8_t one = '1';
                poke(p0, 7, &one, 1);
                std::vector<uint8_t> out;
                std::string why;
                const bool rejected = !warm_start::load(id, out, why);
                // Deliberately NOT recorded in g_refusals: this is the SAME
                // branch WSC-INV-06 takes (the magic compare), reached through
                // a different byte. What it proves is that the generation
                // digit participates in that compare, not that an eleventh
                // branch exists — and a ledger of BRANCHES must not count one
                // branch twice, or WSC-INV-10 would demand two distinct
                // sentences from one `return`.
                check("WSC-Z-04",
                      "a previous-generation (JNEXTWS1) file is refused at the magic, "
                      "not inflated",
                      rejected &&
                          why.find("is not a jnext warm-start file") != std::string::npos,
                      why);
                warm_start::store(id, state, why);
            }

            // A stored length larger than deflate could possibly produce.
            // The plain length still agrees, and the file really is that big,
            // so every other check passes — this is the one that stops the
            // allocation. Built by padding the file and raising the stored
            // field to match, which keeps the truncation check happy.
            {
                std::string why;
                const uint64_t huge =
                    static_cast<uint64_t>(state.size()) * 4 + 4096;
                {
                    std::ofstream f(p0, std::ios::binary | std::ios::app);
                    const std::vector<uint8_t> pad(
                        static_cast<size_t>(warm_start::kHeaderBytes + huge -
                                            std::filesystem::file_size(p0)), 0);
                    f.write(reinterpret_cast<const char*>(pad.data()),
                            static_cast<std::streamsize>(pad.size()));
                }
                poke_u64(p0, 88, huge);
                std::vector<uint8_t> out;
                const bool rejected = !warm_start::load(id, out, why);
                if (rejected) g_refusals.push_back(why);
                check("WSC-Z-06",
                      "a stored length larger than deflate could produce from the "
                      "declared plain length is refused BEFORE it sizes a read",
                      rejected &&
                          why.find("more than deflate can produce") != std::string::npos &&
                          out.empty(),
                      why);
                warm_start::store(id, state, why);
            }

            // A header claiming an empty payload. Without the explicit check
            // this reaches uncompress() with avail_in = 0, which is a
            // Z_DATA_ERROR rather than a diagnosable answer.
            {
                std::filesystem::resize_file(p0, warm_start::kHeaderBytes, ec);
                poke_u64(p0, 88, 0);                     // kOffStoredBytes
                std::vector<uint8_t> out;
                std::string why;
                const bool rejected = !warm_start::load(id, out, why);
                if (rejected) g_refusals.push_back(why);
                check("WSC-Z-05",
                      "a header declaring an empty compressed payload is refused, "
                      "as such",
                      rejected &&
                          why.find("declares an empty compressed payload") !=
                              std::string::npos,
                      why);
                warm_start::store(id, state, why);
            }
        }

        // A second, different recording for the same machine type replaces
        // the first: the identity check invalidates, the filename does not,
        // so a changed SD image must not leave an orphan beside it.
        const auto state2 = payload(2048, 0x55);
        const auto id2    = make_id(mt('b'), 0, state2.size());
        warm_start::store(id2, state2, why);
        std::vector<uint8_t> back2;
        const bool loaded2 = warm_start::load(id2, back2, why);
        std::vector<uint8_t> stale;
        const bool old_gone = !warm_start::load(id, stale, why);
        // "replaces in place" is a claim about the DIRECTORY, so count it.
        // Without this the row only says the new recording loads and the old
        // identity does not — which a second file sitting beside the first
        // would satisfy just as well, and an orphan per SD image is exactly
        // what the one-file-per-machine-type naming exists to prevent.
        size_t jwss = 0;
        for (const auto& e : std::filesystem::directory_iterator(warm_start::cache_dir()))
            if (e.path().extension() == ".jwss") ++jwss;
        check("WSC-RT-04", "a second store() replaces in place — one file per machine",
              loaded2 && back2 == state2 && old_gone && jwss == 1,
              det("%zu .jwss files", jwss));

        // Put the first recording back for the invalidation rows.
        warm_start::store(id, state, why);
    }

    // ── Invalidation: each of the four keys, in the refusing direction ──
    {
        std::vector<uint8_t> out;
        std::string why;

        // A refusal is only the RIGHT refusal when it comes from the branch
        // the row names. "it was refused" is satisfied by any of the eight
        // branches in warm_start::load(), so a row asserting only that passes
        // whenever the fixture happens to be wrong in some other way too —
        // the same illusory-discrimination bug WSC-INV-02 and WSR-RES-01 each
        // had. `expect` is a fragment no other branch can produce.
        auto refused = [&](warm_start::Identity want, const char* expect) {
            out.clear();
            why.clear();
            const bool rejected = !warm_start::load(want, out, why);
            if (rejected) g_refusals.push_back(why);
            return rejected && why.find(expect) != std::string::npos;
        };

        check("WSC-INV-01", "a different SD image mtime is refused, as such",
              refused(make_id(mt('c'), 0, state.size()),
                      "recorded from a different SD image"), why);
        // The machine type is BOTH the filename and a header field, and the
        // filename alone would answer this: asking for type 1 looks at a path
        // that does not exist, so it is refused for the wrong reason (measured
        // — the row passed with the header check disabled). Corrupt the field
        // in THIS machine's own file instead, which is the case the field is
        // actually for: a recording copied or renamed across machine types.
        {
            const std::string p = warm_start::cache_path(0);
            std::fstream f(p, std::ios::binary | std::ios::in | std::ios::out);
            f.seekp(12);            // kOffMachineType
            f.put(static_cast<char>(1));
            f.close();
            check("WSC-INV-02",
                  "a header recorded for another machine type is refused, as such",
                  refused(make_id(mt('a'), 0, state.size()),
                          "recorded for machine type"), why);
            warm_start::store(id, state, why);
        }

        warm_start::Identity bumped = make_id(mt('a'), 0, state.size());
        bumped.format_version = warm_start::kFormatVersion + 1;
        check("WSC-INV-03", "a bumped state-format version is refused, as such",
              refused(bumped, "state-format version"), why);

        check("WSC-INV-04", "a different state-stream length is refused, as such",
              refused(make_id(mt('a'), 0, state.size() + 1),
                      "state stream is"), why);

        // Truncate the payload without touching the header: the length the
        // header declares no longer matches what is on disk.
        {
            const std::string p = warm_start::cache_path(0);
            std::filesystem::resize_file(p, warm_start::kHeaderBytes + 16, ec);
            check("WSC-INV-05", "a truncated payload is refused as truncated, not "
                  "as a length disagreement",
                  refused(id, "is truncated"), why);
            warm_start::store(id, state, why);
        }

        // Corrupt the magic.
        {
            const std::string p = warm_start::cache_path(0);
            std::fstream f(p, std::ios::binary | std::ios::in | std::ios::out);
            f.seekp(0);
            f.put('X');
            f.close();
            check("WSC-INV-06", "a wrong magic is refused, as such",
                  refused(id, "is not a jnext warm-start file"), why);
            warm_start::store(id, state, why);
        }

        // A buffer the caller already owns must survive a refusal: the
        // fallback path keeps running on whatever it had.
        {
            out.assign(8, 0xAB);
            std::vector<uint8_t> before = out;
            warm_start::load(make_id(mt('c'), 0, state.size()), out, why);
            check("WSC-INV-09", "a refused load leaves the caller's buffer untouched",
                  out == before);
        }

        // Missing file.
        {
            std::filesystem::remove(warm_start::cache_path(0), ec);
            check("WSC-INV-07", "a missing file is refused, as such",
                  refused(id, "no cached state at"), why);
        }

        // Shorter than the header itself.
        {
            const std::string p = warm_start::cache_path(0);
            std::ofstream f(p, std::ios::binary | std::ios::trunc);
            const char stub[] = "JNEXT";
            f.write(stub, 5);
            f.close();
            check("WSC-INV-08", "a file shorter than the header is refused, as such",
                  refused(id, "is shorter than its own header"), why);
        }

        // GH #481: the recording-procedure version (offset 72) is the thirteenth
        // refusal branch, so WSC-INV-12 records its reason in the ledger below.
        {
            const bool unused_by_ledger = std::none_of(
                g_refusals.begin(), g_refusals.end(), [](const std::string& r) {
                    return r.find("recording procedure") != std::string::npos;
                });
            warm_start::Identity other = id;
            other.recording_version = warm_start::kRecordingVersion + 1;
            warm_start::store(other, state, why);
            const bool r12 = refused(id, "recorded by a different recording procedure");
            check("WSC-INV-12",
                  "a file recorded by a different recording-procedure version is "
                  "refused, as such, with a reason no other branch uses",
                  r12 && unused_by_ledger &&
                      why.find("version " + std::to_string(other.recording_version)) !=
                          std::string::npos,
                  why);
        }

        // Diagnosability, asserted rather than assumed. Every branch above
        // must produce a DISTINCT message: the cache's whole recovery story is
        // that a refusal tells the user which of the keys moved, and two
        // branches sharing a message is that story quietly failing. The
        // per-row `expect` fragments above prove each branch says the right
        // thing; this proves no two of them say the same thing.
        {
            // THIRTEEN, not twelve (owner, 2026-11-08, GH #481): the
            // recording-procedure version (WSC-INV-12) is a new branch. Before
            // that, TWELVE, not eight: four NEW branches (WSC-Z-02, -03, -05, -06)
            // came with the compressed payload, and they refuse EARLIER in
            // the file, so a ledger scoped to this block would have proved
            // distinctness over a subset while the suite grew a thirteenth
            // branch beside it. WSC-Z-04 is absent on purpose — it re-enters
            // WSC-INV-06's branch. The number is the claim about how many
            // ways this file can be rejected; adding a branch means changing
            // it deliberately.
            std::vector<std::string> sorted = g_refusals;
            std::sort(sorted.begin(), sorted.end());
            const bool all_set = std::none_of(
                sorted.begin(), sorted.end(),
                [](const std::string& r) { return r.empty(); });
            const bool all_distinct =
                std::adjacent_find(sorted.begin(), sorted.end()) == sorted.end();
            check("WSC-INV-10",
                  "all thirteen refusal branches state a reason, and no two state "
                  "the same one",
                  g_refusals.size() == 13 && all_set && all_distinct,
                  det("%zu refusals", g_refusals.size()));
        }

        // GH #396: the key is (size, mtime). WSC-INV-01 moves the mtime; this
        // moves only the SIZE. Run after WSC-INV-10 so its refusal is not
        // counted among the thirteen branches (it re-enters the same branch).
        {
            warm_start::store(id, state, why);
            warm_start::Identity bigger = id;
            bigger.sd_image_bytes += 1;
            check("WSC-INV-11", "a different SD image size is refused, as such",
                  refused(bigger, "recorded from a different SD image"), why);
        }

        // `--sdcard-sha256`: the key may be the caller's digest (header offset
        // 40, 32 bytes) instead of the mtime. Run after WSC-INV-10, like
        // WSC-INV-11: the digest refuses in the SAME branch as size and mtime,
        // so the thirteen stay thirteen. Oracle: the layout table in the plan
        // (offset 40, 32 bytes, zero = no digest) and FIPS 180-4 (32-byte digest).
        {
            auto digest = [](uint8_t seed) {
                std::array<uint8_t, 32> d{};
                for (size_t i = 0; i < d.size(); ++i) d[i] = static_cast<uint8_t>(seed + i);
                return d;
            };
            auto hex = [](const std::array<uint8_t, 32>& d) {
                static const char* h = "0123456789abcdef";
                std::string r;
                for (uint8_t b : d) { r += h[b >> 4]; r += h[b & 15]; }
                return r;
            };
            warm_start::Identity dig = id;
            dig.sd_image_sha256 = digest(0xA0);
            std::string w2;
            const bool st1 = warm_start::store(dig, state, w2);
            auto raw = read_file(warm_start::cache_path(0));
            bool at40 = raw.size() >= warm_start::kHeaderBytes;
            for (size_t i = 0; at40 && i < 32; ++i)
                at40 = raw[40 + i] == dig.sd_image_sha256[i];
            const bool st2 = warm_start::store(id, state, w2);
            raw = read_file(warm_start::cache_path(0));
            bool zero = raw.size() >= warm_start::kHeaderBytes;
            for (size_t i = 40; zero && i < 72; ++i) zero = raw[i] == 0;
            check("WSC-SHA-01",
                  "store() writes the digest at header offset 40; without one bytes 40-71 stay zero (72-75 hold the recording version)",
                  st1 && st2 && at40 && zero, w2);

            warm_start::store(dig, state, w2);
            warm_start::Identity other = dig;
            other.sd_image_sha256 = digest(0xB0);
            out.clear();
            why.clear();
            const bool rej = !warm_start::load(other, out, why);
            check("WSC-SHA-02",
                  "a different digest is refused as a different SD image, showing both digests",
                  rej && why.find("recorded from a different SD image") != std::string::npos &&
                      why.find(hex(dig.sd_image_sha256)) != std::string::npos &&
                      why.find(hex(other.sd_image_sha256)) != std::string::npos,
                  why);

            // Same size and mtime, digest on one side only: both directions.
            out.clear();
            why.clear();
            const bool a = !warm_start::load(id, out, why) &&
                           why.find("recorded from a different SD image") != std::string::npos;
            warm_start::store(id, state, w2);
            out.clear();
            why.clear();
            const bool b = !warm_start::load(dig, out, why) &&
                           why.find("recorded from a different SD image") != std::string::npos;
            warm_start::store(dig, state, w2);
            out.clear();
            why.clear();
            const bool c = warm_start::load(dig, out, why) && out == state;
            check("WSC-SHA-03",
                  "a digest-keyed file is refused for a no-digest key and vice versa; the same digest loads",
                  a && b && c, why);

            std::array<uint8_t, 32> p{}, q{};
            const std::string lo = hex(digest(0x10));
            std::string up = lo;
            for (auto& ch : up) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
            const bool ok_lo = warm_start::parse_sha256_hex(lo, p);
            const bool ok_up = warm_start::parse_sha256_hex(up, q);
            std::array<uint8_t, 32> keep = p, t{};
            bool bad = !warm_start::parse_sha256_hex(lo.substr(1), t) &&        // 63 digits
                       !warm_start::parse_sha256_hex(lo + "0", t) &&            // 65 digits
                       !warm_start::parse_sha256_hex(std::string(), t);         // empty
            std::string nonhex = lo;
            nonhex[10] = 'g';
            bad = bad && !warm_start::parse_sha256_hex(nonhex, t);
            check("WSC-SHA-04",
                  "parse_sha256_hex accepts 64 hex digits in either case and refuses 63, 65, a non-hex digit, and empty",
                  ok_lo && ok_up && p == q && p == digest(0x10) && keep == p && bad);
            warm_start::store(id, state, w2);   // leave the file as INV-11 left it
        }

        // The browser flushes its IndexedDB-backed warm-start directory from a hook
        // called once after every SUCCESSFUL store(); a refused store never calls it.
        {
            g_persist_calls = 0;
            warm_start::set_persist_hook([] { ++g_persist_calls; });
            std::string w3;
            const bool ok = warm_start::store(id, state, w3);
            const int after_ok = g_persist_calls;
            auto bad = id;
            bad.plain_bytes = state.size() + 1;
            const bool refused_store = !warm_start::store(bad, state, w3);
            const int after_bad = g_persist_calls;
            warm_start::set_persist_hook(nullptr);
            warm_start::store(id, state, w3);
            check("WSC-PERSIST-01",
                  "store() calls the persist hook once after a successful write, never after a "
                  "refused one, and not at all once the hook is cleared",
                  ok && after_ok == 1 && refused_store && after_bad == 1 && g_persist_calls == 1,
                  det("ok=%d after_ok=%d refused=%d after_bad=%d end=%d", ok, after_ok,
                      refused_store, after_bad, g_persist_calls));
        }

        // GH #481: a pre-recipe file (version 0 at offset 72). Same branch as
        // WSC-INV-12, reached with another value, so after the ledger check like
        // WSC-INV-11.
        {
            warm_start::store(id, state, why);
            const uint8_t zero[4] = {0, 0, 0, 0};
            poke(warm_start::cache_path(0), 72, zero, 4);
            check("WSC-INV-13",
                  "a pre-recipe file (version 0 at offset 72, all else matching) is "
                  "refused, so an existing cache is re-recorded rather than served",
                  refused(id, "recorded by a different recording procedure (version 0"),
                  why);
        }

        // GH #505: the second SD card is part of the machine the recording is of.
        // Oracle for the layout: the header table in warm_start_cache.cpp (offsets
        // 96 and 104, after the stored length at 88; magic "JNEXTWS4").
        {
            warm_start::Identity with2 = id;
            with2.sd2_image_bytes = 0x1122334455667788ull;
            with2.sd2_image_mtime = 0x0102030405060708ll;
            warm_start::store(with2, state, why);
            const bool loads_same = [&] {
                out.clear();
                return warm_start::load(with2, out, why) && out == state;
            }();
            const bool without_refused =
                refused(id, "recorded with a different second SD card");
            warm_start::store(id, state, why);              // a file made WITHOUT a second card
            const bool with_refused =
                refused(with2, "recorded with a different second SD card");
            warm_start::Identity other2 = with2;
            other2.sd2_image_mtime += 1;
            warm_start::store(with2, state, why);
            const bool mtime_refused =
                refused(other2, "recorded with a different second SD card");
            check("SDSLOT-30",
                  "a recording made with a second SD card (size, mtime) loads only for the same "
                  "card: refused for none, for another mtime, and vice versa; the same card loads",
                  loads_same && without_refused && with_refused && mtime_refused, why);
        }
        {
            warm_start::Identity with2 = id;
            with2.sd2_image_bytes = 0x1122334455667788ull;
            with2.sd2_image_mtime = 0x0102030405060708ll;
            for (size_t i = 0; i < with2.sd2_journal_sha256.size(); ++i)
                with2.sd2_journal_sha256[i] = static_cast<uint8_t>(0xC0 + i);
            warm_start::store(with2, state, why);
            const auto raw = read_file(warm_start::cache_path(0));
            bool jd_ok = raw.size() >= 144;
            for (size_t i = 0; jd_ok && i < 32; ++i) jd_ok = raw[112 + i] == 0xC0 + i;
            const bool layout = raw.size() == warm_start::kHeaderBytes + le64(raw, 88) &&
                                warm_start::kHeaderBytes == 144 && jd_ok &&
                                le64(raw, 96) == with2.sd2_image_bytes &&
                                static_cast<int64_t>(le64(raw, 104)) == with2.sd2_image_mtime &&
                                std::memcmp(raw.data(), "JNEXTWS4", 8) == 0;
            const uint8_t three = '3';
            poke(warm_start::cache_path(0), 7, &three, 1);   // a previous-generation magic
            out.clear();
            why.clear();
            const bool old_refused = !warm_start::load(with2, out, why) &&
                                     why.find("is not a jnext warm-start file") != std::string::npos;
            check("SDSLOT-31",
                  "the header carries the second card's size, mtime and write-journal digest at "
                  "offsets 96, 104 and 112 (144-byte header, magic JNEXTWS4); a JNEXTWS3 file is refused at the magic",
                  layout && old_refused, why);
        }
        {
            EmulatorConfig live;
            live.type = MachineType::ZXN_ISSUE2;
            live.sd_card_image = "a.img";
            live.sd_card2_image = "b.img";
            live.sd_card2_readonly = true;
            const EmulatorConfig b = Emulator::warm_start_boot_config(live);
            check("SDSLOT-32",
                  "the recorder boots the same machine: warm_start_boot_config keeps the second "
                  "SD card and its read-only flag (the resident NextZXOS must know D:)",
                  b.sd_card2_image == "b.img" && b.sd_card2_readonly && b.sd_card_image == "a.img",
                  b.sd_card2_image);
        }
    }

    // ── store() refusals ─────────────────────────────────────────────
    {
        std::string why;
        auto bad_len = make_id(mt('a'), 0, state.size() + 1);
        why.clear();
        check("WSC-STORE-01",
              "store() refuses a header that disagrees with its payload, as such",
              !warm_start::store(bad_len, state, why) &&
                  why.find("disagrees with its own payload") != std::string::npos,
              why);
    }

    // ── GH #481: the recording recipe and its capture criterion ──────
    {
        std::string why;
        {
            Emulator e;
            make_next(e);
            set_statement_context(e);
            const bool ok = e.warm_start_capture_ready(why);
            check("WSR-CTX-01",
                  "the real-chain statement context (K/S = ROM 3 records, CURCHL = "
                  "CHANS+STRMS[2]-1, TV_FLAG 0, ERR_NR $FF, PPC $FFFE, no key "
                  "queued) is accepted",
                  ok, why);
        }
        // Each refusal: the good context with exactly ONE thing moved, and the
        // reason naming that thing and no other.
        auto refuse = [&](const char* id, const char* desc, const char* frag,
                          const std::function<void(Emulator&)>& spoil) {
            Emulator e;
            make_next(e);
            set_statement_context(e);
            spoil(e);
            std::string w;
            const bool refused = !e.warm_start_capture_ready(w);
            check(id, desc, refused && w.find(frag) != std::string::npos, w);
        };
        refuse("WSR-CTX-02",
               "channel K output at $5B4D (the welcome recording, measured) is "
               "refused, naming channel K",
               "channel K", [](Emulator& e) {
                   uint8_t* b5 = e.mmu().bank5_vram();
                   b5[0x5CB6 - 0x4000] = 0x4D; b5[0x5CB7 - 0x4000] = 0x5B;
               });
        refuse("WSR-CTX-03",
               "channel S output at $5B4D with K correct is refused, naming channel S",
               "channel S", [](Emulator& e) {
                   uint8_t* b5 = e.mmu().bank5_vram();
                   b5[0x5CBB - 0x4000] = 0x4D; b5[0x5CBC - 0x4000] = 0x5B;
               });
        refuse("WSR-CTX-04",
               "CURCHL at channel K ($5CB6, PAUSE 0 alone, measured) is refused, "
               "naming stream 2",
               "stream 2", [](Emulator& e) { sv_put16(e, kSvCurchl, 0x5CB6); });
        refuse("WSR-CTX-05",
               "TV_FLAG $21 (Command Line idle, measured) is refused, naming the "
               "lower screen",
               "lower screen", [](Emulator& e) {
                   e.mmu().bank5_vram()[kSvTvFlag - 0x4000] = 0x21;
               });
        refuse("WSR-CTX-06",
               "ERR_NR $2F (the menu, measured) is refused, naming ERR_NR",
               "ERR_NR", [](Emulator& e) {
                   e.mmu().bank5_vram()[kSvErrNr - 0x4000] = 0x2F;
               });
        refuse("WSR-CTX-07",
               "PPC $0000 (menu or Command Line idle, measured) is refused, naming PPC",
               "PPC", [](Emulator& e) { sv_put16(e, kSvPpc, 0x0000); });
        refuse("WSR-CTX-08",
               "an auto-typed key still queued is refused, naming the keyboard",
               "keyboard", [](Emulator& e) {
                   e.keyboard().queue_auto_type({{7, 0, -1, -1, 5}});
               });

        // The recipe tick. T0 is units 2400 (frame 400 at 50 Hz).
        auto welcome = [&](Emulator& e, bool program) {
            make_next(e);
            sv_put16(e, kSvProg, program ? 0x5DFA : 0x5CCB);
            sv_put16(e, kSvVars, program ? 0x8688 : 0x5CCB);
        };
        {
            Emulator e;
            welcome(e, true);
            const bool before_idle = !e.keyboard().auto_typing();
            const bool t0 = Emulator::warm_start_recipe_tick(e, 2394, 2400);
            // The machine does not move (no frame runs here), so it is idle from
            // the second sample on. SPACE waits for kWarmStartCalmFrames idle
            // frames and is not sent at T0 itself.
            bool early = e.keyboard().auto_typing();
            uint32_t u = 2400;
            for (uint32_t i = 0; i < Emulator::kWarmStartCalmFrames; ++i, u += 6) {
                Emulator::warm_start_recipe_tick(e, u, u + 6);
                if (i + 1 < Emulator::kWarmStartCalmFrames && e.keyboard().auto_typing()) early = true;
            }
            const bool queued = e.keyboard().auto_typing();
            e.keyboard().tick_auto_type();
            const std::vector<int> down = held_keys(e);
            check("WSR-RCP-01",
                  "over a resident welcome program (PROG $5DFA != VARS $8688, "
                  "measured) the tick reports T0, sends nothing before the machine "
                  "has been idle for kWarmStartCalmFrames frames, then queues SPACE (7,0)",
                  before_idle && t0 && !early && queued && down == std::vector<int>{7 * 8 + 0});
        }
        {
            Emulator e;
            welcome(e, false);
            const bool t0 = Emulator::warm_start_recipe_tick(e, 2394, 2400);
            check("WSR-RCP-02",
                  "with PROG == VARS ($5CCB, welcome disabled, measured) the tick "
                  "across T0 still reports T0 but queues nothing",
                  t0 && !e.keyboard().auto_typing());
        }
        {
            // The first frame whose tick reports T0, per refresh rate.
            auto first_t0 = [&](bool hz60) {
                Emulator e;
                welcome(e, false);
                uint32_t units = 0, frames = 0;
                while (frames < 2000) {
                    const uint32_t before = units;
                    units += Emulator::warm_start_frame_units(hz60);
                    ++frames;
                    if (Emulator::warm_start_recipe_tick(e, before, units)) return frames;
                }
                return 0u;
            };
            const uint32_t f50 = first_t0(false), f60 = first_t0(true);
            check("WSR-RCP-03",
                  "the schedule is emulated time: T0 is crossed at frame 400 at 50 Hz "
                  "and at frame 480 at 60 Hz (the 60 Hz welcome measured up at 480)",
                  f50 == 400 && f60 == 480, det("50Hz=%u 60Hz=%u", f50, f60));
        }
        {
            // The whole sequence, as the guest's keyboard scan sees it: one
            // entry per key-down, against the model of the machine.
            Emulator e;
            FakeZxos z;
            const FakeZxos::S end = run_fake(e, z, 1500);
            auto K = [](int r, int c) { return r * 8 + c; };
            const std::vector<std::vector<int>> want = {
                {K(7, 0)},                   // SPACE (leave the welcome)
                {K(0, 0), K(4, 4)},          // CAPS SHIFT + 6 = cursor down
                {K(6, 0)},                   // ENTER (Command Line)
                {K(5, 0)}, {K(2, 3)}, {K(5, 2)}, {K(7, 3)}, {K(2, 4)},   // p r i n t
                {K(5, 1), K(7, 1)},          // SYMBOL SHIFT + O = ;
                {K(0, 1), K(7, 1)},          // SYMBOL SHIFT + Z = :
                {K(5, 0)}, {K(1, 0)}, {K(5, 3)}, {K(1, 1)}, {K(2, 2)},   // p a u s e
                {K(7, 0)}, {K(4, 0)}, {K(6, 0)}};                        // space 0 ENTER
            check("WSR-RCP-04",
                  "the recipe types SPACE, cursor-down, ENTER, then `print;:pause 0` "
                  "ENTER, in that order (48K keyboard matrix), the model ends executing "
                  "it, and the queue is drained",
                  z.seq == want && end == FakeZxos::EXEC && !e.keyboard().auto_typing() &&
                      e.warm_start_recipe_done(),
                  det("%zu key-downs, end state %d", z.seq.size(), static_cast<int>(end)));
        }
    }

    // ── The recipe waits for the firmware's machine-type commit ──
    // VHDL zxnext.vhd (checkout 30205: :5681-5683, :5708-5712): ANY NR 0x03 write clears
    // bootrom_en, bits 2:0 = 111 sets config mode, any other non-zero value clears it. Between
    // the IPL's handover write and the firmware's commit the machine is "overlay off, config
    // mode set": the firmware is LOADING. The fixtures put the machine in that state with the
    // two writes the VHDL gives (overlay off, transition 7) and commit it with transition 3.
    {
        struct Cmt {
            Emulator e;
            uint32_t step;
            uint32_t units;
            std::vector<uint32_t> checkpoints;   // `after` of every tick that returned true
            uint32_t first_key = 0;              // `after` of the first tick that left a key queued
            uint32_t done_at = 0;                // `after` of the first tick with the recipe done
            explicit Cmt(bool hz60) : step(Emulator::warm_start_frame_units(hz60)), units(2400 - step) {
                make_next(e);
                // the welcome screen, held calm (as a HALT-waiting NextZXOS shows it)
            }
            void loading() {
                e.mmu().set_boot_rom_enabled(false);
                e.nextreg().apply_nr_03_config_mode_transition(7);
            }
            void commit() { e.nextreg().apply_nr_03_config_mode_transition(3); }
            // run ticks until `until` units; `commit_at` = the `after` before whose tick the commit lands
            void run(uint32_t until, uint32_t commit_at) {
                while (units < until) {
                    e.keyboard().tick_auto_type();
                    Z80Registers r = e.cpu().get_registers();
                    r.PC = kScrWelcome.pc; r.SP = kScrWelcome.sp; e.cpu().set_registers(r);
                    sv_put16(e, kSvProg, kScrWelcome.prog); sv_put16(e, kSvVars, kScrWelcome.vars);
                    sv_put16(e, kSvPpc, kScrWelcome.ppc);
                    e.mmu().bank5_vram()[kSvErrNr - 0x4000]  = kScrWelcome.err;
                    e.mmu().bank5_vram()[kSvTvFlag - 0x4000] = kScrWelcome.tv;
                    const uint32_t before = units;
                    units += step;
                    if (commit_at && units == commit_at) commit();
                    if (Emulator::warm_start_recipe_tick(e, before, units)) checkpoints.push_back(units);
                    if (!first_key && e.keyboard().auto_typing()) first_key = units;
                    if (!done_at && e.warm_start_recipe_done()) done_at = units;
                }
            }
        };
        {
            Cmt c(false); c.loading();
            c.run(2400 + 60 * 6, 0);
            check("WSR-CMT-01",
                  "a machine that is LOADING at T0 (overlay off, NR 0x03 config mode set, "
                  "the welcome screen held calm from before T0) gets no checkpoint at T0 "
                  "and no key over the next 60 frames",
                  c.checkpoints.empty() && c.first_key == 0,
                  det("%zu checkpoints, first key at units %u", c.checkpoints.size(), c.first_key));
        }
        {
            Cmt c(false); c.loading();
            c.run(5400, 2832);   // the commit lands on frame 472 (units 2832)
            // kMenu gives up when after - phase_start > 2400 units: phase_start is the
            // checkpoint (2832), so the first such tick is 2832 + 2406 = 5238, not T0 + 2406
            check("WSR-CMT-02",
                  "the firmware commits at frame 472: the checkpoint comes at that frame, once, "
                  "no key is queued before it, and kMenu's give-up is counted from the "
                  "checkpoint (units 5238), not from T0",
                  c.checkpoints == std::vector<uint32_t>{2832} && c.first_key >= 2832 &&
                      c.done_at == 5238,
                  det("%zu checkpoints (first %u), first key %u, done at %u", c.checkpoints.size(),
                      c.checkpoints.empty() ? 0u : c.checkpoints[0], c.first_key, c.done_at));
        }
        {
            Cmt c(false); c.loading();
            c.run(5000, 0);
            std::string why;
            const bool resident = c.e.nextzxos_resident(why);
            check("WSR-CMT-03",
                  "a machine that never commits is given up at frame 800 (units 4800, T0 plus "
                  "one per-state budget): one checkpoint there, the recipe done and waiting for "
                  "the commit, no key ever queued, and the residency check refuses naming the "
                  "missing machine-type commit",
                  c.checkpoints == std::vector<uint32_t>{4800} && c.done_at == 4800 &&
                      c.first_key == 0 && c.e.warm_start_recipe_waiting_for() ==
                          "the firmware to commit a machine type (NextREG 0x03)" &&
                      !resident &&
                      why.find("NextREG 0x03 config mode is still set - no firmware committed a "
                               "machine type") != std::string::npos,
                  det("%zu checkpoints, done at %u, key %u, '%s'", c.checkpoints.size(), c.done_at,
                      c.first_key, why.c_str()));
        }
        {
            Cmt c(false);
            c.e.mmu().set_boot_rom_enabled(true);   // the IPL has not handed over yet
            c.e.nextreg().apply_nr_03_config_mode_transition(7);
            c.run(2400 + 600, 0);
            check("WSR-CMT-04",
                  "with the boot-ROM overlay still active at T0 (the IPL never handed over) the "
                  "checkpoint is T0 itself, so the residency check refuses at frame 400 as "
                  "before: only 'overlay off, config mode set' counts as loading",
                  c.checkpoints == std::vector<uint32_t>{2400},
                  det("%zu checkpoints, first %u", c.checkpoints.size(),
                      c.checkpoints.empty() ? 0u : c.checkpoints[0]));
        }
        {
            Cmt c(true); c.loading();
            c.run(5000, 0);
            check("WSR-CMT-05",
                  "the commit deadline is emulated time: at 60 Hz a machine that never commits "
                  "is given up at frame 960 (units 4800), not 800",
                  c.checkpoints == std::vector<uint32_t>{4800} &&
                      c.checkpoints[0] / Emulator::warm_start_frame_units(true) == 960,
                  det("%zu checkpoints, first %u", c.checkpoints.size(),
                      c.checkpoints.empty() ? 0u : c.checkpoints[0]));
        }
        {
            Cmt c(false); c.loading();
            c.run(4800 + 6, 4800);   // the commit lands on the deadline's own tick
            check("WSR-CMT-06",
                  "a commit that lands on the deadline's own frame (units 4800) is taken as "
                  "committed: the recipe goes on (still waiting for the welcome or menu, a key "
                  "queued) instead of giving up",
                  c.checkpoints == std::vector<uint32_t>{4800} && !c.e.warm_start_recipe_done() &&
                      c.first_key != 0 &&
                      c.e.warm_start_recipe_waiting_for() ==
                          "the welcome program or the menu to be idle",
                  det("%zu checkpoints, done %d, first key %u", c.checkpoints.size(),
                      c.e.warm_start_recipe_done() ? 1 : 0, c.first_key));
        }
    }

    {   // the refusal line at the commit deadline names the wait, in emulated time
        auto never = [&](bool hz60) {
            Emulator e;
            make_next(e);
            if (hz60) {
                e.nextreg().write(0x05, 0x04);   // 60 Hz, pending until the frame edge commits it
                e.run_frame();
            }
            e.mmu().set_boot_rom_enabled(false);
            e.nextreg().apply_nr_03_config_mode_transition(7);
            const uint32_t step = Emulator::warm_start_frame_units(hz60);
            for (uint32_t u = 2400 - step; u < 5000; u += step) Emulator::warm_start_recipe_tick(e, u, u + step);
            return e.warm_start_refusal_message(hz60 ? 960 : 800, "why");
        };
        Emulator plain;
        make_next(plain);
        const std::string m50 = never(false);
        const std::string m60 = never(true);
        const std::string none = plain.warm_start_refusal_message(400, "why");
        check("WSR-CMT-08",
              "when the recipe gave up waiting for the commit the refusal line says the "
              "recorder waited from frame 400 (50 Hz) or 480 (60 Hz) and no clause appears otherwise",
              m50 == "warm start: after 800 frames of boot, why (the recorder waited from "
                     "frame 400 for the firmware to commit one). Not recording; this load "
                     "falls back to the synthetic machine." &&
                  m60 == "warm start: after 960 frames of boot, why (the recorder waited from "
                         "frame 480 for the firmware to commit one). Not recording; this load "
                         "falls back to the synthetic machine." &&
                  none.find("waited") == std::string::npos,
              m50 + " | " + m60 + " | " + none);
    }

    {   // the stepped recording (prepare_warm_start) gives up waiting for the commit
        // WSR-CMT-09: the refusal it logs is the merged wording, with the wait clause.
        auto rec = std::make_unique<Emulator>();
        make_next(*rec);
        rec->mmu().set_boot_rom_enabled(false);
        rec->nextreg().apply_nr_03_config_mode_transition(7);   // overlay off, config mode set: nothing commits
        Emulator host;
        make_next(host);
        host.set_warm_start_recorder_for_test(std::move(rec));
        LogTap tap(Log::emulator());
        Emulator::WarmStartProgress p;
        uint32_t calls = 0;
        do {
            p = host.prepare_warm_start(50);
        } while (p.status == Emulator::WarmStartProgress::Status::Recording && ++calls < 100);
        check("WSR-CMT-09",
              "a stepped recording that never sees the machine-type commit is refused at the "
              "commit deadline (frame 800) with the line naming the wait: 'after 800 frames of "
              "boot' and 'the recorder waited from frame 400', once",
              p.status == Emulator::WarmStartProgress::Status::Unavailable &&
                  tap.count("after 800 frames of boot") == 1 &&
                  tap.count("the recorder waited from frame 400 for the firmware to commit one") == 1,
              det("status=%d at-800=%d waited=%d", static_cast<int>(p.status),
                  tap.count("after 800 frames of boot"),
                  tap.count("the recorder waited from frame 400")));
    }

    // ── GH #481 follow-up: the recipe drives on the machine's state ──
    {
        auto K = [](int r, int c) { return r * 8 + c; };
        (void)K;
        {   // A welcome that draws slowly (the minimal card's is up ~70 frames
            // later than the distro card's): nothing is pressed until it waits.
            Emulator e; FakeZxos z; z.welcome_ready = 470;
            const FakeZxos::S end = run_fake(e, z, 1500);
            check("WSR-RDY-01",
                  "a welcome that is up at frame 470, not 400, still reaches the "
                  "Command Line and the executing statement: no key was pressed "
                  "while the machine was busy, SPACE was sent once",
                  end == FakeZxos::EXEC && e.warm_start_recipe_done() && z.ignored == 0 &&
                      z.spaces == 1,
                  det("end=%d ignored=%d spaces=%d", static_cast<int>(end), z.ignored, z.spaces));
        }
        {   // A welcome program that is resident but still drawing (the PC moves).
            Emulator e; FakeZxos z; z.welcome_draw = 30;
            const FakeZxos::S end = run_fake(e, z, 1500);
            check("WSR-RDY-17",
                  "a welcome that is resident (PROG != VARS) but still drawing gets no "
                  "SPACE until it has been idle: the key is not lost to the drawing",
                  end == FakeZxos::EXEC && z.ignored == 0 && z.spaces == 1,
                  det("end=%d ignored=%d spaces=%d", static_cast<int>(end), z.ignored, z.spaces));
        }
        {   // 60 Hz: the same machine measured in frames of 5 units.
            Emulator e; FakeZxos z; z.hz60 = true; z.welcome_ready = 480; z.menu_lag = 40;
            const FakeZxos::S end = run_fake(e, z, 2000);
            check("WSR-RDY-02",
                  "at 60 Hz (welcome at frame 480, a slower menu) the recipe also reaches "
                  "the executing statement with no key pressed while busy",
                  end == FakeZxos::EXEC && e.warm_start_recipe_done() && z.ignored == 0,
                  det("end=%d ignored=%d", static_cast<int>(end), z.ignored));
        }
        {   // NextZXOS's own welcome disabled: boots to the menu, SPACE would open page 2.
            Emulator e; FakeZxos z; z.welcome_off = true; z.welcome_ready = 380;
            const FakeZxos::S end = run_fake(e, z, 1500);
            check("WSR-RDY-03",
                  "with the welcome disabled (a card that boots to the menu) the recipe "
                  "never sends SPACE and reaches the executing statement",
                  end == FakeZxos::EXEC && e.warm_start_recipe_done() && z.spaces == 0 &&
                      z.ignored == 0,
                  det("end=%d spaces=%d ignored=%d", static_cast<int>(end), z.spaces, z.ignored));
        }
        {   // A machine that never gets there: the recipe gives up, pressing nothing.
            Emulator e; FakeZxos z; z.welcome_ready = 0;
            run_fake(e, z, 1500);
            check("WSR-RDY-04",
                  "a machine that never reaches the welcome or the menu makes the recipe "
                  "give up after its budget, having pressed nothing, and name what it "
                  "was waiting for",
                  e.warm_start_recipe_done() && z.seq.empty() && z.frame < 1500 &&
                      e.warm_start_recipe_waiting_for().find("welcome program or the menu") !=
                          std::string::npos,
                  det("frame=%d keys=%zu", z.frame, z.seq.size()));
        }
        {   // A custom menu whose second item is not the Command Line.
            Emulator e; FakeZxos z; z.calculator_second = true;
            const FakeZxos::S end = run_fake(e, z, 1500);
            check("WSR-RDY-05",
                  "a menu whose second item is not the Command Line makes the recipe give "
                  "up waiting for the Command Line (the capture check then refuses)",
                  end == FakeZxos::CALC && e.warm_start_recipe_done() &&
                      e.warm_start_recipe_waiting_for().find("Command Line") !=
                          std::string::npos,
                  det("end=%d waiting=%s", static_cast<int>(end),
                      e.warm_start_recipe_waiting_for().c_str()));
        }
    }

    // ── A recipe that gave up is never recorded, however the machine looks ──
    {
        {   // The second menu item is a program that keeps running, not the Command Line.
            Emulator e; FakeZxos z; z.program_second = true;
            const FakeZxos::S end = run_fake(e, z, 1500);
            std::string cap, acc;
            const bool crit_ok = e.warm_start_capture_ready(cap);
            const bool acceptable = e.warm_start_recording_acceptable(acc);
            check("WSR-GUP-01",
                  "a customised menu whose second item runs a program: the recipe gives up "
                  "waiting for the Command Line, and the recording is refused naming the recipe",
                  end == FakeZxos::PROGRAM && e.warm_start_recipe_gave_up() && !acceptable &&
                      acc.find("recipe gave up") != std::string::npos &&
                      e.warm_start_recipe_waiting_for().find("Command Line") != std::string::npos,
                  det("end=%d gave_up=%d acceptable=%d why=%s", static_cast<int>(end),
                      e.warm_start_recipe_gave_up() ? 1 : 0, acceptable ? 1 : 0, acc.c_str()));
            check("WSR-GUP-02",
                  "...and that machine does satisfy the capture criterion by itself (a running "
                  "statement), which is why the criterion cannot be what decides",
                  crit_ok, cap);
        }
        {   // The control: the recipe finishes on the stock menu and the recording is accepted.
            Emulator e; FakeZxos z;
            const FakeZxos::S end = run_fake(e, z, 1500);
            std::string why;
            const bool acceptable = e.warm_start_recording_acceptable(why);
            check("WSR-GUP-03",
                  "a recipe that reaches its typed statement is not a gave-up recipe, and "
                  "its recording is accepted",
                  end == FakeZxos::EXEC && !e.warm_start_recipe_gave_up() && acceptable, why);
        }
        {   // A recipe that gave up in an earlier phase is refused too.
            Hold h; h.on(kScrMenu, 12);
            h.until_done({0x0C8F, 0x5BE7, 0x5CCB, 0x5CCB, 0xFF, 0x0078, 0x01}, 1500);
            std::string why;
            check("WSR-GUP-04",
                  "a recipe that gave up waiting for the menu after the cursor key is refused",
                  h.e.warm_start_recipe_gave_up() && !h.e.warm_start_recording_acceptable(why) &&
                      why.find("recipe gave up") != std::string::npos,
                  why);
        }
        {   // The recorder itself uses the verdict: prepare_warm_start() refuses a gave-up recipe.
            auto rec = std::make_unique<Emulator>();
            FakeZxos z; z.program_second = true;
            run_fake(*rec, z, 1500);
            std::string cap;
            const bool crit_ok = rec->warm_start_capture_ready(cap);
            const bool gave_up = rec->warm_start_recipe_gave_up();
            Emulator host;
            {   // A mounted (fake) card, as WSR-RES-07: a recording that was accepted would
                // come back Ready and be cached, so status and cache can tell a refusal apart.
                EmulatorConfig hc;
                hc.type = MachineType::ZXN_ISSUE2;
                hc.rewind_buffer_frames = 0;
                hc.sd_card_image = g_dir + "/gup05-card.img";
                std::vector<uint8_t> zeroes(1024 * 1024, 0);
                std::ofstream f(hc.sd_card_image, std::ios::binary | std::ios::trunc);
                f.write(reinterpret_cast<const char*>(zeroes.data()),
                        static_cast<std::streamsize>(zeroes.size()));
                f.close();
                host.init(hc);
            }
            host.set_warm_start_recorder_for_test(std::move(rec));
            auto count_files = [] {
                std::error_code fec;
                size_t n = 0;
                for (auto it = std::filesystem::directory_iterator(warm_start::cache_dir(), fec);
                     !fec && it != std::filesystem::directory_iterator(); it.increment(fec)) ++n;
                return n;
            };
            {   // an empty cache directory, so a stored recording adds a file the count can see
                std::error_code rec_ec;
                std::filesystem::remove_all(warm_start::cache_dir(), rec_ec);
            }
            const size_t files_before = count_files();
            LogTap tap(Log::emulator());
            const Emulator::WarmStartProgress p = host.prepare_warm_start(50);
            const size_t files_after = count_files();
            check("WSR-GUP-05",
                  "a recorder whose recipe gave up on a machine that satisfies the capture "
                  "criterion is refused by prepare_warm_start() naming the recipe, and no cache "
                  "file is written",
                  gave_up && crit_ok &&
                      p.status == Emulator::WarmStartProgress::Status::Unavailable &&
                      tap.count("the recording recipe gave up") == 1 &&
                      files_after == files_before,
                  det("gave_up=%d crit=%d status=%d gave-up-lines=%d files=%zu->%zu", gave_up ? 1 : 0,
                      crit_ok ? 1 : 0, static_cast<int>(p.status),
                      tap.count("the recording recipe gave up"), files_before, files_after));
        }
        {   // A recipe that finished is still held to the capture criterion.
            Emulator e; FakeZxos z;
            const FakeZxos::S end = run_fake(e, z, 1500);
            std::string ok_why;
            const bool ok_before = e.warm_start_recording_acceptable(ok_why);
            e.mmu().bank5_vram()[kSvTvFlag - 0x4000] |= 0x01;   // output now goes to the lower screen
            std::string why;
            const bool acceptable = e.warm_start_recording_acceptable(why);
            check("WSR-GUP-06",
                  "a recipe that finished, on a machine that then fails a capture clause "
                  "(TV_FLAG bit 0 set), is refused naming that clause",
                  end == FakeZxos::EXEC && !e.warm_start_recipe_gave_up() && ok_before &&
                      !acceptable && why.find("TV_FLAG") != std::string::npos,
                  det("end=%d ok_before=%d acceptable=%d why=%s", static_cast<int>(end),
                      ok_before ? 1 : 0, acceptable ? 1 : 0, why.c_str()));
        }
    }

    // ── GH #481 follow-up: every clause of the recipe's state tests is pinned ──
    {
        using H = Hold;
        auto none = [](const Hold& h) { return h.seq.empty(); };
        {   // The SP half of the idle test: a screen change at the SAME PC.
            H h; h.on(kScrWelcome, 30);
            const bool space_only = h.seq == std::vector<std::vector<int>>{H::space()};
            h.on(kScrMenu, 8);   // the SP moved: eight idle frames must be counted afresh
            const bool waited = h.seq == std::vector<std::vector<int>>{H::space()};
            h.on(kScrMenu, 2);
            check("WSR-RDY-06",
                  "a screen change at the same PC where only SP moves (welcome FF3F to "
                  "menu 5BF3, as on the real machine) restarts the idle count: DOWN waits "
                  "eight more frames",
                  space_only && waited && h.seq.size() == 2 && h.seq[1] == H::down(),
                  det("keys=%zu", h.seq.size()));
        }
        {   // SPACE only while the welcome program is resident.
            H h; h.on({0x0C8F, 0x5BE7, 0x5CCB, 0x5CCB, 0xFF, 0x0078, 0x01}, 60);
            check("WSR-RDY-07",
                  "a calm screen that is neither the welcome (PROG == VARS) nor the menu "
                  "gets no SPACE (on the menu it would open page 2)",
                  none(h), det("keys=%zu", h.seq.size()));
        }
        {   // A welcome that swallows the first SPACE gets a second one later.
            H h; h.on(kScrWelcome, 80);
            check("WSR-RDY-08",
                  "a welcome that is still resident long after SPACE (the first one "
                  "swallowed) is sent SPACE again, once, about 50 frames later",
                  h.seq == std::vector<std::vector<int>>{H::space(), H::space()},
                  det("keys=%zu", h.seq.size()));
        }
        {   // The four clauses of the menu test, one screen each.
            H e1; e1.on({0x0C8F, 0x5BF3, 0x5CCB, 0x5CCB, 0xFF, 0x0000, 0x20}, 40);
            check("WSR-RDY-09",
                  "a calm screen like the menu but with ERR_NR $FF gets no cursor key",
                  none(e1), det("keys=%zu", e1.seq.size()));
            H e2; e2.on({0x0C8F, 0x5BF3, 0x5CCB, 0x5CCB, 0x2F, 0x0078, 0x20}, 40);
            check("WSR-RDY-10",
                  "a calm screen like the menu but with PPC $0078 gets no cursor key",
                  none(e2), det("keys=%zu", e2.seq.size()));
            H e3; e3.on({0x0C8F, 0x5BF3, 0x5CCB, 0x5CCB, 0x2F, 0x0000, 0x21}, 40);
            check("WSR-RDY-11",
                  "a calm screen like the menu but with TV_FLAG $21 (the Command Line, "
                  "not the menu) gets no cursor key",
                  none(e3), det("keys=%zu", e3.seq.size()));
            H e4; e4.on({0x0C8F, 0x5BF3, 0x5DFA, 0x8688, 0x2F, 0x0000, 0x20}, 60);
            bool no_down = true;
            for (const auto& k : e4.seq) if (k == H::down()) no_down = false;
            check("WSR-RDY-12",
                  "a calm screen like the menu but with a BASIC program resident gets "
                  "SPACE and never the cursor key",
                  no_down && !e4.seq.empty() && e4.seq[0] == H::space(),
                  det("keys=%zu", e4.seq.size()));
        }
        {   // The Command Line test: ENTER lost, so the menu is still up.
            H h; h.on(kScrMenu, 130);
            check("WSR-RDY-13",
                  "when ENTER was lost and the menu is still idle (TV_FLAG $20) the "
                  "statement is not typed into it",
                  h.seq == std::vector<std::vector<int>>{H::down(), H::enter()},
                  det("keys=%zu", h.seq.size()));
            H g; g.on(kScrMenu, 60);
            g.on({0x0C8F, 0x5BF9, 0x5CCB, 0x5CCB, 0xFF, 0x0000, 0x21}, 40);
            check("WSR-RDY-14",
                  "a Command-Line-like screen (TV_FLAG $21) with ERR_NR $FF is not the "
                  "Command Line: nothing is typed",
                  g.seq == std::vector<std::vector<int>>{H::down(), H::enter()},
                  det("keys=%zu", g.seq.size()));
        }
        // Termination: with no overall cap, only each state's own budget ends a
        // stuck recording. Each state is held stuck and must give up, bounded.
        auto count = [](const Hold& h, const std::vector<int>& k) {
            int n = 0; for (const auto& x : h.seq) if (x == k) ++n; return n; };
        {
            H h; const int n = h.until_done(kScrWelcome, 1500);
            check("WSR-RDY-18",
                  "a resident welcome that never takes SPACE ends the recipe within the "
                  "budget (about 400 frames), done, waiting for the welcome or the menu, "
                  "with a bounded number of SPACE re-sends",
                  h.e.warm_start_recipe_done() && n <= 410 && count(h, H::space()) <= 9 &&
                      h.e.warm_start_recipe_waiting_for().find("welcome program or the menu") !=
                          std::string::npos,
                  det("frames=%d spaces=%d", n, count(h, H::space())));
        }
        {
            H h; h.on(kScrMenu, 12);   // DOWN is sent, then nothing the menu recognises comes back
            const int n = h.until_done({0x0C8F, 0x5BE7, 0x5CCB, 0x5CCB, 0xFF, 0x0078, 0x01}, 1500);
            check("WSR-RDY-19",
                  "a machine that never returns to the idle menu after the cursor key ends "
                  "the recipe within the budget, naming the menu",
                  h.e.warm_start_recipe_done() && n <= 410 &&
                      h.e.warm_start_recipe_waiting_for().find("cursor key") != std::string::npos &&
                      h.seq == std::vector<std::vector<int>>{H::down()},
                  det("frames=%d keys=%zu", n, h.seq.size()));
        }
        {
            H h; h.on(kScrMenu, 60);   // DOWN and ENTER sent; the menu stays up
            const int n = h.until_done(kScrMenu, 1500);
            check("WSR-RDY-20",
                  "a menu that stays up after ENTER ends the recipe within the budget, "
                  "naming the Command Line, without typing the statement",
                  h.e.warm_start_recipe_done() && n <= 410 &&
                      h.e.warm_start_recipe_waiting_for().find("Command Line") != std::string::npos &&
                      h.seq == std::vector<std::vector<int>>{H::down(), H::enter()},
                  det("frames=%d keys=%zu", n, h.seq.size()));
        }
        {
            H h; h.on(kScrMenu, 60); h.on(kScrCmdLine, 170);   // the statement is typed
            const int n = h.until_done(kScrCmdLine, 1500);     // and never executes
            check("WSR-RDY-21",
                  "a statement that never executes ends the recipe within the budget, "
                  "naming the statement",
                  h.e.warm_start_recipe_done() && n <= 410 && h.seq.size() == 17 &&
                      h.e.warm_start_recipe_waiting_for().find("typed statement") != std::string::npos,
                  det("frames=%d keys=%zu", n, h.seq.size()));
        }
        {   // Command Line sysvars with a BASIC program resident: not the Command Line.
            H h; h.on(kScrMenu, 60);
            h.on({0x0C8F, 0x5BF9, 0x5DFA, 0x8688, 0x2F, 0x0000, 0x21}, 40);
            check("WSR-RDY-22",
                  "the Command Line sysvars with a BASIC program resident are not the "
                  "Command Line: nothing is typed",
                  h.seq == std::vector<std::vector<int>>{H::down(), H::enter()},
                  det("keys=%zu", h.seq.size()));
        }
        {   // Command Line sysvars with PPC != 0.
            H h; h.on(kScrMenu, 60);
            h.on({0x0C8F, 0x5BF9, 0x5CCB, 0x5CCB, 0x2F, 0x0078, 0x21}, 40);
            check("WSR-RDY-23",
                  "the Command Line sysvars with PPC $0078 are not the Command Line: "
                  "nothing is typed",
                  h.seq == std::vector<std::vector<int>>{H::down(), H::enter()},
                  det("keys=%zu", h.seq.size()));
        }
        {   // The statement test: executing means ERR_NR $FF AND PPC $FFFE.
            auto typed = [](Hold& h) { h.on(kScrMenu, 60); h.on(kScrCmdLine, 170); };
            Hold a; typed(a);
            a.on({0x0C8F, 0xFF4D, 0x5CCB, 0x5CCB, 0xFF, 0x0078, 0x00}, 40);
            check("WSR-RDY-15",
                  "ERR_NR $FF with PPC a program line is not a typed statement "
                  "executing: the recipe is not done",
                  a.seq.size() == 17 && !a.e.warm_start_recipe_done(),
                  det("keys=%zu done=%d", a.seq.size(), a.e.warm_start_recipe_done() ? 1 : 0));
            Hold b; typed(b);
            b.on({0x0C8F, 0xFF4D, 0x5CCB, 0x5CCB, 0x19, 0xFFFE, 0x00}, 40);
            check("WSR-RDY-16",
                  "PPC $FFFE with ERR_NR $19 (a report in the edit line) is not a "
                  "statement executing: the recipe is not done",
                  b.seq.size() == 17 && !b.e.warm_start_recipe_done(),
                  det("keys=%zu done=%d", b.seq.size(), b.e.warm_start_recipe_done() ? 1 : 0));
        }
    }

    // ── Residency criterion ──────────────────────────────────────────
    {
        // A 48K machine: refused at the first question, because there is no
        // firmware to record and the mechanism must say so rather than
        // quietly doing nothing.
        Emulator emu48;
        EmulatorConfig c48;
        c48.type = MachineType::ZX48K;
        c48.rewind_buffer_frames = 0;
        emu48.init(c48);
        std::string why;
        // EXACT equality, and that is the fix for a real defect in this row.
        // It used to assert `why.find("Next")`, which THREE of the four
        // refusal messages satisfy — "NextREG 0x03 config mode is still set"
        // and "no NextZXOS ROM found…" both contain "Next" — so deleting the
        // machine-type early-return from nextzxos_resident() left the row
        // green (found by the independent review). Only check 1 can produce
        // this string, so only check 1 can satisfy the row.
        check("WSR-RES-01",
              "a non-Next machine is refused BY THE MACHINE-TYPE CHECK, not by a "
              "later one that happens to mention Next",
              !emu48.nextzxos_resident(why) && why == "not a Next machine", why);
        // `ensure_warm_start_state()` returns a bare bool and gives the same
        // `false` from the machine-type guard, the no-SD guard and a failed
        // recording — so the RETURN VALUE alone cannot say which one spoke,
        // and this fixture (a 48K with no SD image) trips two of them. The
        // guards do differ in what they LOG, so read that: same
        // ringbuffer-sink mechanism as log_gate_test / log_test.
        //
        // Asserted in BOTH directions. The positive alone would still pass
        // with the machine-type guard deleted if some later line happened to
        // contain the needle; requiring the no-SD line to be ABSENT is what
        // pins "declined here, and did not fall through".
        {
            LogTap tap(Log::emulator());
            const bool declined = !emu48.ensure_warm_start_state();
            check("WSR-RES-03",
                  "ensure_warm_start_state() declines on a non-Next BY THE "
                  "MACHINE-TYPE GUARD, not by the no-SD guard behind it",
                  declined && tap.count(kWhyMachineType) == 1 &&
                      tap.count(kWhyNoSdImage) == 0,
                  det("machine-type=%d no-sd=%d", tap.count(kWhyMachineType),
                      tap.count(kWhyNoSdImage)));

            // …AT `debug`, and that is a claim about the SEVERITY, which no
            // other row makes. WSR-RES-03 above pins the TEXT, and passes
            // whatever level the line goes out at — an independent review
            // promoted `debug` to `warn` and the whole suite stayed green.
            //
            // The level is a decision, not an accident (GH #234 by-default):
            // a non-Next is not refusing anything, because it never had
            // firmware to record and the user never asked for one. Since
            // EVERY `--load` now comes through this guard, a `warn` here
            // would print on every 48K/128K/+3 run for ever, which is how a
            // log stops being read — while the other six declines, which ARE
            // refusals, are `error` precisely so they get read. Pinned in
            // both directions: promoting it puts the line in the warn bucket
            // and empties the debug one, so either half of the assertion
            // catches the change on its own.
            check("WSR-RES-09",
                  "…and it declines at DEBUG severity, not as a warning or an "
                  "error — a legacy machine is not refusing anything",
                  tap.count_at(spdlog::level::debug, kWhyMachineType) == 1 &&
                      tap.count_at(spdlog::level::warn, kWhyMachineType) == 0 &&
                      tap.count_at(spdlog::level::err, kWhyMachineType) == 0,
                  det("debug=%d warn=%d err=%d",
                      tap.count_at(spdlog::level::debug, kWhyMachineType),
                      tap.count_at(spdlog::level::warn, kWhyMachineType),
                      tap.count_at(spdlog::level::err, kWhyMachineType)));
        }

        // A Next that never booted. Its boot-ROM overlay is off and its
        // config mode is clear — the two questions a firmware-less machine
        // answers exactly as a booted one does (Emulator::init() commits
        // NR 0x03 itself on this path, GH #226) — so this row is the one
        // that proves the criterion does not stop there.
        Emulator emun;
        EmulatorConfig cn;
        cn.type = MachineType::ZXN_ISSUE2;
        cn.rewind_buffer_frames = 0;
        emun.init(cn);
        why.clear();
        const bool resident = emun.nextzxos_resident(why);
        // The fragment is unique to check 3: no other refusal message contains
        // "no NextZXOS ROM found in SRAM pages". Asserting the bare word
        // "NextZXOS" would be the WSR-RES-01 bug in the other direction.
        check("WSR-RES-02",
              "a Next that never booted is refused BY THE MARKER SEARCH, although "
              "the two firmware-less checks pass",
              !resident &&
                  why.find("no NextZXOS ROM found in SRAM pages") != std::string::npos,
              why);
        // Both checks 1 and 2 must have PASSED for check 3 to be the one
        // that spoke — that is the whole point of the row (a firmware-less
        // machine answers them exactly as a booted one does, GH #226), so
        // assert it directly instead of inferring it from the message.
        check("WSR-RES-06",
              "and it is refused DESPITE the boot-ROM overlay being off and "
              "config mode clear — the two questions a never-booted Next answers "
              "like a booted one (GH #226)",
              !emun.mmu().boot_rom_enabled() && !emun.nextreg().nr_03_config_mode());

        // The mirror image of WSR-RES-03: a Next (so the machine-type guard
        // cannot speak) with no SD image.
        {
            LogTap tap(Log::emulator());
            const bool declined = !emun.ensure_warm_start_state();
            check("WSR-RES-04",
                  "ensure_warm_start_state() declines with no SD image BY THE "
                  "NO-SD GUARD, and the machine-type guard stays silent",
                  declined && tap.count(kWhyNoSdImage) == 1 &&
                      tap.count(kWhyMachineType) == 0,
                  det("no-sd=%d machine-type=%d", tap.count(kWhyNoSdImage),
                      tap.count(kWhyMachineType)));

            // "Every time" is a claim about the SECOND call, so count it.
            // A bare `!declined` twice would also pass if the second call
            // short-circuited somewhere else entirely — which is exactly what
            // the per-image failure latch does for the recording path, and
            // must NOT do here (no SD image is not a verdict about a card).
            const bool again = !emun.ensure_warm_start_state();
            check("WSR-RES-05",
                  "a machine with no SD image declines through the SAME guard "
                  "every time, not via a latched verdict",
                  again && tap.count(kWhyNoSdImage) == 2,
                  det("no-sd=%d over two calls", tap.count(kWhyNoSdImage)));
        }
    }

    // ── The third decline: a recording that was attempted and FAILED ──
    //
    // The one path of the three that actually boots. A readable file that is
    // not a NextZXOS card gets past the machine-type and no-SD guards and past
    // the digest, so the recording (begin_warm_start_recording(), stepped by
    // prepare_warm_start()) really runs: a fresh Emulator, 400 frames of firmware
    // that finds nothing, and `nextzxos_resident()` refusing at T0. That is the case GH #234 must never cache — a machine that
    // looks booted and is not — so it is worth the ~seconds it costs here.
    {
        const std::string fake_sd = g_dir + "/not-a-nextzxos-card.img";
        {   // 1 MiB of zeroes: big enough that sector reads stay in range,
            // empty enough that no ROM can be extracted from it.
            std::vector<uint8_t> zeroes(1024 * 1024, 0);
            std::ofstream f(fake_sd, std::ios::binary | std::ios::trunc);
            f.write(reinterpret_cast<const char*>(zeroes.data()),
                    static_cast<std::streamsize>(zeroes.size()));
        }
        std::filesystem::remove_all(warm_start::cache_dir(), ec);

        Emulator emuf;
        EmulatorConfig cf;
        cf.type = MachineType::ZXN_ISSUE2;
        cf.rewind_buffer_frames = 0;
        cf.sd_card_image = fake_sd;
        emuf.init(cf);

        LogTap tap(Log::emulator());
        const bool declined = !emuf.ensure_warm_start_state();
        const bool cached = std::filesystem::exists(warm_start::cache_path(0));
        check("WSR-RES-07",
              "a card with no firmware on it declines AFTER A REAL BOOT — named "
              "as such, past the machine-type and no-SD guards — and caches nothing",
              declined && tap.count(kWhyNotRecorded) == 1 &&
                  tap.count(kWhyMachineType) == 0 && tap.count(kWhyNoSdImage) == 0 &&
                  !cached,
              det("not-recorded=%d machine-type=%d no-sd=%d cached=%d",
                  tap.count(kWhyNotRecorded), tap.count(kWhyMachineType),
                  tap.count(kWhyNoSdImage), cached ? 1 : 0));

        // GH #481: the refusal comes from the residency check at the recipe's
        // first point (frame 400, plan D8), not from the capture criterion
        // after the whole ~760-frame recipe. Both log "Not recording", so the
        // row names the text only the first can produce.
        check("WSR-RES-10",
              "…and a card with no firmware is refused by the residency check at "
              "frame 400 (\"after 400 frames of boot\"), not after the whole recipe "
              "by the capture criterion",
              tap.count("after 400 frames of boot") == 1 &&
                  tap.count("could not be brought to its Command Line") == 0,
              det("at-400=%d capture-criterion=%d", tap.count("after 400 frames of boot"),
                  tap.count("could not be brought to its Command Line")));

        check("WSR-CMT-07",
              "the zero card's frame-400 refusal (overlay still active, nothing was "
              "waited for) carries no 'the recorder waited' clause",
              tap.count("waited from frame") == 0 && tap.count("after 400 frames of boot") == 1,
              det("clause=%d", tap.count("waited from frame")));

        // The per-IMAGE failure latch, which is the opposite of WSR-RES-05's
        // claim and deliberately so: "no SD image" is not a verdict about a
        // card and must be re-asked, but "this card cannot produce a NextZXOS"
        // is, and re-asking it costs another 500-frame boot on every load.
        const bool again = !emuf.ensure_warm_start_state();
        check("WSR-RES-08",
              "and the verdict is latched for that image — a second call declines "
              "without booting again",
              again && tap.count(kWhyNotRecorded) == 1,
              det("not-recorded=%d over two calls", tap.count(kWhyNotRecorded)));

        // The latch must not make the fallback SILENT. Counted across both
        // calls rather than merely "present after the second": the first call
        // must NOT emit it (it boots and reports the boot's own failure) and
        // the second must, so `== 1` over two calls is the only value that
        // says the announcement tracks the fallback one-for-one. A row
        // asserting only `>= 1` would pass on an implementation that printed
        // it on every call including the one that really did the work.
        check("WSR-LATCH-01",
              "a latched refusal is ANNOUNCED on the load that inherits it — once, "
              "and not on the call that took the verdict",
              tap.count(kWhyLatched) == 1,
              det("latched=%d over two calls", tap.count(kWhyLatched)));

        // And it keeps saying so: the third load is as silent-if-unfixed as
        // the second, so the count must keep step with the number of loads.
        const bool third = !emuf.ensure_warm_start_state();
        check("WSR-LATCH-02",
              "…and on every later load, not only the first one after the verdict",
              third && tap.count(kWhyLatched) == 2,
              det("latched=%d over three calls", tap.count(kWhyLatched)));

        // GH #93 — a card change lifts the latch. Re-inserting the SAME path is
        // the case that discriminates: the latch is keyed on the path, so a
        // different path would be re-asked whether or not it was cleared. The
        // user may have rewritten that file (say, copied a NextZXOS onto it);
        // the card in the slot gets asked again, which costs this one boot.
        const std::string swap_why = emuf.change_sd_card({fake_sd, false});
        const bool fourth = !emuf.ensure_warm_start_state();
        check("WSR-SWAP-02",
              "a card change lifts the per-image latch: the same card re-inserted "
              "is BOOTED again, not refused unasked",
              swap_why.empty() && fourth && tap.count(kWhyNotRecorded) == 2 &&
                  tap.count(kWhyLatched) == 2,
              det("why='%s' not-recorded=%d latched=%d", swap_why.c_str(),
                  tap.count(kWhyNotRecorded), tap.count(kWhyLatched)));
    }

    // ── The feature is the BEHAVIOUR, not an option ──────────────────
    //
    // There is no enable flag to pass, so the row cannot assert one is
    // honoured; what it asserts is that the seam is reached WITHOUT one.
    // `Emulator::load_nex()` on a Next with no SD image must report the no-SD
    // decline — which only ensure_warm_start_state() emits, and which only
    // runs if init_for_load_from_file() went looking for a recording. Restore
    // the `if (!config_.warm_start) return init(config_);` gate this change
    // removed and the line is never printed, so the row dies.
    //
    // No SD image is what makes it offline: the machine declines immediately
    // instead of booting 500 frames of firmware that is not there.
    {
        const std::string nex = g_dir + "/min.nex";
        const bool built = write_min_nex(nex);

        Emulator emud;
        EmulatorConfig cd;
        cd.type = MachineType::ZXN_ISSUE2;
        cd.rewind_buffer_frames = 0;
        cd.load_file = nex;          // as --load sets it
        emud.init(cd);

        LogTap tap(Log::emulator());
        const bool loaded = emud.load_nex(nex);
        check("WSR-DEF-01",
              "a .nex load reaches the warm-start path with NO FLAG SET — the "
              "feature is the behaviour, not an option",
              built && loaded && tap.count(kWhyNoSdImage) == 1,
              det("built=%d loaded=%d no-sd=%d", built ? 1 : 0, loaded ? 1 : 0,
                  tap.count(kWhyNoSdImage)));
    }

    // ── GH #93: a live card change drops the recorded machine ────────
    //
    // The recording is a machine booted off ONE card and is kept for the
    // session; served after a swap, the next .nex load would restore the old
    // card's NextZXOS on top of the new card. A cache entry is planted for
    // card A (its real key, this machine's real stream length) so
    // ensure_warm_start_state() HOLDS a state without booting firmware, which
    // is what makes the drop observable offline.
    {
        auto blob = [](const std::string& path, uint8_t fill) {
            std::vector<uint8_t> bytes(64 * 1024, fill);
            std::ofstream f(path, std::ios::binary | std::ios::trunc);
            f.write(reinterpret_cast<const char*>(bytes.data()),
                    static_cast<std::streamsize>(bytes.size()));
        };
        const std::string card_a = g_dir + "/swap-a.img";
        const std::string card_b = g_dir + "/swap-b.img";
        blob(card_a, 0x41);
        blob(card_b, 0x42);
        std::filesystem::remove_all(warm_start::cache_dir(), ec);

        Emulator emus;
        EmulatorConfig cs;
        cs.type = MachineType::ZXN_ISSUE2;
        cs.rewind_buffer_frames = 0;
        cs.sd_card_image = card_a;
        emus.init(cs);

        StateWriter measure;
        emus.save_state(measure);
        std::vector<uint8_t> state(measure.position());
        StateWriter w(state.data(), state.size());
        emus.save_state(w);
        std::string why;
        const bool stored = warm_start::store(
            make_card_id(card_a,
                    static_cast<uint8_t>(MachineType::ZXN_ISSUE2), state.size()),
            state, why);
        const bool held = emus.ensure_warm_start_state() && !emus.warm_start_state().empty();
        const std::string swap_why = emus.change_sd_card({card_b, false});
        check("WSR-SWAP-01",
              "a live SD-card change drops the recorded machine — it was booted "
              "off the card that just left",
              stored && held && swap_why.empty() && emus.warm_start_state().empty(),
              det("stored=%d held=%d why='%s' size-after=%zu", stored ? 1 : 0,
                  held ? 1 : 0, swap_why.c_str(), emus.warm_start_state().size()));
    }

    // ── GH #301: the handover tells the DivMMC that ROM 3 is paged ───
    //
    // init_for_load_from_file() pages ROM 3 with two direct MMU calls, which
    // bypass the 0x7FFD/0x1FFD port handlers and so the DivMmc::rom3_active_
    // feeder they push (VHDL sram_rom3, zxnext.vhd:2981-3008, into
    // sram_divmmc_automap_rom3_en, :3138). load_state() synced it to the
    // RECORDED ROM 0. NextZXOS leaves NR 0xB9 = 0x00, RST $08 valid only with
    // ROM 3, so a call that reached $0008 ran the 48K ROM's error restart.
    //
    // The recording is synthesised and planted in the cache under a blob
    // card's real key, as WSR-SWAP-01 does. With a card mounted init()
    // leaves the IPL's work undone, so the fixture does the two things the
    // residency checks look for: the NR 0x03 commit NextZXOS's firmware ends
    // on ($B3: +3 timing, +3 machine — measured at NEX entry, GH #301
    // diagnosis), which also drops the boot-ROM overlay, and the marker in
    // the ROM pages. Its DivMMC is set as NextZXOS leaves it, with ROM 0.
    {
        const std::string card = g_dir + "/rom3-card.img";
        {
            std::vector<uint8_t> bytes(64 * 1024, 0x43);
            std::ofstream f(card, std::ios::binary | std::ios::trunc);
            f.write(reinterpret_cast<const char*>(bytes.data()),
                    static_cast<std::streamsize>(bytes.size()));
        }
        std::filesystem::remove_all(warm_start::cache_dir(), ec);

        EmulatorConfig cr;
        cr.type = MachineType::ZXN_ISSUE2;
        cr.rewind_buffer_frames = 0;
        cr.sd_card_image = card;

        Emulator rec;
        rec.init(cr);
        static const char kMarker[] = "nextzxos/autoexec";
        std::memcpy(rec.ram().page_ptr(0) + 0x100, kMarker, sizeof(kMarker) - 1);
        rec.nextreg().write(0x03, 0xB3);   // the firmware's machine commit
        rec.nextreg().write(0x0A, 0x11);   // NR 0x0A b4: DivMMC automap on
        rec.nextreg().write(0xB8, 0x02);   // RST $08 is an entry point
        rec.nextreg().write(0xB9, 0x00);   // …valid only with ROM 3 paged
        rec.nextreg().write(0xBA, 0x02);   // …and instant
        std::string res_why;
        const bool resident = rec.nextzxos_resident(res_why);
        const bool rom0 = !rec.mmu().sram_rom3() && !rec.divmmc().rom3_active();

        StateWriter measure;
        rec.save_state(measure);
        std::vector<uint8_t> state(measure.position());
        StateWriter w(state.data(), state.size());
        rec.save_state(w);
        std::string why;
        const bool stored = warm_start::store(
            make_card_id(card,
                    static_cast<uint8_t>(MachineType::ZXN_ISSUE2), state.size()),
            state, why);

        // RST $08 : DEFB $00 at the entry point. A DEFB below $80 is the ROM's
        // error restart, not an esxDOS call, so no esxDOS answer is involved:
        // what is under test is only whether the DivMMC takes over at $0008.
        const std::string nex = g_dir + "/rom3.nex";
        const bool built = write_min_nex(nex, {0xCF, 0x00});

        Emulator emu;
        EmulatorConfig cl = cr;
        cl.load_file = nex;
        emu.init(cl);
        LogTap tap(Log::emulator());
        const bool loaded = emu.load_nex(nex);
        const int warm = tap.count("NextZXOS is resident");
        check("WSR-ROM3-01",
              "the warm-start handover pages ROM 3 and the DivMMC's ROM 3 feeder "
              "follows it, rather than keeping the recording's ROM 0",
              resident && rom0 && stored && built && loaded && warm == 1 &&
                  emu.mmu().sram_rom3() && emu.divmmc().rom3_active(),
              det("resident=%d rom0=%d stored=%d loaded=%d warm=%d sram_rom3=%d "
                  "divmmc_rom3=%d why='%s'", resident ? 1 : 0, rom0 ? 1 : 0,
                  stored ? 1 : 0, loaded ? 1 : 0, warm,
                  emu.mmu().sram_rom3() ? 1 : 0,
                  emu.divmmc().rom3_active() ? 1 : 0, res_why.c_str()));

        const uint16_t pc0 = emu.cpu().get_registers().PC;
        emu.execute_single_instruction();             // RST $08
        const uint16_t pc1 = emu.cpu().get_registers().PC;
        const bool before = emu.divmmc().automap_active();
        emu.execute_single_instruction();             // the fetch at $0008
        check("WSR-ROM3-02",
              "…so the program's RST $08 automaps the DivMMC at $0008 through "
              "the ROM3-only entry point NextZXOS leaves (NR 0xB9 = 0)",
              pc0 == 0x8000 && pc1 == 0x0008 && !before &&
                  emu.divmmc().automap_active(),
              det("pc0=%04X pc1=%04X before=%d automap=%d", pc0, pc1,
                  before ? 1 : 0, emu.divmmc().automap_active() ? 1 : 0));
    }

    // ── GH #396: the warm-start key is (size, mtime) + own-write generation ──
    //
    // Oracle: plan sections 4.3-4.5 (owner decision 2026-10-22). Each row plants
    // a cache entry keyed on a blob card's real (size, mtime) and this
    // machine's real stream length, so a HIT restores without booting firmware.
    // A MISS makes ensure_warm_start_state() record, which on a firmware-less
    // card declines after a real boot (kWhyNotRecorded) - that is the
    // observable. Each row uses its own card: the process-wide memo is keyed
    // on the path.
    {
        namespace fs = std::filesystem;
        auto blob = [](const std::string& path) {
            std::vector<uint8_t> bytes(64 * 1024, 0x44);
            std::ofstream f(path, std::ios::binary | std::ios::trunc);
            f.write(reinterpret_cast<const char*>(bytes.data()),
                    static_cast<std::streamsize>(bytes.size()));
        };
        auto plant = [&](const std::string& card) {
            Emulator probe;
            EmulatorConfig pc;
            pc.type = MachineType::ZXN_ISSUE2;
            pc.rewind_buffer_frames = 0;
            pc.sd_card_image = card;
            probe.init(pc);
            StateWriter measure;
            probe.save_state(measure);
            std::vector<uint8_t> st(measure.position());
            StateWriter w(st.data(), st.size());
            probe.save_state(w);
            std::string pwhy;
            return warm_start::store(
                make_card_id(card, static_cast<uint8_t>(MachineType::ZXN_ISSUE2),
                             st.size()),
                st, pwhy);
        };
        auto make_emu = [&](Emulator& e, const std::string& card) {
            EmulatorConfig c;
            c.type = MachineType::ZXN_ISSUE2;
            c.rewind_buffer_frames = 0;
            c.sd_card_image = card;
            e.init(c);
        };
        // One CMD24 of sector 0 through the emulator's own card device.
        auto write_sector = [](Emulator& e) {
            SdCardDevice& sd = e.sd_card();
            sd.reset();
            auto cmd = [&](uint8_t c, uint32_t arg) {
                sd.receive(0x40 | c);
                sd.receive(static_cast<uint8_t>(arg >> 24));
                sd.receive(static_cast<uint8_t>(arg >> 16));
                sd.receive(static_cast<uint8_t>(arg >> 8));
                sd.receive(static_cast<uint8_t>(arg));
                sd.receive(0x95);
                uint8_t r = 0xFF;
                for (int i = 0; i < 16 && r == 0xFF; ++i) r = sd.send();
                return r;
            };
            cmd(0, 0); cmd(8, 0x1AA); cmd(55, 0); cmd(41, 0x40000000); cmd(58, 0);
            const uint8_t r1 = cmd(24, 0);
            sd.receive(0xFE);
            for (int i = 0; i < 512; ++i) sd.receive(0x5A);
            sd.receive(0xFF);
            sd.receive(0xFF);
            bool accepted = false;
            for (int i = 0; i < 32; ++i) {
                const uint8_t b = sd.send();
                if (b == 0x05) { accepted = true; break; }
            }
            sd.deselect();
            return r1 == 0x00 && accepted;
        };
        auto set_mtime = [](const std::string& card, int64_t ticks) {
            std::error_code e;
            fs::last_write_time(card,
                fs::file_time_type(fs::file_time_type::duration(ticks)), e);
            return !e;
        };
        auto mtime_of = [](const std::string& card) {
            std::error_code e;
            return static_cast<int64_t>(
                fs::last_write_time(card, e).time_since_epoch().count());
        };
        constexpr const char* kRestored = "restored a recorded NextZXOS machine";

        // WSR-KEY-01: an own write invalidates the in-memory state.
        {
            const std::string card = g_dir + "/key1.img";
            blob(card);
            fs::remove_all(warm_start::cache_dir(), ec);
            const bool planted = plant(card);
            Emulator e;
            make_emu(e, card);
            LogTap tap(Log::emulator());
            const bool first = e.ensure_warm_start_state() && !e.warm_start_state().empty();
            const uint64_t gen0 = SdCardDevice::host_write_generation();
            const bool wrote = write_sector(e);
            const bool bumped = SdCardDevice::host_write_generation() == gen0 + 1;
            const bool second = e.ensure_warm_start_state();
            check("WSR-KEY-01",
                  "an own CMD24 write bumps the write generation and drops the "
                  "in-memory recording: the next ensure re-records instead of "
                  "reusing it",
                  planted && first && wrote && bumped && !second &&
                      e.warm_start_state().empty() &&
                      tap.count(kRestored) == 1 && tap.count(kWhyNotRecorded) == 1,
                  det("planted=%d first=%d wrote=%d bumped=%d second=%d "
                      "restored=%d not-recorded=%d", planted, first, wrote, bumped,
                      second, tap.count(kRestored), tap.count(kWhyNotRecorded)));
        }
        // WSR-KEY-02: an own write whose mtime is put back is still caught by
        // the process-wide memo, across a fresh Emulator.
        {
            const std::string card = g_dir + "/key2.img";
            blob(card);
            fs::remove_all(warm_start::cache_dir(), ec);
            const bool planted = plant(card);
            const int64_t recorded = mtime_of(card);
            LogTap tap(Log::emulator());
            Emulator e1;
            make_emu(e1, card);
            const bool hit1 = e1.ensure_warm_start_state();
            const bool wrote = write_sector(e1);
            const bool restored_mtime = set_mtime(card, recorded) &&
                                        mtime_of(card) == recorded;
            Emulator e2;
            make_emu(e2, card);
            const bool hit2 = e2.ensure_warm_start_state();
            check("WSR-KEY-02",
                  "an own write with the mtime restored to the recorded one is "
                  "still refused for a fresh Emulator (the generation memo) and "
                  "re-recorded",
                  planted && hit1 && wrote && restored_mtime && !hit2 &&
                      tap.count(kRestored) == 1 && tap.count(kWhyNotRecorded) == 1,
                  det("planted=%d hit1=%d wrote=%d mtime=%d hit2=%d restored=%d "
                      "not-recorded=%d", planted, hit1, wrote, restored_mtime, hit2,
                      tap.count(kRestored), tap.count(kWhyNotRecorded)));
        }
        // WSR-KEY-03: outside changes - mtime alone, then size alone.
        {
            const std::string card = g_dir + "/key3.img";
            blob(card);
            fs::remove_all(warm_start::cache_dir(), ec);
            const bool planted = plant(card);
            const int64_t recorded = mtime_of(card);
            // One hour in the clock's own ticks (ns on Linux, 100 ns on
            // Windows), read back: a host that rounds timestamps coarsely
            // (wine) must still show the move.
            const int64_t hour = static_cast<int64_t>(
                std::chrono::duration_cast<fs::file_time_type::duration>(
                    std::chrono::hours(1)).count());
            const bool moved = set_mtime(card, recorded + hour) &&
                               mtime_of(card) != recorded;
            LogTap tap(Log::emulator());
            Emulator e1;
            make_emu(e1, card);
            const bool miss_mtime = !e1.ensure_warm_start_state();
            const int diff1 = tap.count("recorded from a different SD image state");

            set_mtime(card, recorded);
            const bool replanted = plant(card);
            {   // size only: append a sector, then put the mtime back
                std::ofstream f(card, std::ios::binary | std::ios::app);
                const std::vector<char> sector(512, 0);
                f.write(sector.data(), static_cast<std::streamsize>(sector.size()));
            }
            const bool back = set_mtime(card, recorded);
            Emulator e2;
            make_emu(e2, card);
            const bool miss_size = !e2.ensure_warm_start_state();
            const int diff2 = tap.count("recorded from a different SD image state");
            check("WSR-KEY-03",
                  "an outside change is caught by the header key: a moved mtime "
                  "alone refuses, and so does a changed size with the mtime "
                  "unchanged; both re-record",
                  planted && moved && miss_mtime && diff1 == 1 && replanted && back &&
                      miss_size && diff2 == 2 && tap.count(kRestored) == 0,
                  det("planted=%d moved=%d miss_mtime=%d diff1=%d replanted=%d "
                      "back=%d miss_size=%d diff2=%d", planted, moved, miss_mtime,
                      diff1, replanted, back, miss_size, diff2));
        }
        // WSR-KEY-04: no over-invalidation.
        {
            const std::string card = g_dir + "/key4.img";
            blob(card);
            fs::remove_all(warm_start::cache_dir(), ec);
            const bool planted = plant(card);
            LogTap tap(Log::emulator());
            Emulator e1;
            make_emu(e1, card);
            const bool hit1 = e1.ensure_warm_start_state();
            Emulator e2;
            make_emu(e2, card);
            const bool hit2 = e2.ensure_warm_start_state();   // memo present
            Emulator::reset_warm_start_memo_for_test();
            Emulator e3;
            make_emu(e3, card);
            const bool hit3 = e3.ensure_warm_start_state();   // "a new process"
            check("WSR-KEY-04",
                  "an unchanged card is served from the cache every time - with "
                  "the memo, and with the memo cleared as in a new process - and "
                  "never re-recorded",
                  planted && hit1 && hit2 && hit3 &&
                      tap.count(kRestored) == 3 && tap.count(kWhyNotRecorded) == 0,
                  det("planted=%d hits=%d%d%d restored=%d not-recorded=%d", planted,
                      hit1, hit2, hit3, tap.count(kRestored),
                      tap.count(kWhyNotRecorded)));
        }

        // ── `--sdcard-sha256` rows. Oracle: the plan (digest-mode key = digest +
        // size, mtime never read; bound to its path; stale after an own write).
        const std::string kHexA(64, 'a');
        auto make_dig_emu = [&](Emulator& e, const std::string& card,
                                const std::string& hex, const std::string& bound_to) {
            EmulatorConfig c;
            c.type = MachineType::ZXN_ISSUE2;
            c.rewind_buffer_frames = 0;
            c.sd_card_image = card;
            c.sd_card_sha256 = hex;
            c.sd_card_sha256_for = bound_to;
            e.init(c);
        };
        // A cache entry keyed {digest, size, mtime 0}, taken from this
        // machine's own stream (plant()'s way).
        auto plant_dig = [&](const std::string& card, const std::string& hex) {
            auto probe_heap = std::make_unique<Emulator>();   // heap: a Windows main thread has a 1 MB stack
            Emulator& probe = *probe_heap;
            make_dig_emu(probe, card, hex, card);
            StateWriter measure;
            probe.save_state(measure);
            std::vector<uint8_t> st(measure.position());
            StateWriter w(st.data(), st.size());
            probe.save_state(w);
            warm_start::Identity pid;
            pid.machine_type = static_cast<uint8_t>(MachineType::ZXN_ISSUE2);
            pid.format_version = warm_start::kFormatVersion;
            pid.plain_bytes = st.size();
            std::error_code e2;
            pid.sd_image_bytes = fs::file_size(card, e2);
            pid.sd_image_mtime = 0;
            warm_start::parse_sha256_hex(hex, pid.sd_image_sha256);
            std::string pwhy;
            return warm_start::store(pid, st, pwhy);
        };
        constexpr const char* kDiffImage = "recorded from a different SD image";
        constexpr const char* kStaleDigest = "since its SHA-256 was checked";

        // WSR-SHA-01: the digest, not the mtime, is the key.
        {
            const std::string card = g_dir + "/sha1.img";
            blob(card);
            fs::remove_all(warm_start::cache_dir(), ec);
            Emulator::reset_warm_start_memo_for_test();
            const bool planted = plant_dig(card, kHexA);
            LogTap tap(Log::emulator());
            auto e1_heap = std::make_unique<Emulator>();   // heap: a Windows main thread has a 1 MB stack
            Emulator& e1 = *e1_heap;
            make_dig_emu(e1, card, kHexA, card);
            const bool hit1 = e1.ensure_warm_start_state();
            const int64_t recorded = mtime_of(card);
            const int64_t hour = static_cast<int64_t>(
                std::chrono::duration_cast<fs::file_time_type::duration>(
                    std::chrono::hours(1)).count());
            const bool moved = set_mtime(card, recorded + hour) && mtime_of(card) != recorded;
            auto e2_heap = std::make_unique<Emulator>();   // heap: a Windows main thread has a 1 MB stack
            Emulator& e2 = *e2_heap;
            make_dig_emu(e2, card, kHexA, card);
            const bool hit2 = e2.ensure_warm_start_state();
            check("WSR-SHA-01",
                  "a digest-bound card restores its recording, and still does after the "
                  "card's mtime moves an hour: the mtime is not part of the key",
                  planted && hit1 && moved && hit2 && tap.count(kRestored) == 2 &&
                      tap.count(kDiffImage) == 0,
                  det("planted=%d hits=%d%d moved=%d restored=%d different=%d", planted,
                      hit1, hit2, moved, tap.count(kRestored), tap.count(kDiffImage)));
        }
        // WSR-SHA-02: the digest binds to ITS path only.
        {
            const std::string card = g_dir + "/sha2.img";
            blob(card);
            fs::remove_all(warm_start::cache_dir(), ec);
            Emulator::reset_warm_start_memo_for_test();
            const bool planted = plant_dig(card, kHexA);
            LogTap tap(Log::emulator());
            auto e_heap = std::make_unique<Emulator>();   // heap: a Windows main thread has a 1 MB stack
            Emulator& e = *e_heap;
            make_dig_emu(e, card, kHexA, g_dir + "/some-other-card.img");
            const bool hit = e.ensure_warm_start_state();
            check("WSR-SHA-02",
                  "a digest bound to ANOTHER path is not applied: the key falls back to "
                  "size + mtime and the digest-keyed recording is refused",
                  planted && !hit && tap.count(kDiffImage) == 1 && tap.count(kRestored) == 0,
                  det("planted=%d hit=%d different=%d restored=%d", planted, hit,
                      tap.count(kDiffImage), tap.count(kRestored)));
        }
        // WSR-SHA-03: after jnext writes to the card the digest no longer describes it.
        {
            const std::string card = g_dir + "/sha3.img";
            blob(card);
            fs::remove_all(warm_start::cache_dir(), ec);
            Emulator::reset_warm_start_memo_for_test();
            const bool planted = plant_dig(card, kHexA);   // its probe is the first mount
            const auto before = read_file(warm_start::cache_path(
                static_cast<uint8_t>(MachineType::ZXN_ISSUE2)));
            auto e1_heap = std::make_unique<Emulator>();   // heap: a Windows main thread has a 1 MB stack
            Emulator& e1 = *e1_heap;
            make_dig_emu(e1, card, kHexA, card);
            const bool wrote = write_sector(e1);
            LogTap tap(Log::emulator());
            auto e2_heap = std::make_unique<Emulator>();   // heap: a Windows main thread has a 1 MB stack
            Emulator& e2 = *e2_heap;
            make_dig_emu(e2, card, kHexA, card);
            const bool hit = e2.ensure_warm_start_state();
            const auto after = read_file(warm_start::cache_path(
                static_cast<uint8_t>(MachineType::ZXN_ISSUE2)));
            check("WSR-SHA-03",
                  "after an own write the planted digest-keyed recording is not restored, "
                  "the stale-digest line is logged once, and the file is left as it was",
                  planted && wrote && !hit && tap.count(kRestored) == 0 &&
                      tap.count(kStaleDigest) == 1 && !before.empty() && before == after,
                  det("planted=%d wrote=%d hit=%d restored=%d stale=%d same=%d", planted,
                      wrote, hit, tap.count(kRestored), tap.count(kStaleDigest),
                      before == after));
        }

        // WSR-SHA-04: an all-zero digest is the header's "no digest", so a caller that
        // fills the config directly gets the size + mtime key, not a size-only one.
        {
            const std::string card = g_dir + "/sha4.img";
            blob(card);
            fs::remove_all(warm_start::cache_dir(), ec);
            Emulator::reset_warm_start_memo_for_test();
            const bool planted = plant(card);                      // keyed size + mtime
            LogTap tap(Log::emulator());
            auto e_heap = std::make_unique<Emulator>();
            Emulator& e = *e_heap;
            make_dig_emu(e, card, std::string(64, '0'), card);
            const bool hit = e.ensure_warm_start_state();
            check("WSR-SHA-04",
                  "an all-zero digest bound to the card is not a digest: the size + mtime "
                  "recording is restored",
                  planted && hit && tap.count(kRestored) == 1 && tap.count(kDiffImage) == 0,
                  det("planted=%d hit=%d restored=%d different=%d", planted, hit,
                      tap.count(kRestored), tap.count(kDiffImage)));
        }

        // ── Write-journal rows (--sdcard-writes). Oracle: the journal's key rule in the
        // developer guide (media chapter): with a non-empty journal the digest field is
        // SHA-256(base || J), base the image's digest (all zero on the desktop key) and J
        // the SHA-256 over every journaled sector ascending as (sector u32 LE, 512
        // bytes); an empty journal leaves the key alone; the key is exact in journal mode.
        // Expected values are built here from known writes with sdcard::sha256_hex (the
        // SHA256-xx rows prove that backend), never through the journal.
        {
            namespace swj = sd_write_journal;
            using Digest = std::array<uint8_t, 32>;
            // One CMD24 of `sector` filled with `fill` through the emulator's own card.
            auto write_at = [](Emulator& e, uint32_t sector, uint8_t fill) {
                SdCardDevice& sd = e.sd_card();
                sd.reset();
                auto cmd = [&](uint8_t c, uint32_t arg) {
                    sd.receive(0x40 | c);
                    sd.receive(static_cast<uint8_t>(arg >> 24));
                    sd.receive(static_cast<uint8_t>(arg >> 16));
                    sd.receive(static_cast<uint8_t>(arg >> 8));
                    sd.receive(static_cast<uint8_t>(arg));
                    sd.receive(0x95);
                    uint8_t r = 0xFF;
                    for (int i = 0; i < 16 && r == 0xFF; ++i) r = sd.send();
                    return r;
                };
                cmd(0, 0); cmd(8, 0x1AA); cmd(55, 0); cmd(41, 0x40000000); cmd(58, 0);
                const uint8_t r1 = cmd(24, sector);
                sd.receive(0xFE);
                for (int i = 0; i < 512; ++i) sd.receive(fill);
                sd.receive(0xFF);
                sd.receive(0xFF);
                bool accepted = false;
                for (int i = 0; i < 32; ++i)
                    if (sd.send() == 0x05) { accepted = true; break; }
                sd.deselect();
                return r1 == 0x00 && accepted;
            };
            // SHA-256(base || SHA-256(records)) for writes (sector, fill), ascending.
            auto folded = [](const Digest& base,
                             const std::vector<std::pair<uint32_t, uint8_t>>& writes) {
                std::vector<uint8_t> rec;
                for (const auto& w : writes) {
                    for (int i = 0; i < 4; ++i) rec.push_back(static_cast<uint8_t>(w.first >> (8 * i)));
                    rec.insert(rec.end(), 512, w.second);
                }
                Digest j{}, out{};
                warm_start::parse_sha256_hex(sdcard::sha256_hex(rec), j);
                std::vector<uint8_t> both;
                for (uint8_t b : base) both.push_back(b);
                for (uint8_t b : j) both.push_back(b);
                warm_start::parse_sha256_hex(sdcard::sha256_hex(both), out);
                return out;
            };
            auto bind_j = [&](const std::string& card, const std::string& hex) {
                swj::Binding b;
                b.bytes = fs::file_size(card, ec);
                if (!hex.empty()) warm_start::parse_sha256_hex(hex, b.sha256);
                else b.mtime = mtime_of(card);
                std::string why;
                return swj::bind(card, card + ".jsdw", b, false, why);
            };
            auto make_j_emu = [&](Emulator& e, const std::string& card, const std::string& hex) {
                EmulatorConfig c;
                c.type = MachineType::ZXN_ISSUE2;
                c.rewind_buffer_frames = 0;
                c.sd_card_image = card;
                if (!hex.empty()) { c.sd_card_sha256 = hex; c.sd_card_sha256_for = card; }
                e.init(c);
            };
            // A cache entry keyed {digest, size, mtime}, from this machine's own stream.
            auto plant_key = [&](const std::string& card, const std::string& hex,
                                 const Digest& digest, int64_t mtime) {
                auto probe_heap = std::make_unique<Emulator>();
                Emulator& probe = *probe_heap;
                make_j_emu(probe, card, hex);
                StateWriter measure;
                probe.save_state(measure);
                std::vector<uint8_t> st(measure.position());
                StateWriter w(st.data(), st.size());
                probe.save_state(w);
                warm_start::Identity pid;
                pid.machine_type = static_cast<uint8_t>(MachineType::ZXN_ISSUE2);
                pid.format_version = warm_start::kFormatVersion;
                pid.plain_bytes = st.size();
                pid.sd_image_bytes = fs::file_size(card, ec);
                pid.sd_image_mtime = mtime;
                pid.sd_image_sha256 = digest;
                std::string pwhy;
                return warm_start::store(pid, st, pwhy);
            };
            auto fresh = [&](const std::string& name) {
                const std::string card = g_dir + "/" + name;
                blob(card);
                fs::remove(card + ".jsdw", ec);
                swj::forget_all_for_test();
                fs::remove_all(warm_start::cache_dir(), ec);
                Emulator::reset_warm_start_memo_for_test();
                return card;
            };
            Digest base{};
            warm_start::parse_sha256_hex(kHexA, base);

            // WSR-SDW-01: the key folds the journal in.
            {
                const std::string card = fresh("sdw1.img");
                const bool bound = bind_j(card, kHexA);
                auto e0_heap = std::make_unique<Emulator>();
                make_j_emu(*e0_heap, card, kHexA);
                const bool wrote = write_at(*e0_heap, 0, 0x5A);
                const Digest f = folded(base, {{0, 0x5A}});
                const bool planted_base = plant_key(card, kHexA, base, 0);
                LogTap tap(Log::emulator());
                auto e1_heap = std::make_unique<Emulator>();
                make_j_emu(*e1_heap, card, kHexA);
                const bool miss = !e1_heap->ensure_warm_start_state();
                const int diff = tap.count(kDiffImage);
                const bool planted_fold = plant_key(card, kHexA, f, 0);
                auto e2_heap = std::make_unique<Emulator>();
                make_j_emu(*e2_heap, card, kHexA);
                const bool hit = e2_heap->ensure_warm_start_state();
                check("WSR-SDW-01",
                      "with a non-empty journal the key digest is SHA-256(image digest || J): "
                      "a recording planted under the image digest alone is refused, one planted "
                      "under the folded digest is restored",
                      bound && wrote && planted_base && miss && diff == 1 && planted_fold && hit &&
                          tap.count(kRestored) == 1,
                      det("bound=%d wrote=%d pb=%d miss=%d diff=%d pf=%d hit=%d restored=%d",
                          bound, wrote, planted_base, miss, diff, planted_fold, hit,
                          tap.count(kRestored)));
            }
            // WSR-SDW-02: the key follows the journal's CONTENT.
            {
                const std::string card = fresh("sdw2.img");
                const bool bound = bind_j(card, kHexA);
                auto e0_heap = std::make_unique<Emulator>();
                make_j_emu(*e0_heap, card, kHexA);
                const bool w0 = write_at(*e0_heap, 3, 0x11);
                const bool planted = plant_key(card, kHexA, folded(base, {{3, 0x11}}), 0);
                LogTap tap(Log::emulator());
                auto e1_heap = std::make_unique<Emulator>();
                make_j_emu(*e1_heap, card, kHexA);
                const bool hit1 = e1_heap->ensure_warm_start_state();
                // One more sector in the journal: the same recording is no longer this card's.
                const bool w1 = write_at(*e0_heap, 9, 0x22);
                auto e2_heap = std::make_unique<Emulator>();
                make_j_emu(*e2_heap, card, kHexA);
                const bool hit2 = e2_heap->ensure_warm_start_state();
                check("WSR-SDW-02",
                      "the recording planted under the journal's folded digest is restored by "
                      "the next Emulator with the same journal, and refused once the journal "
                      "holds one more sector",
                      bound && w0 && planted && hit1 && w1 && !hit2 && tap.count(kRestored) == 1 &&
                          tap.count(kDiffImage) == 1,
                      det("bound=%d w0=%d planted=%d hit1=%d w1=%d hit2=%d restored=%d diff=%d",
                          bound, w0, planted, hit1, w1, hit2, tap.count(kRestored),
                          tap.count(kDiffImage)));
            }
            // SDSLOT-33 (GH #505): the second card's journal is part of the key, like card 0's
            // (WSR-SDW-02): its image never changes, the card the guest sees does. Same oracle as
            // the rows above (SHA-256(zero digest || SHA-256(records)), built here from known writes).
            {
                const std::string card = fresh("sdslot33.img");
                const std::string card2 = g_dir + "/sdslot33-b.img";
                blob(card2);
                fs::remove(card2 + ".jsdw", ec);
                const bool bound = bind_j(card2, "");
                auto make2 = [&](Emulator& e) {
                    EmulatorConfig c;
                    c.type = MachineType::ZXN_ISSUE2;
                    c.rewind_buffer_frames = 0;
                    c.sd_card_image = card;
                    c.sd_card2_image = card2;
                    e.init(c);
                };
                // The journal is written directly: a guest CMD24 would also move the process-wide
                // write generation, which drops the in-memory state for a reason that is not the key.
                auto write2 = [&](Emulator&, uint32_t sector, uint8_t fill) {
                    const auto j2 = swj::for_image(card2);
                    const std::vector<uint8_t> data(512, fill);
                    return j2 && j2->commit(sector, data.data());
                };
                // Plant a recording keyed on card 0 (size, mtime) AND card 2 (size, mtime, journal).
                auto plant2 = [&](const Digest& jd) {
                    auto probe_heap = std::make_unique<Emulator>();
                    make2(*probe_heap);
                    StateWriter measure;
                    probe_heap->save_state(measure);
                    std::vector<uint8_t> st(measure.position());
                    StateWriter w(st.data(), st.size());
                    probe_heap->save_state(w);
                    warm_start::Identity pid;
                    pid.machine_type = static_cast<uint8_t>(MachineType::ZXN_ISSUE2);
                    pid.format_version = warm_start::kFormatVersion;
                    pid.plain_bytes = st.size();
                    pid.sd_image_bytes = fs::file_size(card, ec);
                    pid.sd_image_mtime = mtime_of(card);
                    pid.sd2_image_bytes = fs::file_size(card2, ec);
                    pid.sd2_image_mtime = mtime_of(card2);
                    pid.sd2_journal_sha256 = jd;
                    std::string pwhy;
                    return warm_start::store(pid, st, pwhy);
                };
                auto e0_heap = std::make_unique<Emulator>();
                make2(*e0_heap);
                const bool w0 = write2(*e0_heap, 3, 0x11);
                const bool planted = plant2(folded(Digest{}, {{3, 0x11}}));
                LogTap tap(Log::emulator());
                auto e1_heap = std::make_unique<Emulator>();
                make2(*e1_heap);
                const bool hit1 = e1_heap->ensure_warm_start_state();
                const bool w1 = write2(*e0_heap, 9, 0x22);
                auto e2_heap = std::make_unique<Emulator>();
                make2(*e2_heap);
                const bool hit2 = e2_heap->ensure_warm_start_state();
                check("SDSLOT-33",
                      "a recording planted under the second card's folded journal digest is restored "
                      "by the next Emulator with the same journal, and refused once that journal "
                      "holds one more sector",
                      bound && w0 && planted && hit1 && w1 && !hit2 && tap.count(kRestored) == 1 &&
                          tap.count("recorded with a different second SD card") >= 1,
                      det("bound=%d w0=%d planted=%d hit1=%d w1=%d hit2=%d restored=%d diff=%d",
                          bound, w0, planted, hit1, w1, hit2, tap.count(kRestored),
                          tap.count("recorded with a different second SD card")));
            }
            // WSR-SDW-03: journal mode is exact: an own write is no staleness.
            {
                const std::string card = fresh("sdw3.img");
                const bool bound = bind_j(card, kHexA);
                auto e1_heap = std::make_unique<Emulator>();   // the first mount sets the baseline
                make_j_emu(*e1_heap, card, kHexA);
                const bool wrote = write_at(*e1_heap, 0, 0x5A);
                const bool planted = plant_key(card, kHexA, folded(base, {{0, 0x5A}}), 0);
                LogTap tap(Log::emulator());
                auto e2_heap = std::make_unique<Emulator>();
                make_j_emu(*e2_heap, card, kHexA);
                const bool hit = e2_heap->ensure_warm_start_state();
                check("WSR-SDW-03",
                      "journal mode: an own write in this session does not mark the digest stale "
                      "- the recording keyed on the journal as it now is is restored and the "
                      "stale-digest line is not logged (contrast WSR-SHA-03)",
                      bound && wrote && planted && hit && tap.count(kRestored) == 1 &&
                          tap.count(kStaleDigest) == 0,
                      det("bound=%d wrote=%d planted=%d hit=%d restored=%d stale=%d", bound,
                          wrote, planted, hit, tap.count(kRestored), tap.count(kStaleDigest)));
            }
            // WSR-SDW-04: the desktop key.
            {
                const std::string card = fresh("sdw4.img");
                const bool bound = bind_j(card, "");
                const int64_t mt = mtime_of(card);
                // Empty journal: the key is today's, digest field all zero.
                const bool planted_plain = plant(card);
                LogTap tap(Log::emulator());
                auto e1_heap = std::make_unique<Emulator>();
                make_j_emu(*e1_heap, card, "");
                const bool hit_empty = e1_heap->ensure_warm_start_state();
                const bool wrote = write_at(*e1_heap, 5, 0x33);
                // Non-empty: (size, mtime, SHA-256(zeros || J)).
                const bool planted_fold = plant_key(card, "", folded(Digest{}, {{5, 0x33}}), mt);
                auto e2_heap = std::make_unique<Emulator>();
                make_j_emu(*e2_heap, card, "");
                const bool hit_fold = e2_heap->ensure_warm_start_state();
                check("WSR-SDW-04",
                      "desktop key: with an empty journal the digest field stays all zero (the "
                      "size + mtime recording is restored); with writes it is "
                      "SHA-256(zeros || J) beside the same size and mtime",
                      bound && planted_plain && hit_empty && wrote && planted_fold && hit_fold &&
                          tap.count(kRestored) == 2,
                      det("bound=%d plain=%d hit_empty=%d wrote=%d fold=%d hit_fold=%d restored=%d",
                          bound, planted_plain, hit_empty, wrote, planted_fold, hit_fold,
                          tap.count(kRestored)));
            }
            // WSR-SDW-05: clear() puts the key back.
            {
                const std::string card = fresh("sdw5.img");
                const bool bound = bind_j(card, kHexA);
                auto e1_heap = std::make_unique<Emulator>();
                make_j_emu(*e1_heap, card, kHexA);
                const bool wrote = write_at(*e1_heap, 0, 0x5A);
                const bool planted = plant_key(card, kHexA, base, 0);   // under the image digest alone
                LogTap tap(Log::emulator());
                auto e2_heap = std::make_unique<Emulator>();
                make_j_emu(*e2_heap, card, kHexA);
                const bool miss = !e2_heap->ensure_warm_start_state();   // journal non-empty
                swj::for_image(card)->clear();
                auto e3_heap = std::make_unique<Emulator>();
                make_j_emu(*e3_heap, card, kHexA);
                const bool hit = e3_heap->ensure_warm_start_state();     // journal empty again
                check("WSR-SDW-05",
                      "after clear() the key is the image digest alone again: the recording "
                      "planted under it, refused while the journal held a write, is restored",
                      bound && wrote && planted && miss && hit && tap.count(kRestored) == 1,
                      det("bound=%d wrote=%d planted=%d miss=%d hit=%d restored=%d", bound,
                          wrote, planted, miss, hit, tap.count(kRestored)));
            }
            // WSR-SDW-06: a kept file is not card state: it never enters the key.
            {
                const std::string card = fresh("sdw6.img");
                const bool bound = bind_j(card, kHexA);
                const bool kept = swj::for_image(card)->commit_file("/JNHI.DAT", {0x01, 0x02});
                const bool planted = plant_key(card, kHexA, base, 0);   // under the image digest alone
                LogTap tap(Log::emulator());
                auto e1_heap = std::make_unique<Emulator>();
                make_j_emu(*e1_heap, card, kHexA);
                const bool hit = e1_heap->ensure_warm_start_state();
                check("WSR-SDW-06",
                      "a journal holding only a kept-file record (no sector) leaves the key the "
                      "image digest alone: the recording planted under it is restored and no "
                      "'different SD image state' line is logged",
                      bound && kept && planted && hit && tap.count(kRestored) == 1 &&
                          tap.count(kDiffImage) == 0,
                      det("bound=%d kept=%d planted=%d hit=%d restored=%d diff=%d", bound, kept,
                          planted, hit, tap.count(kRestored), tap.count(kDiffImage)));
            }
            swj::forget_all_for_test();
        }

        // ── Stepped recording. Oracle: the plan, 2.2 (at most max_frames per
        // call; Recording until the recipe's frames_total; ensure() finishes).
        using Status = Emulator::WarmStartProgress::Status;
        constexpr const char* kColdBoot = "cold-booting the firmware";
        // WSR-STEP-01
        {
            const std::string card = g_dir + "/step1.img";
            blob(card);
            fs::remove_all(warm_start::cache_dir(), ec);
            Emulator::reset_warm_start_memo_for_test();
            auto e_heap = std::make_unique<Emulator>();   // heap: a Windows main thread has a 1 MB stack
            Emulator& e = *e_heap;
            make_emu(e, card);
            LogTap tap(Log::emulator());
            bool ok = true;
            std::string seen;
            for (uint32_t want = 100; want <= 300; want += 100) {
                const auto p = e.prepare_warm_start(100);
                seen += det("%d/%u ", static_cast<int>(p.status), p.frames_done);
                ok = ok && p.status == Status::Recording && p.frames_done == want &&
                     p.frames_total == 760;
            }
            const auto p4 = e.prepare_warm_start(100);
            const auto p5 = e.prepare_warm_start(100);
            seen += det("%d/%u %d/%u", static_cast<int>(p4.status), p4.frames_done,
                        static_cast<int>(p5.status), p5.frames_done);
            check("WSR-STEP-01",
                  "prepare_warm_start(100) reports Recording at 100..300 of 760; the fourth "
                  "call ends it (firmware-less: the recipe's residency check refuses at "
                  "frame 400, GH #481) and a fifth is the latch, with no second boot",
                  ok && p4.status == Status::Unavailable && p4.frames_done == 400 &&
                      p5.status == Status::Unavailable && tap.count(kColdBoot) == 1,
                  seen + det(" coldboot=%d", tap.count(kColdBoot)));
        }
        // WSR-STEP-02
        {
            const std::string card = g_dir + "/step2.img";
            blob(card);
            fs::remove_all(warm_start::cache_dir(), ec);
            Emulator::reset_warm_start_memo_for_test();
            const bool planted = plant(card);
            auto e_heap = std::make_unique<Emulator>();   // heap: a Windows main thread has a 1 MB stack
            Emulator& e = *e_heap;
            make_emu(e, card);
            LogTap tap(Log::emulator());
            const auto p = e.prepare_warm_start(100);
            check("WSR-STEP-02",
                  "with a cached recording the first call is Ready, from_cache, with no frames run",
                  planted && p.status == Status::Ready && p.from_cache && p.frames_done == 0 &&
                      tap.count(kColdBoot) == 0 && tap.count(kRestored) == 1,
                  det("planted=%d status=%d cache=%d done=%u", planted,
                      static_cast<int>(p.status), p.from_cache, p.frames_done));
        }
        // WSR-STEP-03
        {
            const std::string card_a = g_dir + "/step3a.img";
            const std::string card_b = g_dir + "/step3b.img";
            blob(card_a);
            blob(card_b);
            fs::remove_all(warm_start::cache_dir(), ec);
            Emulator::reset_warm_start_memo_for_test();
            auto e_heap = std::make_unique<Emulator>();   // heap: a Windows main thread has a 1 MB stack
            Emulator& e = *e_heap;
            make_emu(e, card_a);
            LogTap tap(Log::emulator());
            const auto p1 = e.prepare_warm_start(100);
            const std::string swap_why = e.change_sd_card({card_b, false});
            const auto p2 = e.prepare_warm_start(100);
            check("WSR-STEP-03",
                  "a live card change drops the recording in progress: the next call starts "
                  "over (frames_done 100) with a second boot, of the new card",
                  p1.status == Status::Recording && p1.frames_done == 100 && swap_why.empty() &&
                      p2.status == Status::Recording && p2.frames_done == 100 &&
                      tap.count(kColdBoot) == 2,
                  det("p1=%u p2=%u swap='%s' coldboot=%d", p1.frames_done, p2.frames_done,
                      swap_why.c_str(), tap.count(kColdBoot)));
        }
        // WSR-STEP-06
        {
            const std::string card = g_dir + "/step6.img";
            blob(card);
            fs::remove_all(warm_start::cache_dir(), ec);
            Emulator::reset_warm_start_memo_for_test();
            auto e_heap = std::make_unique<Emulator>();
            Emulator& e = *e_heap;
            make_emu(e, card);
            LogTap tap(Log::emulator());
            const auto p1 = e.prepare_warm_start(100);
            EmulatorConfig again;
            again.type = MachineType::ZXN_ISSUE2;
            again.rewind_buffer_frames = 0;
            again.sd_card_image = card;
            e.init(again);                      // an in-place init() (a reset) mid-recording
            const auto p2 = e.prepare_warm_start(100);
            check("WSR-STEP-06",
                  "an in-place init() drops the recording in progress: the next call starts over "
                  "(frames_done 100) with a second boot",
                  p1.status == Status::Recording && p1.frames_done == 100 &&
                      p2.status == Status::Recording && p2.frames_done == 100 &&
                      tap.count(kColdBoot) == 2,
                  det("p1=%u p2=%u coldboot=%d", p1.frames_done, p2.frames_done,
                      tap.count(kColdBoot)));
        }
        // WSR-STEP-04
        {
            auto e48_heap = std::make_unique<Emulator>();   // heap: a Windows main thread has a 1 MB stack
            Emulator& e48 = *e48_heap;
            EmulatorConfig c48;
            c48.type = MachineType::ZX48K;
            c48.rewind_buffer_frames = 0;
            e48.init(c48);
            LogTap tap(Log::emulator());
            const auto p = e48.prepare_warm_start(100);
            check("WSR-STEP-04",
                  "a 48K machine is Unavailable at once, no frames, no boot, declined at debug severity",
                  p.status == Status::Unavailable && p.frames_done == 0 &&
                      tap.count(kColdBoot) == 0 &&
                      tap.count_at(spdlog::level::debug, kWhyMachineType) == 1,
                  det("status=%d done=%u debug=%d", static_cast<int>(p.status), p.frames_done,
                      tap.count_at(spdlog::level::debug, kWhyMachineType)));
        }
        // WSR-STEP-05
        {
            const std::string card = g_dir + "/step5.img";
            blob(card);
            fs::remove_all(warm_start::cache_dir(), ec);
            Emulator::reset_warm_start_memo_for_test();
            auto e_heap = std::make_unique<Emulator>();   // heap: a Windows main thread has a 1 MB stack
            Emulator& e = *e_heap;
            make_emu(e, card);
            LogTap tap(Log::emulator());
            const auto p = e.prepare_warm_start(100);
            const bool ensured = e.ensure_warm_start_state();
            check("WSR-STEP-05",
                  "ensure_warm_start_state() after a partial prepare finishes THAT recording: "
                  "one boot and one refusal in total",
                  p.status == Status::Recording && !ensured && tap.count(kColdBoot) == 1 &&
                      tap.count(kWhyNotRecorded) == 1,
                  det("status=%d ensured=%d coldboot=%d not-recorded=%d",
                      static_cast<int>(p.status), ensured, tap.count(kColdBoot),
                      tap.count(kWhyNotRecorded)));
        }
    }

    std::filesystem::remove_all(g_dir, ec);

    std::printf("\n====================================\n");
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped:    0\n",
                g_total, g_pass, g_fail);
    return g_fail ? 1 : 0;
}
