#pragma once

#include <climits>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <functional>
#include <string>
#include <utility>
#include <vector>

// MachineType is the canonical shared enum; defined once in contention.h.
// All emulator modules that need the machine type include this header.
#include "core/cli_options.h"   // GH #317 — cli::parse_int
#include "memory/contention.h"
#include "input/joy_source.h"   // Task 79 — per-connector host input source

// ---------------------------------------------------------------------------
// Emulator configuration
// ---------------------------------------------------------------------------

/// CPU speed settings — matches NextREG 0x07 values 0–3.
enum class CpuSpeed : uint8_t {
    MHZ_3_5 = 0,   // 3.5 MHz (default)
    MHZ_7   = 1,   // 7 MHz
    MHZ_14  = 2,   // 14 MHz
    MHZ_28  = 3,   // 28 MHz
};

/// Return the display string for a CpuSpeed value (e.g. "3.5 MHz").
inline const char* cpu_speed_str(CpuSpeed s) {
    switch (s) {
        case CpuSpeed::MHZ_3_5: return "3.5 MHz";
        case CpuSpeed::MHZ_7:   return "7 MHz";
        case CpuSpeed::MHZ_14:  return "14 MHz";
        case CpuSpeed::MHZ_28:  return "28 MHz";
    }
    return "unknown";
}

/// Return the 28 MHz master clock divisor for a CpuSpeed value.
inline int cpu_speed_divisor(CpuSpeed s) {
    switch (s) {
        case CpuSpeed::MHZ_3_5: return 8;
        case CpuSpeed::MHZ_7:   return 4;
        case CpuSpeed::MHZ_14:  return 2;
        case CpuSpeed::MHZ_28:  return 1;
    }
    return 8;
}

/// Return the display string for a MachineType value.
inline const char* machine_type_str(MachineType t) {
    switch (t) {
        case MachineType::ZXN_ISSUE2: return "ZX Next";
        case MachineType::ZX48K:      return "48K";
        case MachineType::ZX128K:     return "128K";
        case MachineType::ZX_PLUS3:   return "+3";
        case MachineType::PENTAGON:   return "Pentagon";
    }
    return "unknown";
}

/// Parse a machine type string (case-insensitive). Returns true on success.
inline bool parse_machine_type(const std::string& s, MachineType& out) {
    std::string lower = s;
    for (auto& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower == "48k" || lower == "48")         { out = MachineType::ZX48K;      return true; }
    if (lower == "128k" || lower == "128")       { out = MachineType::ZX128K;     return true; }
    if (lower == "+3" || lower == "plus3" || lower == "p3") { out = MachineType::ZX_PLUS3; return true; }
    if (lower == "pentagon" || lower == "pent")   { out = MachineType::PENTAGON;   return true; }
    if (lower == "next" || lower == "zxn")        { out = MachineType::ZXN_ISSUE2; return true; }
    return false;
}

/// Canonical key of a MachineType: the spelling `parse_machine_type`
/// accepts, shared by the RZX marker, the .jns manifest and the GUI
/// settings file (one table, GH #324).
inline const char* machine_type_key(MachineType t) {
    switch (t) {
        case MachineType::ZXN_ISSUE2: return "next";
        case MachineType::ZX48K:      return "48k";
        case MachineType::ZX128K:     return "128k";
        case MachineType::ZX_PLUS3:   return "plus3";
        case MachineType::PENTAGON:   return "pentagon";
    }
    return "next";
}

/// GH #656 — the ZX Next board being emulated. The values are the FPGA top
/// levels' `g_board_issue` generic (zxnext_top_issue{2,4,5}.vhd:39), which is
/// what NR 0x0F reports and what zxnext.vhd's board generates test (<= 1, >= 2,
/// >= 3). Issue 3 (value 1) is not offered. `MachineType::ZXN_ISSUE2` means
/// "the Next" on every board, whatever its name says.
enum class Board : uint8_t { Issue2 = 0, Issue4 = 2, Issue5 = 3 };

/// SRAM fitted on a board: issue 5 wires all 22 address bits to a 4 MB chip
/// (zxnext.vhd:1644-1658, zxnext_top_issue5.vhd:1224), issues 2 and 4 have 2 MB.
inline size_t board_ram_bytes(Board b) {
    return (b == Board::Issue5 ? 4096u : 2048u) * 1024u;
}

/// Canonical key of a Board (`--board`, `startup.board`, the settings file).
inline const char* board_key(Board b) {
    switch (b) {
        case Board::Issue2: return "issue2";
        case Board::Issue4: return "issue4";
        case Board::Issue5: return "issue5";
    }
    return "issue2";
}

/// Display string of a Board.
inline const char* board_label(Board b) {
    switch (b) {
        case Board::Issue2: return "Issue 2 (KS1)";
        case Board::Issue4: return "Issue 4 (KS2)";
        case Board::Issue5: return "Issue 5 (KS3)";
    }
    return "unknown";
}

/// Parse a board name: a whole key (`issue2|issue4|issue5`) or its Kickstarter
/// synonym (`ks1|ks2|ks3`), surrounding blanks ignored, ASCII case folded (no
/// locale). Returns false and leaves `out` alone for anything else.
inline bool parse_board(const std::string& s, Board& out) {
    const char* blanks = " \t\r\n";
    const size_t b = s.find_first_not_of(blanks);
    if (b == std::string::npos) return false;
    std::string w = s.substr(b, s.find_last_not_of(blanks) - b + 1);
    for (auto& c : w)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    if (w == "issue2" || w == "ks1") { out = Board::Issue2; return true; }
    if (w == "issue4" || w == "ks2") { out = Board::Issue4; return true; }
    if (w == "issue5" || w == "ks3") { out = Board::Issue5; return true; }
    return false;
}

/// Task 28 — parse a `--rtc` datetime of the form "YYYY-MM-DD HH:MM:SS"
/// (ISO-8601 "YYYY-MM-DDTHH:MM:SS" also accepted, so the value can be
/// passed where shell quoting is awkward, e.g. regression_tests.conf)
/// into a std::tm with tm_wday computed. Fully timezone/DST-independent:
/// the DS1307 has no timezone concept, and routing through mktime()
/// (local-time semantics) falsely rejected valid datetimes that fall in
/// a host DST gap (e.g. "2026-03-29 02:30:00" under TZ=Europe/Madrid).
/// Calendar validation (incl. leap years) and day-of-week (Sakamoto's
/// algorithm) are computed directly. Trailing characters after the
/// seconds field are rejected. Returns true on success.
inline bool parse_rtc_datetime(const std::string& s, std::tm& out) {
    // Six fields split on '-' '-' (T|space) ':' ':'. Each is plain ASCII digits
    // (no sign, no whitespace) that fits an int: sscanf("%d") accepted `+1` and
    // wrapped 4294967300 to 4 (GH #317). Trailing characters after the seconds
    // field are part of that field, so they are rejected too.
    static const char seps[5] = {'-', '-', 'T', ':', ':'};
    int v[6] = {0, 0, 0, 0, 0, 0};
    size_t pos = 0;
    for (int i = 0; i < 6; ++i) {
        size_t end = pos;
        while (end < s.size() && s[end] >= '0' && s[end] <= '9') ++end;
        if (end == pos) return false;                   // no digits (sign, space, junk)
        long n = 0;
        if (!cli::parse_int(s.substr(pos, end - pos).c_str(), 0, INT_MAX, n)) return false;
        v[i] = static_cast<int>(n);
        pos = end;
        if (i < 5) {
            const char c = pos < s.size() ? s[pos] : '\0';
            if (!(c == seps[i] || (i == 2 && c == ' '))) return false;
            ++pos;
        }
    }
    if (pos != s.size()) return false;                  // trailing garbage
    const int y = v[0], mo = v[1], d = v[2], h = v[3], mi = v[4], se = v[5];
    if (y < 1900 || mo < 1 || mo > 12 || d < 1 ||
        h < 0 || h > 23 || mi < 0 || mi > 59 || se < 0 || se > 59)
        return false;
    // Days-in-month with the Gregorian leap-year rule.
    static const int mdays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool leap = (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
    const int dim = (mo == 2 && leap) ? 29 : mdays[mo - 1];
    if (d > dim)
        return false;
    // Sakamoto's day-of-week algorithm (Gregorian; 0 = Sunday).
    static const int t[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    const int yy = (mo < 3) ? y - 1 : y;
    const int wday = (yy + yy / 4 - yy / 100 + yy / 400 + t[mo - 1] + d) % 7;
    std::tm r{};
    r.tm_year  = y - 1900;
    r.tm_mon   = mo - 1;
    r.tm_mday  = d;
    r.tm_hour  = h;
    r.tm_min   = mi;
    r.tm_sec   = se;
    r.tm_wday  = wday;
    r.tm_isdst = 0;
    out = r;
    return true;
}

struct EmulatorConfig {
    MachineType type        = MachineType::ZXN_ISSUE2;
    Board       board       = Board::Issue2;   // GH #656, `--board`
    bool        turbo_sound = false;      // Enable TurboSound (3× AY chips)
    CpuSpeed    cpu_speed   = CpuSpeed::MHZ_3_5;

    // --inject: load a raw binary into RAM at a given address, then jump to it.
    std::string inject_file;              // path to raw binary (empty = disabled)
    uint16_t    inject_org  = 0x8000;     // load address (--inject-org)
    uint16_t    inject_pc   = 0x8000;     // entry point  (--inject-pc, default = inject_org)

    // --load: load a file (e.g. .nex) into the emulator.
    std::string load_file;                // path to .nex file (empty = disabled)

    // --nex-args: the argument line handed to a NEX V1.3 program through the
    // CLI buffer its header declares (offsets 148/150). Empty = the empty
    // line, which is what a V1.3 file with a buffer got before GH #172.
    // Only V1.3 declares a buffer at all; NexLoader::apply() warns when the
    // value cannot be delivered rather than dropping it silently.
    std::string nex_cli_args;

    // GH #228 — --experimental-nex-v1.3: allow Emulator::load_nex() to load
    // NEX V1.3 files. V1.3 is an experimental format jnext does not
    // officially support, so the default is refuse; the CLI flag and the
    // GUI's Proceed on its warning dialog are the only ways to set this.
    bool allow_experimental_nex_v13 = false;

    // GH #629 -- --experimental-core-30303: experimental core 3.03.03 mode
    // (the zxnDDMA, NR 0x01/0x0E = 3.03.03, the NEX core check, a separate
    // warm-start file, 28 MHz zero wait states). Off = the 3.02.03 behaviour jnext
    // models today. Configuration only: not serialized, no Preferences row.
    bool experimental_core_30303 = false;

    // GH #594 -- --full-border: show the picture area the Next's HDMI output
    // carries (the border around the 320x256 window), not just the 320x256
    // window. Display only: the framebuffer, savestates and the recorder are
    // unchanged, and Emulator::set_full_border() flips it live.
    bool full_border = false;

    // Task 79 — host input source for each Next joystick connector
    // (index 0 = Joy 1 / port 0x1F, index 1 = Joy 2 / port 0x37). Resolved
    // from --joy1-source/--joy2-source and (Qt build) ~/.jnext config with
    // CLI-wins precedence. Default Sdl/Sdl = historical behaviour. At most
    // one may be CursorKeys (main.cpp enforces it before this is populated).
    JoySource joy_source[2] = { JoySource::Sdl, JoySource::Sdl };
    // SDL gamecontrollerdb-format file added to SDL's mapping database (empty = none).
    // Configuration only, not serialized.
    std::string  gamepad_mappings;
    JoyDeviceRef joy_device[2];   // GH #311 — assigned physical controller (empty = Automatic)

    // SD card image. Wave 0.3 (Task 8 Multiface plan, 2026-05-04) made this
    // the canonical source for ALL non-embedded ROMs (DivMMC, NextZXOS,
    // 48K/128K/+3 BASIC, Multiface). Loaded via host-side FAT32 reader at
    // init time (src/core/sd_rom_extractor.{h,cpp}); the in-emulator SPI/SD
    // path is independent and serves Z80 software at runtime. Empty leaves
    // jnext with no peripheral or machine ROMs (legitimate for hermetic
    // unit-test fixtures; not allowed at the CLI level — main.cpp errors
    // out when --sdcard is missing).
    std::string sd_card_image;            // path to SD card .img file (empty = no SD)
    // --no-sdcard: the empty sd_card_image above is what the user asked for
    // (a NEX on the synthetic machine), not a missing card to complain about.
    bool        no_sdcard = false;
    // Open the SD image read-only, so the emulated machine sees a
    // write-protected card and the host file is never modified (GH #77).
    bool        sd_card_readonly = false;

    // The SECOND SD card (GH #505): the board's second socket, spi_ss_sd1_n =
    // port_e7_reg(1) (zxnext.vhd:3331), which NextZXOS maps to the next drive
    // after card 0's partitions (D:). Empty = empty socket. Never a ROM source:
    // the boot card (card 0) is the only one the ROM extractor reads.
    std::string sd_card2_image;
    bool        sd_card2_readonly = false;

    // The +3 floppy interface on the expansion bus (GH #657, `--floppy`): needs the issue 5
    // board, the only one whose top level drives the three floppy pins (zxnext.vhd:1681-1697).
    // Attached, the emulator holds a uPD765A with two drives; the paths are the disks put in
    // when it is first built (a cold boot carries the drives over, with what was written).
    bool        floppy_attached = false;
    std::string floppy_disk[2];             // DSK/EDSK files for drives A and B; empty = empty drive
    bool        floppy_readonly[2] = {false, false};
    bool        floppy_save_on_exit = false;   // --disk-save: write changed disks back at exit

    // GH #234 — warm start: apply a loaded program on top of a RECORDING of a
    // real firmware boot (nextboot.rom -> TBBLUE.FW -> NextZXOS) instead of the
    // machine Emulator::init() assembles. Next-only; 48k/128k/plus3 have no
    // firmware to record. See src/core/warm_start_cache.h.
    //
    // THERE IS NO ENABLE FLAG. It shipped in v1.0.6 as opt-in `--warm-start`
    // while the reference movement it causes was still unmeasured; that has
    // since been measured and signed off, and an option whose default is
    // "start the program on a machine hardware cannot produce" is the wrong
    // default. Every `--load` of a .nex on a Next takes the recorded machine
    // or says loudly why it could not.
    //
    // Discard any cached recording and take a fresh one. The debug / refresh
    // lever: for a card whose TBBLUE.FW or NextZXOS has been updated in a way
    // the image digest DOES see but the user wants re-recorded deliberately,
    // and for testing the recording path itself.
    bool warm_start_regenerate = false;

    // `--sdcard-sha256`: the SHA-256 (64 lowercase hex digits) the CALLER has
    // checked `sd_card_sha256_for` against. When it names the mounted image,
    // the warm-start key is this digest instead of the image's mtime (the
    // browser build rewrites the card on every visit). jnext never hashes the
    // file. Bound to a path so a live card change cannot inherit it.
    std::string sd_card_sha256;
    std::string sd_card_sha256_for;

    // GH #395 - automatic tape play/stop (Tape menu, Preferences,
    // --tape-auto-play / --no-tape-auto-play). Default ON.
    bool tape_auto_play = true;

    // Rewind buffer: number of frame snapshots to keep (0 = disabled).
    // Opt-in: rewind costs a full-machine save_state every frame plus the
    // ring-buffer memory, so it is off unless --rewind-buffer-size is given.
    // The CLI sets the startup value; Emulator::resize_rewind_buffer() (the
    // debugger's Enable Rewind / Rewind Buffer Size) keeps it current, so a
    // program load or a reset rebuilds the ring at the size the user chose
    // (GH #400).
    int rewind_buffer_frames = 0;

    // Debug > Rewind > Enable Rewind unchecked while a ring exists
    // (keep-but-pause). Recorded by Emulator::set_rewind_enabled(), read by
    // init() when it builds a ring. Runtime only: no CLI flag, not persisted.
    bool rewind_paused = false;

    // Instruction trace log (Task 27 A2): per-instruction recorder into the
    // TraceLog ring. Own control (--trace CLI flag / debugger Enable Trace
    // menu); rewind_buffer_frames > 0 also enables it, because step_back()
    // needs the trace to locate the target instruction within a frame.
    bool trace = false;

    // GH #388 (--coverage): record memory coverage (executed, read and written
    // bytes per page) from the start. Not a Preferences field: it is a debugger
    // session toggle like the trace (Debug > Coverage), so it has no
    // config_keys row. Applied by the loop owners right after hosting the
    // debugger backend (platform/coverage_startup.h).
    bool coverage = false;

    // GH #389 (--export-skoolkit, --export-ghidra): directories the loop owners
    // fill with the debugger's labels and code/data map when jnext exits
    // (platform/re_export_at_exit.h). Not Preferences fields, like --coverage.
    std::string export_skoolkit_dir;
    std::string export_ghidra_dir;

    // GH #492 (--bug-report): where the loop owners write the bug report when jnext
    // exits (platform/bug_report_at_exit.h), and the command line it records. Not a
    // Preferences field, like --delayed-screenshot: a per-run action.
    std::string              bug_report_path;
    std::vector<std::string> command_line;

    // Magic breakpoint: ED FF (ZEsarUX) and FD 00 (CSpect, sjasmplus break) trigger debugger pause
    bool magic_breakpoint = false;

    // GH #219 (--persistent-breakpoints): keep breakpoints and watchpoints
    // armed while the debugger window is CLOSED. Default false — closing the
    // window disarms them, which is the long-standing behaviour and the
    // owner's explicit choice of default. The frontend raises the debugger
    // window when a hit pauses the machine.
    bool persistent_breakpoints = false;

    // GH #548 (--debugger, --break-at): start the program paused under the debugger, at
    // the stop point of its format, or at `break_at` (an address, a symbol or a source
    // line, as the Breakpoints panel reads one). A launch action like --load, not a
    // setting the GUI holds, so no Preferences field.
    bool        debugger_start = false;
    std::string break_at;

    // GH #287 (--debug-listen-address): where the debugger protocol servers
    // (DZRP #12, ZRCP #280, GDB RSP #281) bind. LOOPBACK BY DEFAULT: none of
    // those protocols has any authentication, so exposing the debugger to the
    // network is a deliberate, visible choice. Numeric only, as
    // `esp_listen_address` is. Read by the loop owners when they open a
    // server (`platform/debug_servers.h`).
    std::string debug_listen_address = "127.0.0.1";

    // GH #12 (--dzrp-port): the TCP port the DeZog Remote Protocol server
    // listens on. -1 = off, the default (no server, nothing listens); 0 = an
    // OS-chosen port, logged as `dzrp: listening on <addr>:<port>`; any other
    // value is that port. CLI-only, like the address.
    int dzrp_port = -1;

    // GH #281 (--gdb-port): the TCP port the GDB Remote Serial Protocol server
    // (z88dk-gdb) listens on. The same rule as `dzrp_port`: -1 = off, the
    // default; 0 = an OS-chosen port, logged as `gdb: listening on
    // <addr>:<port>`; any other value is that port. CLI-only.
    int gdb_port = -1;

    // GH #26 WP4 — the debugger scripting language (dsl-frontend.md §6.6):
    // `--script` files in the order given, `--script-key FRAME N` pairs
    // (headless only), and the `--map` symbol table. Empty = none.
    std::vector<std::string>                   script_files;
    std::vector<std::pair<uint32_t, int>>      script_keys;
    std::string                                map_file;
    /// `--annotations`: a debugger annotations file (.jdp), loaded before the scripts (GH #387).
    std::string                                annotations_file;
    // GH #389 stage B (--import-skoolkit, --import-ghidra): files read into the user's labels and
    // comments at start, after annotations_file (script_host.cpp). Not Preferences fields.
    std::vector<std::string>                   import_skoolkit_files;
    std::vector<std::string>                   import_ghidra_files;
    /// `--source-map`: a source map to attach after the first `--load` (empty = none).
    std::string                                source_map_file;
    /// GH #351: 0 a program loads (--source-map follows it); 1 no --load; 2 an RZX replay.
    /// 1 and 2 accept only a z88dk dot command's map, attached at start-up.
    uint8_t                                    source_map_no_program = 0;
    // GH #26 WP6 / #20 — `--record-script FILE`: record the session as a
    // replay script (any frontend). Empty = not recording.
    std::string                                record_script_file;
    // GH #280 (--zrcp-port): the TCP port the ZEsarUX remote command protocol
    // server listens on. The same port rule as `dzrp_port`: -1 = off (the
    // default), 0 = an OS-chosen port logged as `zrcp: listening on
    // <addr>:<port>`, any other value is that port. CLI-only.
    int zrcp_port = -1;

    // GH #545 (--debug-channel): serve DZRP / ZRCP / GDB RSP to the browser page's debug channel
    // (remote::PipeChannel) instead of a socket. Off by default; main.cpp refuses the flag in
    // every build but the browser page. CLI-only.
    bool dzrp_channel = false;
    bool zrcp_channel = false;
    bool gdb_channel  = false;

    // Host-side esxDOS compatibility for directly loaded NEX programs.
    // Provides one in-memory file and `run sibling.nex` chaining.
    bool esxdos_stub = false;

    // GH #31 — the host directory --esxdos-stub serves through RST $08.
    // Empty (the default) keeps the historical behaviour: one anonymous
    // in-memory file, no host filesystem at all. Naming a directory here
    // turns the stub's file AND directory calls into real host I/O rooted at
    // that directory, and implies esxdos_stub.
    //
    // SCOPE: NEX programs and dot commands only. NextZXOS's own Browser and
    // loader never reach $0008 (measured, GH #31 — see esxdos_hostfs.h), so
    // they cannot see this directory, by construction and permanently.
    std::string esxdos_stub_root;
    // Writes through the host directory. Off by default because a guest write
    // is an irreversible host side effect that a rewind cannot take back.
    bool esxdos_stub_writable = false;

    // --tape-save (G33 Phase 1): append blocks SAVEd via the 48K ROM
    // SA-BYTES routine (trap at 0x04C2) to this .tap file. Empty = the
    // SAVE trap is inactive (real-time MIC capture is G33 Phase 2).
    std::string tape_save_file;

    // ── `.jns` snapshot options (GH #27 S8, design §15.1) ────────────────
    //
    // In the CONFIG rather than in the frontends because both the save and the
    // load happen inside `Emulator` (`save_jns` / `load_jns`); a frontend only
    // ever carries the file name. That also means the GUI and the headless
    // path get the same behaviour from one place.
    //
    // `jns_strict` and `jns_force_sdcard` are the two ends of ONE axis, and
    // the CLI spells them as one valued flag so that setting both is not
    // expressible (GH #27, owner 2026-09-25). Nothing here enforces that —
    // the restore policy reads the two members independently, exactly as it
    // did — so a caller constructing this struct by hand still must not set
    // both: it would be asking to refuse more and less at the same time.
    bool jns_uncompressed = false;   ///< --snapshot-compression off
    bool jns_strict       = false;   ///< --snapshot-mode strict
    bool jns_force_sdcard = false;   ///< --snapshot-mode force

    /// GH #321 — Quick Save retention: keep the newest N (0 = unlimited).
    /// `quick_snapshot_keep_cli` says --quick-snapshot-keep was given, which
    /// then overrides the Preferences / jnext.conf setting for the whole run.
    int  quick_snapshot_keep     = 20;
    bool quick_snapshot_keep_cli = false;

    // Magic port: debug output port that logs bytes to stderr
    bool     magic_port_enabled = false;
    uint16_t magic_port_address = 0x0000;  // 16-bit port address (default disabled)
    enum class MagicPortMode : uint8_t { HEX, DEC, ASCII, LINE };
    MagicPortMode magic_port_mode = MagicPortMode::HEX;
    // GH #644: a second port, on which a program writes `exit [N]` to end the run.
    bool     magic_script_port_enabled = false;
    uint16_t magic_script_port_address = 0x0000;
    std::string magic_script_port_file;          // GH #652: printf output file ("" = stdout)
    bool     magic_script_port_file_append = false;

    // Compositor per-pixel trace (debug). When path is non-empty, the
    // renderer dumps one CSV row per pixel for the target frame to that
    // file. Used for compositor-fidelity investigations (e.g. parallax.nex).
    std::string compositor_trace_path;
    int         compositor_trace_frame = 250;

    // Task 21 (2026-05-29) — per-physical-address T-state profiler. When
    // `profile` is true, allocate ~16 MB of mmap'd histogram in
    // Emulator::init() and accumulate one entry per executed instruction
    // (gated branch in the CPU hot path: zero cost when profile=false).
    // On shutdown the histogram is written to `profile_output_path` as a
    // sorted text file consumable by `tools/get-function-heatmap.pl`.
    bool        profile             = false;
    std::string profile_output_path = "profile.dat";

    // Task 28 — fixed RTC (--rtc "YYYY-MM-DD HH:MM:SS"). When rtc_fixed
    // is true the DS1307 is pinned to rtc_fixed_tm (frozen clock) instead
    // of following the host clock; the setting survives soft reset. Used
    // to make boot screenshots deterministic (regression tests).
    bool    rtc_fixed = false;
    std::tm rtc_fixed_tm{};

    // Task 47 — --silent: disable all sound output (beeper, AY/YM x3,
    // DAC/Covox/Specdrum). Gates two things: (1) the frontends never open
    // an SDL audio device, and (2) the emulator core skips PSG ticking and
    // mixer sample synthesis in the per-instruction hot path (see
    // Emulator::run_frame() / execute_single_instruction()) — the actual
    // performance win, not just a muted output. Register writes to the AY/
    // DAC/beeper ports still land normally; only the oscillator/mixer work
    // that turns them into samples nobody consumes is skipped. The tape
    // EAR *input* bit (read by the CPU on port 0xFE) is computed
    // independently of the mixer and is unaffected.
    bool silent = false;

    // Host output gains. The subsystem gains are applied to their individual
    // contributions before the host sum; the master gain follows the mix.
    float audio_gain_db = 0.0f;
    float audio_gain_beeper_db = 0.0f;
    float audio_gain_ay_db[3] = {0.0f, 0.0f, 0.0f};
    float audio_gain_dac_db = 0.0f;

    // GH #25 — the emulated ESP-01 WiFi module on UART 0.
    //
    // DEFAULT OFF, and that is the primary security control (design doc §8.1):
    // an untrusted NEX with a reachable ESP gets an outbound byte pipe out of
    // the emulator, and the guest can read the read-write SD image. So the
    // guest is not on the network unless the user said so, once, explicitly
    // (`--esp`, or the saved GUI preference).
    //
    // `esp_allowed_hosts` NARROWS that permission to named hosts. EMPTY MEANS
    // "any host", not "no host" — see EspHostPolicy in
    // src/peripheral/esp_host_policy.h for why deny-all would be the worse
    // reading. What is denied regardless is the ADDRESS set the module's
    // `esp::AddressPolicy` refuses (loopback, link-local, cloud metadata,
    // unspecified, multicast); RFC1918 is deliberately allowed so the emulated
    // ESP can reach the user's own LAN.
    bool                     esp_enabled = false;
    std::vector<std::string> esp_allowed_hosts;

    // Where `AT+CIPSERVER` binds (GH #210, design doc §13.4). A listening
    // socket inverts the direction the two controls above govern: it exposes
    // the GUEST to the network, and the peer is not chosen by the guest at all,
    // so neither the hostname allowlist nor `esp::AddressPolicy` has anything
    // to say about it. What bounds it is this address, enforced by the kernel.
    //
    // LOOPBACK BY DEFAULT. The evidenced consumer — a debugger on the
    // developer's own machine — needs no flag; reaching the emulated Next from
    // another machine is a deliberate, visible choice
    // (`--esp-listen-address 0.0.0.0`). Numeric only: a bind address that could
    // depend on DNS is one that could change under the user.
    std::string              esp_listen_address = "127.0.0.1";

    // A SCHEDULED WiFi OUTAGE (GH #246, design doc §16). Frame numbers counted
    // from the first frame the ESP is serviced on; -1 means "never", which is
    // both defaults, so a run that asks for nothing gets a module that is
    // associated from power-on to exit exactly as before.
    //
    // They exist because the outage is otherwise UNREACHABLE from a test: the
    // emulated module is permanently on its network, so no headless run could
    // produce "the address went away" and no consumer could execute the code
    // that handles it. What the outage changes is one reply — `AT+CIFSR`
    // reports 0.0.0.0 — and nothing else; see AtEngine::associated() for why
    // it stops there.
    int                      esp_disassociate_frame = -1;
    int                      esp_associate_frame    = -1;

    // The station address the module REPORTS (GH #246). Empty means the
    // module's own synthetic default (192.168.1.50).
    //
    // Cosmetic, exactly as that default is: nothing routes through it and no
    // socket binds it, so this is not a second listen address and grants
    // nothing. It exists for guest software that recognises its own
    // address — a debug stub checking what it advertises — which can only be
    // exercised against the address that software expects.
    std::string              esp_ip_address;

    // The address reported AFTER the outage ends (GH #247). Empty means "the
    // same one as before", which is what a short outage really does and what
    // every run that does not ask for otherwise gets.
    //
    // It exists because the same-address case cannot DISCRIMINATE. A stub that
    // caches its address at bring-up and never re-reads it is correct on the
    // far side of an A -> 0.0.0.0 -> A outage, so a bench asserting "the screen
    // still says A" passes whether the stub handles a moved address or not —
    // every wrong answer agrees with the right one. A different address on the
    // way back is what makes the check mean something.
    //
    // Requires `esp_associate_frame`: with no re-association there is no
    // "after".
    std::string              esp_ip_address_after;

    // ── Joystick-connector serial source (GH #251) ─────────────────────────
    //
    // A serial cable in a joystick socket, whose bytes reach the guest through
    // the NR 0x0B I/O-mode multiplexer (zxnext.vhd:3340-3341, :3537-3538) rather
    // than through either UART header. This is the rig a dezogif / DeZog serial
    // build runs on, and until GH #251 nothing on the command line could put a
    // byte on that pin, so none of it could be tested.
    //
    // `joy_uart_rx_file` empty means no source, which is the default and the
    // only state a normal run is in. CLI-only, with no saved-configuration
    // form: like the ESP schedule flags, every consumer of this is a scripted
    // bench, and a serial source that could arrive from a config file is one
    // the user cannot see in the command they ran.
    std::string              joy_uart_rx_file;
    // Which socket the cable is in — 0 = joy 1 (`i_JOY_LEFT`), 1 = joy 2
    // (`i_JOY_RIGHT`). Default 1: upstream dezogif's own source says port 2,
    // and it is the only connector a real rig is documented to use. It matters
    // because NR 0x0B bit 4 chooses the connector the FPGA reads
    // (zxnext.vhd:3538), so a guest selecting the other one hears nothing —
    // which is a case the bench must be able to construct on purpose.
    int                      joy_uart_connector = 1;
    // Hold the stream for this many complete frames before the first byte
    // starts arriving. Needed because bytes are LOST, not queued, while the mux
    // is not routing this connector (see joy_uart_source.h): with no delay a
    // stream is spent long before a guest gets round to setting NR 0x0B, so the
    // interesting case — a byte landing while the debuggee is already running —
    // is only reachable by scheduling it.
    uint32_t                 joy_uart_rx_delay_frames = 0;

    // ── LIVE joystick-connector serial cable (GH #252) ─────────────────────
    //
    // The bidirectional form of the same cable: a host endpoint jnext reads AND
    // writes while the machine runs, so a debugger on the host (DeZog driving
    // dezogif_ng) can hold a conversation with the guest instead of being
    // handed a recording. Mutually exclusive with `joy_uart_rx_file` above —
    // one cable, one socket — and refused as such by the CLI.
    //
    // `joy_uart_fifo` is the BASE name of a FIFO pair: `<base>.rx` carries
    // host → Next and `<base>.tx` carries Next → host, both named from the
    // guest's point of view so they read the same way round as
    // `--joy-uart-rx`. Empty means no FIFO cable.
    std::string              joy_uart_fifo;
    // Allocate a pseudo-terminal instead; the slave device path is logged at
    // startup and is what a serial client opens. This is the form a real DeZog
    // launch configuration can use, since its `serial` remote opens a serial
    // DEVICE and cannot be pointed at a pair of pipes.
    bool                     joy_uart_pty = false;
    //
    // `joy_uart_connector` above is SHARED by both forms: it says which socket
    // the cable is in, and so whether NR 0x0B bit 4 is listening to it at all
    // (zxnext.vhd:3538). `joy_uart_rx_delay_frames` is NOT shared — a live link
    // has no recording to hold back — and the CLI refuses the combination.

    // ── LIVE Raspberry Pi serial link on UART 1 ─────────────────────────────
    //
    // The far end of UART 1's module pins — the Pi GPIO header — handed to a
    // real NextPi that jnext runs under QEMU (`--nextpi`, core/pi_qemu.h). See
    // doc/design/NEXTPI-DESIGN.md.
    //
    // A FIFO pair, both ends named: jnext reads `pi_uart_fifo_rx` (Pi → Next)
    // and writes `pi_uart_fifo_tx` (Next → Pi). main.cpp sets them to the two
    // ends of QEMU's `pipe` chardev. Both empty means no Pi.
    std::string              pi_uart_fifo_rx;
    std::string              pi_uart_fifo_tx;
    // Or, instead of the FIFOs (GH #316; Windows, where QEMU's `pipe` chardev
    // is a blocking single-client named-pipe server): the loopback TCP port
    // QEMU's `socket` chardev listens on. jnext connects to 127.0.0.1:<port>.
    // The FIFOs win when both are set (a hand-built config only); 0 with no FIFOs means no Pi.
    uint16_t                 pi_uart_tcp_port = 0;
    // The Pi's SOUND, when it goes to the Next's mixer (the default): QEMU's
    // audio stream, read by PiQemu's PiAudio, which the emulator pops one frame
    // per mixer sample into I2s — so NR 0xA2 gates it and --record captures it.
    // Non-owning: PiQemu (main.cpp) owns it and outlives every Emulator,
    // across cold boots too. Null when there is no Pi or its sound goes to the
    // host directly.
    class PiAudio*           pi_audio = nullptr;
    // The reader of the Pi's PL011 (its speed and format, over QEMU's QMP
    // monitor): the link follows what NextPi sets. Non-owning, PiQemu owns it,
    // like `pi_audio`. Null: the Pi stays at the kernel console's 115200 8N1.
    class PiLineSource*      pi_monitor = nullptr;

    // Host capture callbacks are reattached by init() after a cold boot.
    std::function<void(const int16_t*, int)> audio_capture_callback;
    std::function<void(uint64_t, int, uint8_t)> dac_write_callback;
};

// ---------------------------------------------------------------------------
// Machine-wide timing constants
// ---------------------------------------------------------------------------

/// Master clock frequency (28 MHz).
static constexpr uint64_t MASTER_CLOCK_HZ = 28'000'000ULL;

/// The PSG clock enable is the master clock divided by this (turbosound.vhd
/// clock_en_i, zxnext_top_issue2.vhd:1209,1217 builds it, zxnext.vhd:6995 wires it): 28 MHz / 16 = 1.75 MHz.
static constexpr uint64_t PSG_CLOCK_DIVISOR = 16;

/// Per-machine timing parameters derived from VHDL (zxula_timing.vhd).
///
/// The VHDL defines pixel-clock (7 MHz) counters per machine type.
/// Each 7 MHz pixel tick = 4 master clock cycles (28 MHz).
/// Each CPU T-state at 3.5 MHz = 2 pixel ticks = 8 master cycles.
struct MachineTiming {
    int      pixels_per_line;       // 7 MHz pixel ticks per scanline (c_max_hc + 1)
    int      lines_per_frame;       // total scanlines per frame (c_max_vc + 1)
    int      tstates_per_line;      // pixels_per_line / 2
    int      tstates_per_frame;     // tstates_per_line * lines_per_frame
    uint64_t master_cycles_per_line;  // pixels_per_line * 4
    uint64_t master_cycles_per_frame; // master_cycles_per_line * lines_per_frame
};

/// Return timing constants for the given machine type.
/// Values from ZX Spectrum Next FPGA VHDL (zxula_timing.vhd).
inline constexpr MachineTiming machine_timing(MachineType type)
{
    switch (type) {
        case MachineType::ZX48K:
            // 48K PAL: c_max_hc=447 (448 pixels), c_max_vc=311 (312 lines)
            return {448, 312, 224, 224*312, 1792, 1792ULL*312};
        case MachineType::ZX128K:
        case MachineType::ZX_PLUS3:
            // 128K/+3 PAL: c_max_hc=455 (456 pixels), c_max_vc=310 (311 lines)
            return {456, 311, 228, 228*311, 1824, 1824ULL*311};
        case MachineType::PENTAGON:
            // Pentagon: c_max_hc=447 (448 pixels), c_max_vc=319 (320 lines)
            // (zxula_timing.vhd:160,168)
            return {448, 320, 224, 224*320, 1792, 1792ULL*320};
        case MachineType::ZXN_ISSUE2:
        default:
            // ZX Next defaults to 128K timing
            return {456, 311, 228, 228*311, 1824, 1824ULL*311};
    }
}

// Legacy global constants — kept for code that doesn't yet use MachineTiming.
// These match 128K/Next timing (the most common default).
static constexpr int FRAME_RATE_HZ = 50;
static constexpr uint64_t MASTER_CYCLES_PER_FRAME = 1824ULL * 311;   // 567,264
static constexpr int LINES_PER_FRAME = 311;
static constexpr uint64_t MASTER_CYCLES_PER_LINE = 1824;
static constexpr int TSTATES_PER_LINE = 228;
static constexpr int TSTATES_PER_FRAME = 228 * 311;
// = 72 960
