// The jnext command-line option table — the SINGLE SOURCE OF TRUTH for which
// flags exist (issue #43).
//
// Before this table the flag set existed only as control flow: a 47-arm
// `if (arg == "--x")` chain in main.cpp. Nothing could enumerate it, so nothing
// could compare it to the documentation, and the docs drifted twice without a
// single gate going red (five flags entirely undocumented in dca9dcf0; a wrong
// scale range, two missing GUI menus and a non-existent status-bar indicator in
// v0.98.60).
//
// Now the flag set is DATA. main.cpp's parser dispatches from this table, so a
// flag that is not here cannot be parsed, and test/core/cli_options_test.cpp
// diffs the table against the OPTIONS section of doc/man/jnext.1.md in BOTH
// directions. Implemented-but-undocumented and documented-but-unimplemented are
// both hard failures of `make cli-check`.
//
// ADDING A FLAG: add an OptId, add a row here, add a `case` in main.cpp's
// switch (the compiler enforces that via -Wswitch), and document it in
// doc/man/jnext.1.md. Skip the last step and cli-check fails.
//
// DELIBERATE EXCEPTIONS ARE DECLARED HERE, never hidden in a checker's grep
// exclusions: Doc::UndocumentedAlias marks a flag that is intentionally absent
// from the man page, and the reason goes in a comment on its row.

#ifndef JNEXT_CORE_CLI_OPTIONS_H
#define JNEXT_CORE_CLI_OPTIONS_H

#include <array>
#include <cctype>
#include <cerrno>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace cli {

// One per accepted option spelling. Aliases get their own id only where the
// handler needs to tell them apart (--joy1/--joy2, the two keypress forms);
// pure aliases share the canonical id.
enum class OptId {
    LogLevel,
    LogFile,
    Inject,
    InjectOrg,
    InjectPc,
    InjectDelay,
    Load,
    NexArgs,
    ExperimentalNexV13,
    ExperimentalCore30303,
    Sdcard,
    SdcardDownloadConfirm,
    SdcardDownloadForce,
    SdcardUpgrade,
    SdcardReadonly,
    SdcardFileAdd,
    SdcardWritesFlatten,
    SdcardCreate,
    SdcardExportChanges,
    SdcardExportBase,
    SdcardImportChanges,
    SdcardGoBack,
    SdcardDeleteBackup,
    SdcardFileDest,
    SdcardFileForce,
    SdcardFileExtract,
    WarmStartRegenerate,
    SdcardSha256,
    SdcardWrites,
    SdcardWritesReset,
    NoSdcard,
    Sdcard2,
    Sdcard2Readonly,
    Sdcard2Writes,
    Sdcard2WritesReset,
    Floppy,
    DiskA,
    DiskB,
    DiskAReadonly,
    DiskBReadonly,
    DiskSave,
    DelayedScreenshot,
    DelayedScreenshotTime,
    DelayedScreenshotFrames,
    DelayedScreenshotLayers,
    DelayedAutomaticExit,
    DelayedAutomaticExitFrames,
    DelayedSnapshot,
    DelayedSnapshotFrames,
    SnapshotCompression,
    SnapshotMode,
    QuickSnapshotKeep,
    Machine,
    Board,
    Headless,
    Benchmark,
    BenchmarkLabel,
    Silent,
    TapeRealtime,
    TapeAutoPlay,
    NoTapeAutoPlay,
    TapeSave,
    Esp,
    NoEsp,
    EspAllow,
    EspListenAddress,
    EspDelayedDisassociateFrames,
    EspDelayedAssociateFrames,
    EspIpAddress,
    EspIpAddressAfter,
    MagicBreakpoint,
    PersistentBreakpoints,
    Debugger,
    BreakAt,
    DzrpPort,
    GdbPort,
    ZrcpPort,
    DebugChannel,
    DebugListenAddress,
    RemoteTarget,
    Script,
    ScriptKey,
    RecordScript,
    Map,
    SourceMap,
    SourceDir,
    Annotations,
    ImportSkoolkit,
    ImportGhidra,
    ExportSkoolkit,
    ExportGhidra,
    BugReport,
    EsxdosStub,
    EsxdosStubRoot,
    EsxdosStubWritable,
    MagicPort,
    MagicPortMode,
    MagicScriptPort,
    MagicScriptPortFile,
    MagicScriptPortFileAppend,
    Record,
    WavRecord,
    WavRecordStems,
    DacTrace,
    AudioLog,
    PsgRecord,
    AudioGainDb,
    AudioGainBeeperDb,
    AudioGainAy0Db,
    AudioGainAy1Db,
    AudioGainAy2Db,
    AudioGainDacDb,
    RzxPlay,
    RzxRecord,
    Speed,
    FastBoot,
    WhenSlowPrefer,
    Joy1Source,
    Joy2Source,
    Joy1Device,
    Joy2Device,
    GamepadMappings,
    MouseRelease,
    TouchKeyboard,
    JoyUartRx,
    JoyUartRxDelayFrames,
    JoyUartConnector,
    JoyUartFifo,
    JoyUartPty,
    Nextpi,
    NoNextpi,
    NextpiDir,
    NextpiRelease,
    NextpiQemu,
    NextpiAudio,
    NextpiQemuArgs,
    DelayedKeypress,
    DelayedKeypressFrames,
    DelayedNmi,
    DelayedNmiFrames,
    DelayedSdcardInsertFrames,
    DelayedSdcard2InsertFrames,
    DelayedPokFrames,
    PokTrainers,
    RewindBufferSize,
    Trace,
    Coverage,
    CompositorTrace,
    CompositorTraceFrame,
    Profile,
    ProfileOutput,
    Rtc,
    Help,
    Version,
    Set,        // GH #417
    CpuSpeed,
    Scale,
    Crt,
    FullBorder,
    InstantBoot,   // GH #643
};

// Parsed gain values plus the independent "CLI supplied this value" bits used
// for saved-configuration precedence. Keeping the option-to-slot mapping here
// makes it directly testable instead of hiding it in main.cpp control flow.
struct AudioGainArgs {
    float master = 0.0f;
    float beeper = 0.0f;
    std::array<float, 3> ay{0.0f, 0.0f, 0.0f};
    float dac = 0.0f;

    bool master_set = false;
    bool beeper_set = false;
    std::array<bool, 3> ay_set{false, false, false};
    bool dac_set = false;
};

inline bool assign_audio_gain(OptId id, float db, AudioGainArgs& gains) {
    switch (id) {
    case OptId::AudioGainDb:
        gains.master = db;
        gains.master_set = true;
        return true;
    case OptId::AudioGainBeeperDb:
        gains.beeper = db;
        gains.beeper_set = true;
        return true;
    case OptId::AudioGainAy0Db:
        gains.ay[0] = db;
        gains.ay_set[0] = true;
        return true;
    case OptId::AudioGainAy1Db:
        gains.ay[1] = db;
        gains.ay_set[1] = true;
        return true;
    case OptId::AudioGainAy2Db:
        gains.ay[2] = db;
        gains.ay_set[2] = true;
        return true;
    case OptId::AudioGainDacDb:
        gains.dac = db;
        gains.dac_set = true;
        return true;
    default:
        return false;
    }
}

// Documentation status of a spelling. Every value is a claim the alignment
// check enforces — none of them is a way to opt out of checking.
enum class Doc {
    Documented,         // MUST have an entry in the man page OPTIONS section
    UndocumentedAlias,  // deliberately absent from the man page; say why on the row
    ShortAlias,         // short form; documented inline on its long form's entry
};

struct Option {
    const char* name;   // exact spelling, including leading dashes
    int         arity;  // number of value arguments consumed after the flag
    Doc         doc;
    OptId       id;
    // The metavars shown after the name in `--help` ("FILE", "SECS KEY", ""),
    // and the description printed beside it. `\n` starts a continuation line;
    // print_usage() supplies the indentation.
    //
    // THEY LIVE HERE BECAUSE `--help` IS GENERATED FROM THIS TABLE. It used to
    // be a 149-line hand-written literal in main.cpp that nothing compared
    // against anything: `make cli-check` diffs this table against the MAN PAGE,
    // so three flags added in GH #246 were in the table, the man page, USAGE.md
    // and the user guide, and absent from `--help` — with every gate green.
    // That is exactly the drift this table was introduced to end, surviving on
    // the one surface it did not reach. A flag cannot now be added without its
    // help text, because the row will not compile without it.
    const char* args;
    const char* help;
    // A run with this option never opens the main window: it is a command that copies and exits (or
    // prints and exits), one of that command's companions (which are refused when given alone), or
    // --headless. startup_report::classify reads it, so a refusal of such a command line goes to the
    // terminal and never to a message box nobody is there to dismiss.
    bool terminal = false;
};

// The table. Order is the man page's reading order, which keeps a diff of the
// two sides readable when the check fires.
inline constexpr Option OPTIONS[] = {
    // Machine and program
    { "--machine", 1, Doc::Documented, OptId::Machine,
      "TYPE",
      "Machine type: 48k, 128k, plus3, pentagon, next (default)" },
    { "--board", 1, Doc::Documented, OptId::Board,
      "BOARD",
      "Next board: issue2 (default), issue4, issue5 (or ks1, ks2, ks3)" },
    { "--load", 1, Doc::Documented, OptId::Load,
      "FILE",
      "Load a program file (auto-detect format by extension)\n"
      "Supported: .nex, .jns, .sna, .szx, .z80, .tap, .tzx, .wav, .rzx,\n"
      ".dsk (a floppy disk, into drive A; needs --board issue5)\n"
      "(.rzx is accepted here and plays back, as --rzx-play)\n"
      "A .zip archive holding one such program loads that program;\n"
      "a NEX in it also gets its directory in the archive, through\n"
      "the esxDOS stand-in" },
    { "--nex-args", 1, Doc::Documented, OptId::NexArgs,
      "LINE",
      "Argument line for a NEX V1.3 program: placed in the CLI\n"
      "buffer its header declares, with DE pointing at it.\n"
      "Truncated to that buffer's size. V1.3 files only." },
    // GH #228 — NEX V1.3 is experimental and unsupported; without this flag a
    // --load of a NEX whose header version exceeds V1.2 is refused.
    { "--experimental-nex-v1.3", 0, Doc::Documented, OptId::ExperimentalNexV13,
      "",
      "Allow loading NEX V1.3 files. V1.3 is an experimental\n"
      "format and is NOT supported in any way; without this flag\n"
      "a NEX above V1.2 is refused. V1.0-V1.2 are unaffected." },
    // GH #629 -- experimental core 3.03.03 mode; without it jnext behaves as
    // the 3.02.03 core it models.
    { "--experimental-core-30303", 0, Doc::Documented, OptId::ExperimentalCore30303,
      "",
      "Experimental core 3.03.03 mode: 28 MHz zero wait states and the\n"
      "zxnDDMA (2D, fill, transparent, X,Y), the NEXTREG A,n read\n"
      "instruction, the NR 0x07 turbo timings; NextReg 0x01 = 3.03.03.\n"
      "Unsupported; based on release notes and measurements, not the VHDL.\n"
      "Without it jnext behaves as core 3.02.03." },
    { "--sdcard", 1, Doc::Documented, OptId::Sdcard,
      "FILE",
      "Mount SD card image FILE (.img or .mmc). If omitted, jnext falls\n"
      "back to ~/.jnext/sdcard/ (offering to download the image)." },
    // Backward-compatibility alias for --sdcard, deliberately never documented:
    // it exists so older scripts keep working, and promoting it to the man page
    // would advertise a second spelling nobody should start using.
    { "--sd-card", 1, Doc::UndocumentedAlias, OptId::Sdcard,
      "FILE",
      "Back-compatibility alias for --sdcard (hidden)." },
    // GH #568: the first card's options also take the spelling that names the card's number, the way
    // --sdcard2 names the second one. Same option, same arity: only the spelling differs. They are
    // UndocumentedAlias rows (CLI-TBL-05: one documented spelling per option) and absent from
    // `--help`; the man page names them in prose inside the canonical option's entry.
    { "--sdcard1", 1, Doc::UndocumentedAlias, OptId::Sdcard,
      "FILE",
      "Alias of --sdcard." },
    { "--sdcard-download-confirm", 0, Doc::Documented, OptId::SdcardDownloadConfirm,
      "",
      "Skip the download prompt and proceed automatically" },
    { "--sdcard-download-force", 0, Doc::Documented, OptId::SdcardDownloadForce,
      "",
      "Force re-download + re-patch of the default-location\n"
      "image (~/.jnext/sdcard/) to recover a corrupted one. Ignored\n"
      "when --sdcard is given (an explicit path always wins)." },
    { "--sdcard-upgrade", 1, Doc::Documented, OptId::SdcardUpgrade,
      "MODE",
      "What to do when the default-location card is of an older\n"
      "NextZXOS distribution than the one jnext downloads: ask (the\n"
      "default in the GUI; forgets a \"do not ask again\"), yes\n"
      "(upgrade it, carrying your files over and keeping the old\n"
      "card as a backup), fresh (a new card, nothing carried over,\n"
      "the old card kept as the backup), no (keep it this run) or\n"
      "never (keep it and do not offer this distribution again).\n"
      "Refused with --sdcard (an explicit card is never offered an\n"
      "upgrade)." },
    { "--sdcard-readonly", 0, Doc::Documented, OptId::SdcardReadonly,
      "",
      "Open the SD image read-only; the host file is never written" },
    { "--sdcard1-readonly", 0, Doc::UndocumentedAlias, OptId::SdcardReadonly,
      "",
      "Alias of --sdcard-readonly." },
    // GH #269 — the copy-and-exit SD-card mode. No emulation is started; the
    // exit status says what happened (see jnext(1) EXIT STATUS).
    { "--sdcard-file-add", 1, Doc::Documented, OptId::SdcardFileAdd,
      "FILE",
      "Copy host FILE, or a whole directory, into the SD image\n"
      "(or, with --sdcard-writes, into that FILE) and exit without\n"
      "starting emulation. Lands in the card\n"
      "root under its own name unless --sdcard-file-dest says\n"
      "otherwise. Given once per run.", true },
    { "--sdcard-file-dest", 1, Doc::Documented, OptId::SdcardFileDest,
      "PATH",
      "Optional: the card path --sdcard-file-add's FILE becomes,\n"
      "as an absolute path (e.g. /NEXTZXOS/DRV-A.DSK; '/' merges\n"
      "a directory into the root). Missing directories are created.", true },
    { "--sdcard-file-force", 0, Doc::Documented, OptId::SdcardFileForce,
      "",
      "Let --sdcard-file-add replace existing files. Without\n"
      "it an existing destination is refused, untouched.", true },
    // GH #557 - the other direction: a terminal command like --sdcard-file-add, same exit statuses.
    { "--sdcard-file-extract", 1, Doc::Documented, OptId::SdcardFileExtract,
      "PATH",
      "Copy the file or directory at PATH on the SD card (a card path\n"
      "such as /GAMES/game.nex; long or 8.3 names, any case) into the\n"
      "current directory under its own name, and exit without starting\n"
      "emulation. A local file or directory of that name is refused,\n"
      "untouched. Given once per run.", true },
    // GH #555 - rescue verbs: terminal commands like --sdcard-file-add. They share its exit statuses.
    // GH #640 - a terminal command that makes a card; it resolves, provisions and mounts none.
    { "--sdcard-create", 2, Doc::Documented, OptId::SdcardCreate,
      "FILE SIZE",
      "Create FILE, a new empty SD card image of SIZE (64M to 32G;\n"
      "M and G are MiB and GiB), FAT32, stored sparse where the host\n"
      "filesystem has holes, and exit without starting emulation.\n"
      "An existing FILE is refused, untouched. The card has no\n"
      "NextZXOS on it: use it as the second card, or copy files\n"
      "onto it. Exits 0 done, 1 usage, 3 failed, 4 FILE exists.", true },
    { "--sdcard-writes-flatten", 1, Doc::Documented, OptId::SdcardWritesFlatten,
      "OUT",
      "Write OUT, a plain image of the card with the --sdcard-writes\n"
      "FILE laid over it (what the machine sees), and exit without\n"
      "starting emulation. Any FAT tool can open OUT. Needs\n"
      "--sdcard-writes; refuses an OUT that exists.", true },
    { "--sdcard-go-back", 0, Doc::Documented, OptId::SdcardGoBack,
      "",
      "Go back to the previous SD card an upgrade kept in previous/\n"
      "next to the default card: the card now in use becomes the\n"
      "backup (a swap, your writes files included), and the\n"
      "distribution you left is not offered again. Exits without\n"
      "starting emulation: 0 done, 2 there is no previous card, 3\n"
      "failed with nothing changed, 4 the card is in use by another\n"
      "jnext. Refused with --sdcard.", true },
    { "--sdcard-delete-backup", 0, Doc::Documented, OptId::SdcardDeleteBackup,
      "",
      "Delete the previous SD card an upgrade kept in previous/ and\n"
      "give its disk space back; nothing else is touched. Exits\n"
      "without starting emulation, with the statuses of\n"
      "--sdcard-go-back. Refused with --sdcard.", true },
    { "--sdcard-export-changes", 1, Doc::Documented, OptId::SdcardExportChanges,
      "DIR",
      "Copy the files you added or changed on the card (as the\n"
      "machine sees it: the card plus any --sdcard-writes FILE) into\n"
      "DIR, with the list CHANGES.txt, and exit without starting\n"
      "emulation. Compared against the card as jnext made it, else\n"
      "--sdcard-export-base, else the card itself when there is a\n"
      "--sdcard-writes FILE. DIR must be empty or new.", true },
    { "--sdcard-export-base", 1, Doc::Documented, OptId::SdcardExportBase,
      "FILE",
      "With --sdcard-export-changes: the image the card was made\n"
      "from, to compare against (a raw distribution image is fine).", true },
    { "--sdcard-import-changes", 1, Doc::Documented, OptId::SdcardImportChanges,
      "DIR",
      "Put the files of a --sdcard-export-changes DIR onto the card\n"
      "(or into the --sdcard-writes FILE) and exit without starting\n"
      "emulation. Files that exist are replaced; nothing is deleted;\n"
      "CHANGES.txt is required.", true },
    { "--warm-start-regenerate", 0, Doc::Documented, OptId::WarmStartRegenerate,
      "",
      "Discard the cached warm-start recording and take a fresh one\n"
      "on the next --load of a .nex. A --load runs the program on a\n"
      "recording of a real firmware boot (nextboot.rom -> TBBLUE.FW\n"
      "-> NextZXOS) by default; use this after changing the firmware\n"
      "or NextZXOS on the card." },
    { "--sdcard-sha256", 1, Doc::Documented, OptId::SdcardSha256,
      "HEX",
      "The SHA-256 of the --sdcard image, as the caller has already\n"
      "checked it. The warm-start recording is keyed on it instead\n"
      "of on the image's size and modification time. jnext does not\n"
      "hash the image: HEX must describe the file as it is. The\n"
      "browser build uses this flag, because its page rewrites the\n"
      "card into memory on every visit and has already checked the\n"
      "hash. Needs --sdcard. A recording taken after jnext has\n"
      "written to the card in this run is used, but not cached." },
    { "--sdcard-writes", 1, Doc::Documented, OptId::SdcardWrites,
      "FILE",
      "Keep the guest's writes to the SD card in FILE instead of\n"
      "the image: the image is opened read-only and never changes,\n"
      "and FILE's sectors are laid over it whenever the card is\n"
      "mounted, so the writes survive the next run. FILE belongs to\n"
      "one image (its --sdcard-sha256, else its size and\n"
      "modification time): one made against another image is\n"
      "refused. Created at the first write. Also keeps the one\n"
      "file the esxDOS stand-in holds for a directly loaded NEX,\n"
      "stored when the program closes it. Excludes\n"
      "--sdcard-readonly; --sdcard-file-add then copies into FILE." },
    { "--sdcard1-writes", 1, Doc::UndocumentedAlias, OptId::SdcardWrites,
      "FILE",
      "Alias of --sdcard-writes." },
    { "--sdcard-writes-reset", 0, Doc::Documented, OptId::SdcardWritesReset,
      "",
      "Discard the writes kept in the --sdcard-writes FILE (the\n"
      "stand-in's file included) before the card is mounted. Needs\n"
      "--sdcard-writes. A file that is\n"
      "not a jnext SD-writes file is refused, never removed." },
    { "--sdcard1-writes-reset", 0, Doc::UndocumentedAlias, OptId::SdcardWritesReset,
      "",
      "Alias of --sdcard-writes-reset." },
    { "--no-sdcard", 0, Doc::Documented, OptId::NoSdcard,
      "",
      "Run a directly loaded NEX with no SD card: no NextZXOS, no\n"
      "ROMs, no warm start. The NEX starts on the synthetic machine\n"
      "and its files come from the esxDOS stand-in: implies\n"
      "--esxdos-stub (its own directory), or give --esxdos-stub-root.\n"
      "The first ROM code the program runs is logged as an error;\n"
      "DivMMC, Multiface and the NMI buttons are off. Needs --load\n"
      "of a .nex on the Next; excludes every --sdcard and --sdcard2\n"
      "option, --warm-start-regenerate,\n"
      "--delayed-sdcard-insert-frames,\n"
      "--delayed-sdcard2-insert-frames and --delayed-nmi" },
    // GH #505 - the second SD card (the board's second socket; NextZXOS maps it
    // to the next drive letter, D: with a one-partition card 0).
    { "--sdcard2", 1, Doc::Documented, OptId::Sdcard2,
      "FILE",
      "Mount SD card image FILE (.img or .mmc) in the second SD card slot,\n"
      "which NextZXOS sees as the next drive after the first card's\n"
      "partitions (D: for a one-partition first card). No download,\n"
      "no default: the slot is empty unless this is given. ROMs are\n"
      "read from the first card only. Not in the browser build." },
    { "--sdcard2-readonly", 0, Doc::Documented, OptId::Sdcard2Readonly,
      "",
      "Open the second SD card image read-only; the host file is\n"
      "never written. Needs --sdcard2." },
    { "--sdcard2-writes", 1, Doc::Documented, OptId::Sdcard2Writes,
      "FILE",
      "Keep the guest's writes to the second SD card in FILE\n"
      "instead of the image, as --sdcard-writes does for the first\n"
      "card (FILE belongs to the image's size and modification\n"
      "time). Needs --sdcard2; excludes --sdcard2-readonly." },
    { "--sdcard2-writes-reset", 0, Doc::Documented, OptId::Sdcard2WritesReset,
      "",
      "Discard the writes kept in the --sdcard2-writes FILE before\n"
      "the card is mounted. Needs --sdcard2-writes." },
    // GH #657 - the +3 floppy interface on the expansion bus of the issue 5 (KS3) board. All of
    // them need --board issue5. --disk-a / --disk-b attach the interface by themselves.
    { "--floppy", 0, Doc::Documented, OptId::Floppy,
      "",
      "Attach the +3 floppy interface (uPD765A, drives A and B) to the\n"
      "issue 5 (KS3) board; needs --board issue5. With --machine plus3\n"
      "jnext turns it on at power-on (NextREG 0x81 = 0x08, 0x80 = 0x88);\n"
      "on the Next the program does that." },
    { "--disk-a", 1, Doc::Documented, OptId::DiskA,
      "FILE",
      "Insert the DSK/EDSK image FILE in drive A (attaches the\n"
      "interface). The file is written only by Save or --disk-save." },
    { "--disk-b", 1, Doc::Documented, OptId::DiskB,
      "FILE",
      "Insert the DSK/EDSK image FILE in drive B, as --disk-a." },
    { "--disk-a-readonly", 0, Doc::Documented, OptId::DiskAReadonly,
      "",
      "Write protect the disk in drive A at start." },
    { "--disk-b-readonly", 0, Doc::Documented, OptId::DiskBReadonly,
      "",
      "Write protect the disk in drive B at start." },
    { "--disk-save", 0, Doc::Documented, OptId::DiskSave,
      "",
      "Write changed disks back to their files at exit." },
    // GH #417 - the three Startup settings that have a menu of their own
    // (Machine > CPU Speed, View > Scale, View > CRT) and so get a flag; every
    // other jnext.conf setting is reached with --set.
    { "--cpu-speed", 1, Doc::Documented, OptId::CpuSpeed,
      "MHZ",
      "CPU speed the machine starts at: 3.5, 7, 14 or 28 (the\n"
      "same as --set startup.cpu_speed=0..3). A starting value:\n"
      "NextZXOS sets its own speed while it boots" },
    { "--scale", 1, Doc::Documented, OptId::Scale,
      "N",
      "Window scale 1..3 for this run, overriding the saved\n"
      "Preferences value (Qt window only)" },
    { "--crt", 1, Doc::Documented, OptId::Crt,
      "EFFECT",
      "CRT effect for this run: off, scanlines, soft, tv or pc\n"
      "(the Preferences pop-up's choices; soft, tv and pc need\n"
      "the GPU shader). Qt window and browser build" },
    { "--full-border", 0, Doc::Documented, OptId::FullBorder,
      "",
      "Show the whole picture the Next's HDMI output carries (the\n"
      "border around the 320x256 area), in the window and in\n"
      "screenshots. The same as --set startup.full_border=true" },
    { "--speed", 1, Doc::Documented, OptId::Speed,
      "PERCENT",
      "Emulator speed as % (50=half, 100=normal, 200=2x, 400=4x)" },
    { "--fast-boot", 1, Doc::Documented, OptId::FastBoot,
      "SECONDS",
      "Run the first SECONDS (0..60, 0=off, default 15) of a\n"
      "plain Next start at maximum speed, sound off; any key\n"
      "returns to normal speed" },
    { "--instant-boot", 0, Doc::Documented, OptId::InstantBoot,
      "",
      "Start a plain Next from a recording of the firmware boot,\n"
      "straight into NextZXOS. The same as\n"
      "--set startup.instant_boot=true" },
    { "--when-slow-prefer", 1, Doc::Documented, OptId::WhenSlowPrefer,
      "WHAT",
      "What to sacrifice when the host cannot emulate in\n"
      "real time: 'audio' (default: keep the sound smooth,\n"
      "drop video frames) or 'video' (show every frame, run\n"
      "slower than real time, sound stutters)" },
    { "--joy1-source", 1, Doc::Documented, OptId::Joy1Source,
      "SRC",
      "Host source for Joy 1 (port 0x1F): 'sdl' (autodetected\n"
      "gamepad, default), 'keys' (host arrow keys + Space=fire)\n"
      "or 'none'" },
    { "--joy2-source", 1, Doc::Documented, OptId::Joy2Source,
      "SRC",
      "Host source for Joy 2 (port 0x37): 'sdl' (default), 'keys'\n"
      "(only one connector may use 'keys') or 'none'" },
    { "--joy1-device", 1, Doc::Documented, OptId::Joy1Device,
      "ID",
      "Physical controller for Joy 1 (port 0x1F), by the id\n"
      "jnext logs when it connects (32 hex digits, optionally\n"
      "#N); used while the connector's source is 'sdl'. An empty\n"
      "ID means Automatic (the first free controller)" },
    { "--joy2-device", 1, Doc::Documented, OptId::Joy2Device,
      "ID",
      "Physical controller for Joy 2 (port 0x37); same form\n"
      "as --joy1-device" },
    { "--gamepad-mappings", 1, Doc::Documented, OptId::GamepadMappings,
      "FILE",
      "Controller mappings in SDL's gamecontrollerdb.txt\n"
      "format, applied on top of SDL's own (fixes a pad whose\n"
      "buttons or directions come out wrong). Empty = SDL's own only" },
    { "--mouse-release", 1, Doc::Documented, OptId::MouseRelease,
      "METHOD",
      "How a captured mouse is released: 'ctrl-alt' (default;\n"
      "Alt+Cmd in the Qt GUI on macOS), 'middle-click' or 'esc'.\n"
      "The middle click or Esc is not passed to the program.\n"
      "Wins over the saved GUI preference for this run" },
    { "--touch-keyboard", 1, Doc::Documented, OptId::TouchKeyboard,
      "MODE",
      "Browser page: the on-screen Spectrum keyboard. 'auto'\n"
      "(default): shown on a phone or tablet; 'on': always;\n"
      "'off': never. No effect outside a browser page" },
    // GH #251 — a serial cable in a joystick socket, whose bytes reach the guest
    // through the NR 0x0B I/O-mode mux rather than either UART header. It exists
    // because nothing on the command line could put a byte on that pin, so a
    // dezogif / DeZog serial build had no bench at all. The tempting stand-in —
    // pointing `--esp` at the problem — would have passed even with the mux
    // completely wrong, since the ESP path ignores NR 0x0B entirely.
    { "--joy-uart-rx", 1, Doc::Documented, OptId::JoyUartRx,
      "FILE",
      "Attach FILE as a serial byte source on the joystick-port\n"
      "UART RX pin. Bytes arrive paced at the receiving channel's\n"
      "baud, and only while NR 0x0B selects UART mode (bits 7+5)\n"
      "on this cable's connector (bit 4); bit 0 picks UART 0 or 1.\n"
      "Bytes sent while the guest is not listening are LOST, as on\n"
      "the wire - schedule them with --joy-uart-rx-delay-frames" },
    { "--joy-uart-rx-delay-frames", 1, Doc::Documented, OptId::JoyUartRxDelayFrames,
      "N",
      "Hold the --joy-uart-rx stream for N frames before the first\n"
      "byte arrives (default 0). This is how a byte is made to land\n"
      "while the program is already running, rather than being spent\n"
      "before it has set NR 0x0B up" },
    { "--joy-uart-connector", 1, Doc::Documented, OptId::JoyUartConnector,
      "N",
      "Which joystick socket the --joy-uart-rx cable is in: 1 or 2\n"
      "(default 2, the connector a real rig uses). NR 0x0B bit 4\n"
      "selects the connector the machine reads, so a guest that\n"
      "selects the other one hears nothing" },
    // GH #252 — the LIVE, bidirectional form of the same cable. --joy-uart-rx
    // above is a recording: the file is read whole at startup and clocked out,
    // so a FIFO would block until its writer closed, a socket would not open at
    // all and a pty would never end. These two attach a real host endpoint that
    // jnext reads AND writes while the machine runs, which is what lets a
    // debugger on the host hold a conversation with the guest.
    { "--joy-uart-fifo", 1, Doc::Documented, OptId::JoyUartFifo,
      "PATH",
      "Attach a live bidirectional serial cable on the joystick-port\n"
      "UART, as a pair of FIFOs named from PATH: PATH.rx carries\n"
      "host->Next and PATH.tx carries Next->host. Either is created\n"
      "if missing. Nothing blocks: with no peer attached, received\n"
      "bytes are simply absent and transmitted bytes are dropped,\n"
      "and a peer that leaves and comes back is picked up again" },
    { "--joy-uart-pty", 0, Doc::Documented, OptId::JoyUartPty,
      "",
      "As --joy-uart-fifo, but allocate a pseudo-terminal and log\n"
      "the slave device path. This is the form a serial client such\n"
      "as DeZog opens, since it wants one serial device rather than\n"
      "a pair of pipes. Both are POSIX-only" },
    // NextPi on UART 1: one enabler with defaults, and one optional flag for each
    // other setting of the Preferences > NextPi tab (directory, release, QEMU,
    // audio, extra QEMU arguments), which also live in the [nextpi] config
    // section. jnext does not emulate the Pi; it runs NextPi under QEMU, downloading it on first use like the SD card image.
    { "--nextpi", 0, Doc::Documented, OptId::Nextpi,
      "",
      "Start NextPi under QEMU (qemu-system-arm,\n"
      "raspi0), connected to UART 1, the Pi GPIO header's UART.\n"
      "The first run offers to download NextPi (about 6 GB) into\n"
      "~/.jnext/nextpi. Needs QEMU installed" },
    { "--no-nextpi", 0, Doc::Documented, OptId::NoNextpi,
      "",
      "Do not start NextPi this run, overriding a saved\n"
      "GUI preference that enables it" },
    { "--nextpi-dir", 1, Doc::Documented, OptId::NextpiDir,
      "DIR",
      "NextPi directory for this run (default ~/.jnext/nextpi),\n"
      "overriding the saved Preferences value. Used when NextPi starts" },
    { "--nextpi-release", 1, Doc::Documented, OptId::NextpiRelease,
      "NAME",
      "NextPi release for this run: a release name on the mirror\n"
      "or latest (default 1_93D), overriding the saved value" },
    { "--nextpi-qemu", 1, Doc::Documented, OptId::NextpiQemu,
      "PROGRAM",
      "QEMU program for this run (default qemu-system-arm on PATH),\n"
      "overriding the saved value" },
    { "--nextpi-audio", 1, Doc::Documented, OptId::NextpiAudio,
      "SPEC",
      "Where the Pi's sound goes for this run: empty (the Next's\n"
      "mixer), host, a QEMU audio driver, none, or wav:FILE" },
    { "--nextpi-qemu-args", 1, Doc::Documented, OptId::NextpiQemuArgs,
      "\"ARGS\"",
      "Extra QEMU arguments for this run, added after jnext's own;\n"
      "split on spaces, with '...' and \"...\" keeping spaces" },
    { "--tape-realtime", 0, Doc::Documented, OptId::TapeRealtime,
      "",
      "Use real-time tape loading (simulates actual loading speed)" },
    { "--tape-auto-play", 0, Doc::Documented, OptId::TapeAutoPlay,
      "",
      "Automatic tape play/stop on for this run (the default):\n"
      "real-time deck stops in a silent gap between blocks while\n"
      "nothing reads the tape, and resumes when a program does" },
    { "--no-tape-auto-play", 0, Doc::Documented, OptId::NoTapeAutoPlay,
      "",
      "Automatic tape play/stop off for this run: the deck runs\n"
      "straight through, overriding a saved GUI preference" },
    { "--tape-save", 1, Doc::Documented, OptId::TapeSave,
      "FILE",
      "Save to tape, appending to FILE; the extension picks the\n"
      "format. .tzx / .wav record the tape output (MIC), so a\n"
      "program's own saver is captured too; any other name (.tap)\n"
      "takes only blocks SAVEd through the 48K ROM SA-BYTES\n"
      "routine. ROM saves are instant (trap at 0x04C2)." },
    { "--esxdos-stub", 0, Doc::Documented, OptId::EsxdosStub,
      "",
      "Answer a few RST $08 esxDOS calls (version, one in-memory\n"
      "file, .RUN sibling NEX) for any program; a directly loaded\n"
      "NEX gets more automatically, and with no --esxdos-stub-root\n"
      "its own directory is served read-only. A NEX from a .zip\n"
      "that holds its data files gets its directory in the\n"
      "archive with no flag at all. Not for use with NextZXOS" },
    { "--esxdos-stub-root", 1, Doc::Documented, OptId::EsxdosStubRoot,
      "DIR",
      "Serve host directory DIR to the guest through the esxDOS\n"
      "file and directory calls, instead of the single in-memory\n"
      "file. Overrides the default root, the directory of the\n"
      "loaded NEX, and the directory of a NEX from a .zip that\n"
      "holds its data files. Implies --esxdos-stub. Read-only unless\n"
      "--esxdos-stub-writable is also given.\n"
      "SEEN BY: a NEX loaded with --load, and dot commands.\n"
      "NOT SEEN BY: NextZXOS - its Browser, file selector, BASIC\n"
      "and loader read the SD-card image directly and never reach\n"
      "the RST $08 hook, so none of them can see DIR. This is\n"
      "permanent, not a current limitation. To put a file where\n"
      "NextZXOS can see it, copy it into the SD-card image." },
    { "--esxdos-stub-writable", 0, Doc::Documented, OptId::EsxdosStubWritable,
      "",
      "Allow the guest to create, truncate, write, delete and\n"
      "rename files, make and remove directories and set the\n"
      "read-only bit of files under --esxdos-stub-root (or the\n"
      "NEX's directory, or the extracted copy of a NEX's directory\n"
      "from a .zip). Off by default: a guest write is a real\n"
      "host side effect, and rewinding the emulator cannot undo it" },
    { "--rtc", 1, Doc::Documented, OptId::Rtc,
      "\"YYYY-MM-DD HH:MM:SS\"",
      "Pin the RTC to a fixed date/time (frozen clock)\n"
      "instead of following the host clock. Makes boot\n"
      "screenshots deterministic (regression tests).\n"
      "ISO form YYYY-MM-DDTHH:MM:SS also accepted." },
    { "--silent", 0, Doc::Documented, OptId::Silent,
      "",
      "Disable all sound output (beeper, AY/YM x3, DAC/\n"
      "Covox/Specdrum). No audio device is opened, and the\n"
      "emulator skips PSG/mixer sample synthesis entirely -\n"
      "can measurably speed up CPU-bound runs. Tape loading\n"
      "(EAR input) is unaffected." },
    { "--inject", 1, Doc::Documented, OptId::Inject,
      "FILE",
      "Load raw binary FILE into RAM (see --inject-org, --inject-pc)" },
    { "--inject-org", 1, Doc::Documented, OptId::InjectOrg,
      "ADDR",
      "Load address for --inject (hex, default 8000)" },
    { "--inject-pc", 1, Doc::Documented, OptId::InjectPc,
      "ADDR",
      "Entry point for --inject (hex, default = --inject-org value)" },
    { "--inject-delay", 1, Doc::Documented, OptId::InjectDelay,
      "N",
      "Wait N frames before injecting (default 0; use ~100 if the\n"
      "binary calls ROM routines that need system variable setup)" },

    // Networking (ESP-01 WiFi). Default OFF, and BOTH directions are spelled
    // out: --no-esp exists because the enable can also come from the saved GUI
    // preference, and a security capability the user cannot force off for one
    // run is one they cannot audit. (Contrast --silent, whose saved form has no
    // CLI negation — but --silent cannot reach the network.)
    { "--esp", 0, Doc::Documented, OptId::Esp,
      "",
      "Enable the emulated ESP-01 WiFi module on UART 0.\n"
      "OFF by default: it gives the guest an outbound TCP\n"
      "pipe out of the emulator. Loopback, link-local and\n"
      "cloud-metadata addresses are always refused; your\n"
      "own LAN (RFC1918) is reachable." },
    { "--no-esp", 0, Doc::Documented, OptId::NoEsp,
      "",
      "Force the ESP off for this run, overriding a saved\n"
      "GUI preference that enables it" },
    // Repeatable: each occurrence appends one host.
    { "--esp-allow", 1, Doc::Documented, OptId::EspAllow,
      "HOST",
      "Only let the guest connect to HOST. ONE host per\n"
      "option, repeat it for more (a comma is rejected, not\n"
      "a separator); matching is exact and case-insensitive,\n"
      "and an IP literal must be listed as itself. Without\n"
      "any --esp-allow the guest may name any host." },
    // The INBOUND half (GH #210). Defaults to loopback, so widening it is an
    // explicit act recorded on the command line — the whole of the owner
    // decision in ESP01-EMULATOR-DESIGN.md §13.4. There is deliberately no
    // saved-configuration form: a listening address that could arrive from a
    // config file is one the user cannot audit by reading the command they ran.
    { "--esp-listen-address", 1, Doc::Documented, OptId::EspListenAddress,
      "ADDR",
      "Bind AT+CIPSERVER to ADDR (default 127.0.0.1).\n"
      "A numeric IP, never a name. The default means a\n"
      "guest that opens a server is reachable only from\n"
      "this machine; widening it (e.g. 0.0.0.0) exposes\n"
      "the guest to the network and is deliberate." },
    // GH #246 — a scheduled WiFi outage, so a headless bench can execute the
    // guest code that handles one. Named to sit in BOTH families at once:
    // `--esp*` for the module, `--delayed-*-frames` for the scheduling.
    { "--esp-delayed-disassociate-frames", 1, Doc::Documented, OptId::EspDelayedDisassociateFrames,
      "N",
      "Take the module off its WiFi network after N frames,\n"
      "as if the access point had gone away. AT+CIFSR then\n"
      "reports 0.0.0.0. Nothing else changes: open connections\n"
      "keep running and no WIFI DISCONNECT is sent." },
    { "--esp-delayed-associate-frames", 1, Doc::Documented, OptId::EspDelayedAssociateFrames,
      "N",
      "Put it back on the network after N frames, with the same\n"
      "address. Requires --esp-delayed-disassociate-frames, and\n"
      "N must be greater than its value." },
    // GH #246 — the address the module REPORTS. Deliberately not next to
    // --esp-listen-address in meaning despite sitting next to it here: that
    // one is a socket boundary the kernel enforces, this one is a string in a
    // reply. Nothing binds it.
    { "--esp-ip-address", 1, Doc::Documented, OptId::EspIpAddress,
      "ADDR",
      "Station address the module REPORTS to the guest\n"
      "(AT+CIFSR / AT+CIPSTA?), default 192.168.1.50. Cosmetic:\n"
      "nothing binds it and nothing routes through it - that is\n"
      "--esp-listen-address. A name and 0.0.0.0 are refused." },
    // GH #247 — the address AFTER the outage. Separate from the one above
    // because the whole value of it is that the two can DIFFER: a stub that
    // caches its address at bring-up is correct across an A -> 0.0.0.0 -> A
    // outage, so that sequence cannot tell a stub that re-reads from one that
    // does not.
    { "--esp-ip-address-after", 1, Doc::Documented, OptId::EspIpAddressAfter,
      "ADDR",
      "Address AT+CIFSR reports once the outage ENDS, when it\n"
      "differs from the one before it (a DHCP lease that expired\n"
      "during a long outage, or a router that reassigned).\n"
      "Defaults to the pre-outage address. Requires\n"
      "--esp-delayed-associate-frames. Same refusals as\n"
      "--esp-ip-address." },

    // Recording and playback
    { "--record", 1, Doc::Documented, OptId::Record,
      "FILE",
      "Record video/audio to FILE (MP4, requires ffmpeg)" },
    { "--wav-record", 1, Doc::Documented, OptId::WavRecord,
      "FILE",
      "Record mixed stereo audio to a 44.1 kHz PCM WAV;\n"
      "works headless and does not require ffmpeg" },
    { "--wav-record-stems", 1, Doc::Documented, OptId::WavRecordStems,
      "DIR",
      "Record per-source WAV stems in DIR (ay0-2, dac, beeper, pi, mix),\n"
      "before host gain and mutes; they sum to mix.wav" },
    { "--dac-trace", 1, Doc::Documented, OptId::DacTrace,
      "FILE",
      "Record timestamped physical DAC writes to CSV" },
    { "--audio-log", 1, Doc::Documented, OptId::AudioLog,
      "FILE",
      "Record decoded audio writes (AY, DAC, NR 0x2C-0x2E mirrors, beeper)\n"
      "to CSV" },
    { "--psg-record", 1, Doc::Documented, OptId::PsgRecord,
      "FILE",
      "Record each AY chip's register stream as .psg: FILE for AY#0,\n"
      "FILE-ay1 / FILE-ay2 for AY#1 / AY#2 (created at their first write)" },
    { "--audio-gain-db", 1, Doc::Documented, OptId::AudioGainDb,
      "DB",
      "Host audio gain in dB (-24..+24, default 0);\n"
      "PCM overflow saturates" },
    { "--audio-gain-beeper-db", 1, Doc::Documented, OptId::AudioGainBeeperDb,
      "DB",
      "Beeper host gain (-24..+24 dB)" },
    { "--audio-gain-ay0-db", 1, Doc::Documented, OptId::AudioGainAy0Db,
      "DB",
      "TurboSound AY #0 host gain (-24..+24 dB)" },
    { "--audio-gain-ay1-db", 1, Doc::Documented, OptId::AudioGainAy1Db,
      "DB",
      "TurboSound AY #1 host gain (-24..+24 dB)" },
    { "--audio-gain-ay2-db", 1, Doc::Documented, OptId::AudioGainAy2Db,
      "DB",
      "TurboSound AY #2 host gain (-24..+24 dB)" },
    { "--audio-gain-dac-db", 1, Doc::Documented, OptId::AudioGainDacDb,
      "DB",
      "DAC-family host gain (-24..+24 dB)" },
    { "--rzx-play", 1, Doc::Documented, OptId::RzxPlay,
      "FILE",
      "Play back an RZX recording file" },
    { "--rzx-record", 1, Doc::Documented, OptId::RzxRecord,
      "FILE",
      "Record input to an RZX file" },
    { "--rewind-buffer-size", 1, Doc::Documented, OptId::RewindBufferSize,
      "N",
      "Number of frame snapshots to store for rewind (default 0=off)" },
    { "--trace", 0, Doc::Documented, OptId::Trace,
      "",
      "Enable the per-instruction trace log (10K-entry ring;\n"
      "implied by --rewind-buffer-size N with N>0)" },
    { "--coverage", 0, Doc::Documented, OptId::Coverage,
      "",
      "Record memory coverage (executed, read and written bytes per\n"
      "page) from the start; see Debug > Coverage" },

    // Headless and automation
    { "--headless", 0, Doc::Documented, OptId::Headless,
      "",
      "Run without display/audio (for automated testing)", true },
    { "--benchmark", 1, Doc::Documented, OptId::Benchmark,
      "N",
      "Headless-only: run exactly N frames uncapped, then\n"
      "print one machine-parseable BENCH line (wall s, fps,\n"
      "T-states/s, T-states/frame, CPU speed, host core, build\n"
      "type) plus a human summary to stdout, and exit", true },
    { "--benchmark-label", 1, Doc::Documented, OptId::BenchmarkLabel,
      "NAME",
      "Workload label printed verbatim in the BENCH line\n"
      "(default: loaded file's basename, or boot-<machine>).\n"
      "No whitespace (the BENCH line is space-delimited)", true },
    { "--delayed-screenshot", 1, Doc::Documented, OptId::DelayedScreenshot,
      "FILE",
      "Save a screenshot after a delay. The format comes from\n"
      "FILE's extension: .scr writes the raw ULA screen memory\n"
      "(6912 bytes, or 12288 in a Timex hi-colour/hi-res mode),\n"
      "anything else writes a PNG of the composited picture" },
    { "--delayed-screenshot-time", 1, Doc::Documented, OptId::DelayedScreenshotTime,
      "N",
      "Delay in emulated seconds (default 10)" },
    { "--delayed-screenshot-frames", 1, Doc::Documented, OptId::DelayedScreenshotFrames,
      "N",
      "Delay in frames (overrides --delayed-screenshot-time)" },
    { "--delayed-screenshot-layers", 1, Doc::Documented, OptId::DelayedScreenshotLayers,
      "LIST",
      "Layers to compose into the screenshot: a comma-separated\n"
      "list of ula, layer2, sprites, tiles, all (default: all).\n"
      "Excluded layers are treated as disabled, so the rest still\n"
      "composite per NR 0x15 priority and the NR 0x4A fallback\n"
      "colour shows through. Excluding 'ula' also removes the\n"
      "border (the ULA draws it). E.g. --delayed-screenshot-layers\n"
      "layer2 captures Layer 2 alone; 'ula,sprites' captures both.\n"
      "Rejected with a .scr screenshot, which has no layers." },
    { "--delayed-automatic-exit", 1, Doc::Documented, OptId::DelayedAutomaticExit,
      "N",
      "Exit the emulator after N emulated seconds" },
    { "--delayed-automatic-exit-frames", 1, Doc::Documented, OptId::DelayedAutomaticExitFrames,
      "N",
      "Exit after N frames (overrides --delayed-automatic-exit)" },
    { "--delayed-snapshot", 1, Doc::Documented, OptId::DelayedSnapshot,
      "FILE",
      "Headless-only: save a snapshot after a delay (frames);\n"
      "format chosen by FILE's extension\n"
      "(.jns/.szx/.nex/other->.sna)", true },
    { "--delayed-snapshot-frames", 1, Doc::Documented, OptId::DelayedSnapshotFrames,
      "N",
      "Delay in frames for --delayed-snapshot (default 0)", true },
    // GH #27 — the `.jns` flags. Five were designed (design §15.1); `--load`
    // and `--delayed-snapshot` take `.jns` through their EXISTING extension
    // dispatch and need no flag of their own, which is why the surface is
    // TWO rows and not five.
    //
    // S8 shipped THREE 0-arg booleans. `--snapshot-strict` and
    // `--snapshot-force-sdcard` are one axis with three positions — strict
    // refuses MORE (a ROM-digest or state-model mismatch becomes fatal),
    // force refuses LESS (a Tier-1 SD identity mismatch becomes a warning),
    // normal is in between — and nothing rejected the pair being given
    // together, which asks for stricter and laxer at once. One valued flag
    // makes that state UNREPRESENTABLE rather than merely unchecked; a
    // mutual-exclusion check would only have papered over it (owner,
    // 2026-09-25). Clean rename, no back-compat aliases: `format_version` is 1
    // and no public release carries the old spellings.
    //
    // `--snapshot-compression` stays a SEPARATE flag because it is a WRITE
    // option — how the members are stored — and not a restore policy. It
    // takes a value rather than being a 0-arg `--snapshot-compress`, which
    // would be a no-op given compression is already the default.
    { "--snapshot-compression", 1, Doc::Documented, OptId::SnapshotCompression,
      "STATE",
      "Deflate .jns members: on (default) or off. off stores\n"
      "them instead: readable with unzip -p, ~5x larger" },
    { "--quick-snapshot-keep", 1, Doc::Documented, OptId::QuickSnapshotKeep,
      "N|unlimited",
      "Quick Save keeps the newest N quick snapshots and\n"
      "deletes older ones it made (default 20); unlimited\n"
      "keeps all. Overrides the [snapshot] quick_keep setting" },
    { "--snapshot-mode", 1, Doc::Documented, OptId::SnapshotMode,
      "MODE",
      "Loading a .jns, how much to refuse: normal (default),\n"
      "strict (provenance warnings -- state model revision,\n"
      "ROM digests -- become refusals), or force (restore\n"
      "even when the mounted SD card is not the one it was\n"
      "taken on: this is the setting that lets you create the\n"
      "silently-wrong case the identity check prevents)" },
    // The two-value options: SECS/N and KEY (or BUTTON) are consumed together.
    { "--delayed-keypress", 2, Doc::Documented, OptId::DelayedKeypress,
      "SECS KEY",
      "Press KEY after SECS emulated seconds (headless only,\n"
      "repeatable).\n"
      "KEY (case-insensitive): single char (a-z 0-9 . , ; :),\n"
      "ENTER / RETURN / SPACE / UP / DOWN / LEFT / RIGHT, or a\n"
      "compound sym+<char> / caps+<char> (e.g. sym+m = '.')", true },
    { "--delayed-keypress-frames", 2, Doc::Documented, OptId::DelayedKeypressFrames,
      "N KEY",
      "Press KEY after N emulated frames (frames-unit spelling\n"
      "of --delayed-keypress; both forms queue, not override).\n"
      "KEY takes the same values as --delayed-keypress.", true },
    { "--delayed-nmi", 2, Doc::Documented, OptId::DelayedNmi,
      "SECS BUTTON",
      "Press an NMI BUTTON after SECS emulated seconds (headless\n"
      "only, repeatable). BUTTON (case-insensitive) is the label on\n"
      "the real case: nmi (aliases mf, m1) = the NMI button,\n"
      "driven by the Multiface; drive (alias divmmc) = the DRIVE\n"
      "button, driven by DivMMC. RESET is not an NMI button", true },
    { "--delayed-nmi-frames", 2, Doc::Documented, OptId::DelayedNmiFrames,
      "N BUTTON",
      "Press BUTTON after N emulated frames (frames-unit spelling\n"
      "of --delayed-nmi; both forms queue, not override)", true },
    // GH #93 — the headless trigger for a live SD-card change, so NextZXOS's
    // REMOUNT can be driven end to end. Frames only: the swap has to land in
    // the window the guest opens ("Remove/insert SD and press Y").
    { "--delayed-sdcard-insert-frames", 2, Doc::Documented, OptId::DelayedSdcardInsertFrames,
      "N FILE",
      "Insert SD-card image FILE after N emulated frames, as\n"
      "File > Insert SD Card Image does (headless only,\n"
      "repeatable). Keeps --sdcard-readonly. Refused while an\n"
      "RZX records or plays; a refusal fails the run", true },
    // Not `terminal`: STARTERR-13 pins the terminal rows to an exact set, the canonical spelling among them.
    { "--delayed-sdcard1-insert-frames", 2, Doc::UndocumentedAlias, OptId::DelayedSdcardInsertFrames,
      "N FILE",
      "Alias of --delayed-sdcard-insert-frames." },
    // GH #505 - the same for the second SD card slot.
    { "--delayed-sdcard2-insert-frames", 2, Doc::Documented, OptId::DelayedSdcard2InsertFrames,
      "N FILE",
      "Insert SD-card image FILE in the second SD card slot after\n"
      "N emulated frames, as File > Insert Second SD Card Image\n"
      "does (headless only, repeatable). Keeps --sdcard2-readonly.\n"
      "Refused for the image in the first slot, and while an RZX\n"
      "records or plays; a refusal fails the run. NextZXOS finds\n"
      "the card after a hard reset (JNEXT_DELAYED_RESET_FRAMES)", true },
    // GH #381 (owner decision Q1, 2026-10-18) - a POK trainer file applied from the
    // command line, for the runs that have no Machine > POK Trainers... window: headless and
    // the SDL-only window. TWO rows because the arity is at most 2 (CLI-TBL-03) and because
    // WHEN + WHICH FILE and WHICH TRAINERS (a list, with values) are different things; they
    // are required together, and main.cpp refuses either alone. Frames only, as
    // --delayed-sdcard-insert-frames: a pok edits a program that has to be in memory, and a
    // count of frames is what the user finds by looking. The Qt window refuses both
    // (main.cpp): it has the dialog.
    { "--delayed-pok-frames", 2, Doc::Documented, OptId::DelayedPokFrames,
      "N FILE",
      "Apply trainers from POK file FILE after N emulated frames,\n"
      "once the program has loaded (headless or SDL-only; the Qt\n"
      "window has Machine > POK Trainers). Which trainers:\n"
      "--pok-trainers, required. A refusal fails the run" },
    { "--pok-trainers", 1, Doc::Documented, OptId::PokTrainers,
      "LIST",
      "The trainers --delayed-pok-frames applies: their numbers in\n"
      "the POK file (1 = the first N line), comma-separated, each\n"
      "T or T=VALUE. A trainer that leaves a value open (256 in\n"
      "the file) needs T=VALUE, 0-255. E.g. 1,3=9" },
    { "--compositor-trace", 1, Doc::Documented, OptId::CompositorTrace,
      "FILE",
      "Dump per-pixel compositor trace (CSV) for one frame to FILE" },
    { "--compositor-trace-frame", 1, Doc::Documented, OptId::CompositorTraceFrame,
      "N",
      "Target frame for --compositor-trace (default 250)" },

    // Debugging
    { "--magic-breakpoint", 0, Doc::Documented, OptId::MagicBreakpoint,
      "",
      "Enable magic breakpoints (ED FF / FD 00 trigger debugger)" },
    // GH #219. Accepted by EVERY build, including --headless, the SDL-only
    // frontend and -DENABLE_DEBUGGER=OFF, where it is simply inert: nothing
    // outside src/debugger/ can add a breakpoint, so the armed check never
    // matches. Making the row conditional would make `make cli-check` — which
    // diffs this table against ONE man page — disagree with itself per build
    // configuration, and would make the same command line valid or invalid
    // depending on how jnext was compiled. Same posture as --magic-breakpoint.
    { "--persistent-breakpoints", 0, Doc::Documented, OptId::PersistentBreakpoints,
      "",
      "Keep breakpoints armed while the debugger window is\n"
      "closed; a hit reopens it (GUI debugger builds only)" },
    // GH #548 - start the program under the debugger. An enabler (like --esp): the
    // default stop point and the servers follow from it; --break-at modifies it.
    { "--debugger", 0, Doc::Documented, OptId::Debugger,
      "",
      "Start paused where the program starts: the debugger\n"
      "window in the Qt GUI; in --headless and the SDL build, a\n"
      "wait for a remote debugger (DZRP on port 11000 unless\n"
      "--dzrp-port, --zrcp-port or --gdb-port is given)" },
    { "--break-at", 1, Doc::Documented, OptId::BreakAt,
      "ADDR|SYMBOL",
      "Implies --debugger: run to ADDR (hex: 8000, $8000 or\n"
      "0x8000), a symbol, @symbol or file:line, stop there once\n"
      "instead of at the default point; an unresolved one exits 1" },
    // GH #12 — the DeZog Remote Protocol server (dzrp-frontend.md §4.3). The
    // one port rule the three protocol designs agreed: absent = off, 0 = an
    // OS-chosen port that is logged, any other value = that port. No default:
    // DeZog's own defaults (11000 for `cspect`, 14000 for `dzrp`) are the
    // user's to match, never assumed.
    { "--dzrp-port", 1, Doc::Documented, OptId::DzrpPort,
      "PORT",
      "Serve the DeZog Remote Protocol (DZRP) on TCP PORT so\n"
      "DeZog (remoteType \"cspect\" or \"dzrp\") or any DZRP\n"
      "client can drive the debugger. Off unless given; PORT 0\n"
      "binds an OS-chosen port and logs it. One client at a time." },
    // GH #281 — the GDB Remote Serial Protocol server (gdb-rsp-frontend.md
    // §6.4), for z88dk-gdb. The same port rule as --dzrp-port; the two may run
    // at once, each on its own port with its own client.
    { "--gdb-port", 1, Doc::Documented, OptId::GdbPort,
      "PORT",
      "Serve the GDB remote protocol (z88dk-gdb) on TCP PORT.\n"
      "Off unless given; PORT 0 binds an OS-chosen port and logs\n"
      "it. One client at a time." },
    // GH #280 — the ZEsarUX remote command protocol server (zrcp-frontend.md
    // §5.6): the same port rule as --dzrp-port. 10000 is what DeZog's
    // `zrcp` remote and ZEsarUX's own `--remoteprotocol-port` assume, but it
    // is named in the help, never defaulted to.
    { "--zrcp-port", 1, Doc::Documented, OptId::ZrcpPort,
      "PORT",
      "Serve the ZEsarUX remote command protocol (ZRCP) on TCP\n"
      "PORT so ZRCP clients such as DeZog (remoteType \"zrcp\")\n"
      "can drive the debugger. 10000 is the port those clients\n"
      "assume. Off unless given; PORT 0 binds an OS-chosen port\n"
      "and logs it. One client at a time." },
    // GH #545 — the browser page's debug channel. The page option `debug` emits it; every other
    // build refuses it at once (page_only_refusal), because a server the user asked for and
    // cannot reach is a startup failure.
    { "--debug-channel", 1, Doc::Documented, OptId::DebugChannel,
      "PROTOCOL",
      "Browser page only: serve the debugger protocol PROTOCOL\n"
      "(dzrp, zrcp or gdb) to the page's debug channel (the\n"
      "debug option of jnext.mount); repeatable. Refused by\n"
      "every other build: use --dzrp-port, --zrcp-port or\n"
      "--gdb-port." },
    // GH #287 — the bind address of the debugger protocol servers (DZRP #12,
    // ZRCP #280, GDB RSP #281), shared by all three and landed with their
    // common transport. Numeric only and loopback by default, on the same
    // reasoning as --esp-listen-address: none of those protocols has any
    // authentication, so widening it is an explicit act on the command line.
    // GH #12 (owner decision): REFUSED without a server port flag, as
    // --esp-listen-address is without --esp — an address for a server that is
    // off reads as "I configured where it listens" when nothing will. The help
    // names only the port flags that exist; ZRCP adds its own.
    { "--debug-listen-address", 1, Doc::Documented, OptId::DebugListenAddress,
      "ADDR",
      "Bind address for the debugger protocol servers\n"
      "(--dzrp-port, --gdb-port, --zrcp-port), default 127.0.0.1.\n"
      "A numeric IP, never a name. A non-loopback address exposes the\n"
      "debugger to the network: none of its protocols has any\n"
      "authentication. Refused unless a server port is given." },
    // GH #517 - the debugger window on ANOTHER jnext (epic #486). Not a browser_refusal entry: the
    // non-Qt refusal in main.cpp covers the browser build, so the refusal pin stays as it is.
    { "--remote-target", 1, Doc::Documented, OptId::RemoteTarget,
      "URI",
      "Open the debugger window on another jnext at\n"
      "tcp:HOST:PORT (its --dzrp-port), connected; that\n"
      "jnext is paused by the connection.\n"
      "Sets remote.host and remote.port for this run.\n"
      "The Qt GUI with the debugger only." },
    // GH #26 WP4 — the debugger scripting language (dsl-frontend.md §6.6).
    // Accepted by every build: the engine has no toolkit dependency.
    { "--script", 1, Doc::Documented, OptId::Script,
      "FILE",
      "Load a debugger script (.jds); repeatable, runs in the\n"
      "order given. In --headless a script `stop` or failed\n"
      "`assert` exits 3, `exit N` exits N, an error exits 1." },
    { "--script-key", 2, Doc::Documented, OptId::ScriptKey,
      "FRAME N",
      "Deliver script host key N (1-8) at emulated frame FRAME\n"
      "(headless only, repeatable): a `hostkey N` rule runs at\n"
      "the end of frame FRAME.", true },
    // GH #26 WP6 / #20 — the recorder (dsl-frontend.md §7, Appendix L).
    { "--record-script", 1, Doc::Documented, OptId::RecordScript,
      "FILE",
      "Record the session as a replay script: input edges per\n"
      "frame, and a screen capture at each Alt+8 (Cmd+8 on macOS;\n"
      "or --script-key FRAME 8). FILE is written when jnext exits; replay it\n"
      "with --headless --script FILE." },
    { "--map", 1, Doc::Documented, OptId::Map,
      "FILE",
      "Load a symbol table, a z88dk .map or an sjasmplus --sym\n"
      "or --exp file, told apart by its contents, for `@symbol`\n"
      "in scripts and for the debugger (the same table\n"
      "Map > Load MAP fills)." },
    { "--source-map", 1, Doc::Documented, OptId::SourceMap,
      "FILE",
      "Attach a source map, an sjasmplus SLD or a z88dk -debug .map\n"
      "(told by its contents), to the program --load loads, as if\n"
      "loaded by hand (Debug > Source > Load Source Map...). Refused\n"
      "without --load unless FILE is a z88dk dot command's map,\n"
      "which attaches pending and is checked when the dot command\n"
      "runs; the same with an RZX replay (--rzx-play, --load R.rzx).\n"
      "Refused when the program does not match the map's\n"
      "binary identity (exit 1). With a tape program the map\n"
      "attaches at once and is checked the first time the program\n"
      "runs its code; a mismatch then drops it (exit 1)." },
    // Repeatable: each occurrence appends one directory (GH #420).
    { "--source-dir", 1, Doc::Documented, OptId::SourceDir,
      "DIR",
      "Also search DIR for the source files a source map names\n"
      "(Qt window with the debugger). ONE directory per option,\n"
      "repeat it for more; a path-list separator is rejected.\n"
      "Tried after the map's own directory and its parents.\n"
      "The same as --set paths.source_dirs=DIRS." },
    { "--annotations", 1, Doc::Documented, OptId::Annotations,
      "FILE",
      "Load a debugger annotations file (.jdp): the user's labels\n"
      "and comments, by memory page, which the debugger views, a\n"
      "script's `@name` and GDB `monitor sym` show over the\n"
      "toolchain's symbols. Loaded before the scripts. In the Qt\n"
      "debugger, Map > Save Annotations writes back to it. A file that\n"
      "cannot be read or does not parse is a startup error (exit 1)." },
    // GH #389 (E23-26): the reverse-engineering imports (at start, repeatable) and exports (at exit).
    { "--import-skoolkit", 1, Doc::Documented, OptId::ImportSkoolkit,
      "FILE",
      "At start, after --annotations, read FILE, a skoolkit control\n"
      "file, into the debugger's labels and comments (the\n"
      "`@ ADDR label=NAME` lines and the instruction comments of\n"
      "B/C/S/T/W sub-blocks; titles and the rest are counted, not\n"
      "imported). Repeatable. The memory is the file's `# jnext\n"
      "space TAG` line, else its name (TAG.ctl, WWWW-TAG.ctl), else\n"
      "the memory mapped at that address when the file is read,\n"
      "which is before --load runs. A file that does not parse or\n"
      "cannot be read is a startup error (exit 1) naming the line" },
    { "--import-ghidra", 1, Doc::Documented, OptId::ImportGhidra,
      "FILE",
      "As --import-skoolkit for a Ghidra symbol file (lines `NAME\n"
      "[TAG:]0xADDR l`, as --export-ghidra writes). Repeatable" },
    // GH #389 (E23-26): the exports, written when jnext exits.
    { "--export-skoolkit", 1, Doc::Documented, OptId::ExportSkoolkit,
      "DIR",
      "At exit, write the debugger's labels and the code/data map of\n"
      "--coverage into DIR as skoolkit control files: one\n"
      "WWWW-TAG.ctl and WWWW-TAG.bin per memory page and window\n"
      "(sna2skool.py -o 0xWWWW WWWW-TAG.bin, or -c DIR), and\n"
      "0000-0CPU.ctl for the unpaged labels. DIR is created; a\n"
      "previous export's files in it are replaced, other files are\n"
      "never touched. A failure exits 1" },
    { "--export-ghidra", 1, Doc::Documented, OptId::ExportGhidra,
      "DIR",
      "At exit, write the debugger's labels into DIR as Ghidra symbol\n"
      "files for ImportSymbolsScript.py: TAG.ghidra.txt per memory\n"
      "page (an overlay named TAG), CPU.ghidra.txt for the unpaged\n"
      "labels and view.ghidra.txt for the memory as mapped at exit.\n"
      "A failure exits 1" },
    // GH #492: the bug report, written when jnext exits.
    { "--bug-report", 1, Doc::Documented, OptId::BugReport,
      "PATH",
      "At exit, write a bug report to PATH: one zip file with the\n"
      "machine and jnext state (registers, NextREGs, paging, video,\n"
      "settings), the picture and each video layer, the log tail,\n"
      "the debugger state and the program loaded. RAM only in a\n"
      "--no-sdcard session, never any NextZXOS or ROM content. If\n"
      "PATH is a directory (or ends in a slash) the file is named\n"
      "PROGRAM.YYYYMMDDhhmm.jnext-bug.zip inside it. A failure\n"
      "exits 1" },
    { "--magic-port", 1, Doc::Documented, OptId::MagicPort,
      "PORT",
      "Enable magic debug port at PORT (hex, e.g. 0x00FF)" },
    { "--magic-port-mode", 1, Doc::Documented, OptId::MagicPortMode,
      "MODE",
      "Magic port output mode: hex, dec, ascii, line (default: hex)" },
    { "--magic-script-port", 1, Doc::Documented, OptId::MagicScriptPort,
      "PORT",
      "Enable the magic script port at PORT (hex): a program ends the\n"
      "run with exit [N] and prints with printf" },
    { "--magic-script-port-file", 1, Doc::Documented, OptId::MagicScriptPortFile,
      "FILE",
      "Write the magic script port's printf output to FILE (truncated\n"
      "at startup) instead of standard output" },
    { "--magic-script-port-file-append", 0, Doc::Documented, OptId::MagicScriptPortFileAppend,
      "",
      "Append the printf output to the --magic-script-port-file FILE\n"
      "instead of truncating it" },
    { "--profile", 0, Doc::Documented, OptId::Profile,
      "",
      "Enable the CPU T-state profiler (Task 21). Allocates an\n"
      "mmap'd histogram and accumulates one entry per executed\n"
      "instruction. On exit the histogram is written to\n"
      "--profile-output. Use 'tools/get-function-heatmap.pl\n"
      "-m FILE.map' to join the output against a z88dk .map file." },
    { "--profile-output", 1, Doc::Documented, OptId::ProfileOutput,
      "FILE",
      "Output path for --profile (default: profile.dat)" },

    // Misc
    // GH #417 - the generic form: every jnext.conf key, for one run. The keys
    // are the rows of config_keys::KEYS (src/platform/config_keys.h), listed at
    // the end of `--help` and in the man page's "Settings for --set".
    { "--set", 1, Doc::Documented, OptId::Set,
      "SECTION.KEY=VALUE",
      "Set one jnext.conf setting for this run, e.g. --set\n"
      "audio.gain_db=-6. Repeatable; the later of two settings of\n"
      "one key wins, whether by --set or by its own flag. Never\n"
      "written to jnext.conf. The keys are listed below" },
    { "--log-level", 1, Doc::Documented, OptId::LogLevel,
      "SPEC",
      "Log levels: a bare level sets all subsystems (e.g. warn),\n"
      "name=level sets one (e.g. cpu=trace); mix them, applied\n"
      "left to right (e.g. warn,emulator=debug)" },
    // GH #235. Read by prescan_value() BEFORE the parse loop below runs, because
    // jnext logs its startup banner before it parses anything; the row exists so
    // the loop consumes the value instead of rejecting the flag as unknown.
    { "--log-file", 1, Doc::Documented, OptId::LogFile,
      "FILE",
      "Write the log to FILE instead of the console. Truncated on\n"
      "every run; jnext exits non-zero if FILE cannot be opened.\n"
      "Set NO_COLOR to a non-empty value for uncoloured console logs." },
    { "--help", 0, Doc::Documented, OptId::Help,
      "",
      "Print this help and exit", true },
    { "-h", 0, Doc::ShortAlias, OptId::Help,
      "",
      "Print this help and exit", true },
    { "--version", 0, Doc::Documented, OptId::Version,
      "",
      "Print version and exit", true },
    { "-V", 0, Doc::ShortAlias, OptId::Version,
      "",
      "Print version and exit", true },
};

inline constexpr std::size_t OPTION_COUNT = sizeof(OPTIONS) / sizeof(OPTIONS[0]);

// Exact-match lookup. Returns nullptr for anything not in the table — which is
// what makes an unrecognised argument an error instead of a silent no-op.
inline const Option* find(const char* name) {
    for (const Option& o : OPTIONS) {
        if (std::strcmp(o.name, name) == 0) return &o;
    }
    return nullptr;
}

// --touch-keyboard (browser page only): when the on-screen keyboard is shown. The page reads the
// numbers (jnext_web_touch_keyboard), so they are fixed: 0 auto, 1 on, 2 off.
enum class TouchKeyboard : int { Auto = 0, On = 1, Off = 2 };
inline bool parse_touch_keyboard(const char* s, TouchKeyboard& out) {
    if (!s) return false;
    if (std::strcmp(s, "auto") == 0) { out = TouchKeyboard::Auto; return true; }
    if (std::strcmp(s, "on") == 0)   { out = TouchKeyboard::On;   return true; }
    if (std::strcmp(s, "off") == 0)  { out = TouchKeyboard::Off;  return true; }
    return false;
}

// --debug-channel (browser page only): which protocol the page's channel serves. The page
// reads the numbers too, so they are fixed: 0 dzrp, 1 zrcp, 2 gdb.
enum class DebugProtocol : int { Dzrp = 0, Zrcp = 1, Gdb = 2 };
inline bool parse_debug_protocol(const char* s, DebugProtocol& out) {
    if (!s) return false;
    if (std::strcmp(s, "dzrp") == 0) { out = DebugProtocol::Dzrp; return true; }
    if (std::strcmp(s, "zrcp") == 0) { out = DebugProtocol::Zrcp; return true; }
    if (std::strcmp(s, "gdb") == 0)  { out = DebugProtocol::Gdb;  return true; }
    return false;
}

// Why a spelling is refused by every build EXCEPT the browser page, or nullptr. The mirror of
// browser_refusal: `--debug-channel` serves the page's channel, which only a page has. Called by
// main() in the native and node builds before the option's handler runs.
inline const char* page_only_refusal(OptId id) {
    if (id == OptId::DebugChannel)
        return "only a browser page has a debug channel (use --dzrp-port, --zrcp-port or "
               "--gdb-port to serve a debugger protocol on TCP)";
    return nullptr;
}

// Why a spelling is refused by the BROWSER (WebAssembly) build, or nullptr when
// it is accepted. One line of plain ASCII, naming what the browser lacks. The
// function is compiled in every build so the native suites test it; only the
// browser build's main() calls it, before the option's handler runs, and
// `--set` derives its refusals from it through config_keys (Key::flag).
// `--no-esp` and `--no-nextpi` are NOT refused: they ask for the only state
// there is. The debugger-side options that jnext_debug alone serves (--wav-record,
// --audio-log, --source-map, --export-*) stay accepted, and so do the joystick UART's plain-file
// endpoints (--joy-uart-rx, --joy-uart-connector); its pty and FIFO ones are refused.
inline const char* browser_refusal(OptId id) {
    switch (id) {
    case OptId::Nextpi: case OptId::NextpiDir: case OptId::NextpiRelease:
    case OptId::NextpiQemu: case OptId::NextpiAudio: case OptId::NextpiQemuArgs:
        return "not available in the browser build (NextPi needs a QEMU process)";
    case OptId::Esp: case OptId::EspAllow: case OptId::EspListenAddress:
    case OptId::EspDelayedDisassociateFrames: case OptId::EspDelayedAssociateFrames:
    case OptId::EspIpAddress: case OptId::EspIpAddressAfter:
        return "not available in the browser build (the ESP-01 needs host sockets)";
    case OptId::Record:
        return "not available in the browser build (video recording needs an ffmpeg process)";
    case OptId::DzrpPort: case OptId::GdbPort: case OptId::ZrcpPort:
    case OptId::DebugListenAddress:
        return "not available in the browser build (the debugger servers need to listen on TCP)";
    case OptId::Debugger: case OptId::BreakAt:
        return "not available in the browser build (it waits for a debugger on a TCP port, which a page cannot open; a page serves its debugger over the debug channel)";
    case OptId::Script: case OptId::ScriptKey: case OptId::RecordScript:
    case OptId::Map: case OptId::Annotations:
    case OptId::ImportSkoolkit: case OptId::ImportGhidra:
        return "not available in the browser build (the script host is not part of it)";
    case OptId::JoyUartPty:
        return "not available in the browser build (a pseudo-terminal needs the host's terminal devices)";
    case OptId::JoyUartFifo:
        return "not available in the browser build (it has no named pipes)";
    case OptId::Sdcard2: case OptId::Sdcard2Readonly:
    case OptId::Sdcard2Writes: case OptId::Sdcard2WritesReset:
        return "not available in the browser build (a page has no second SD card)";
    case OptId::Floppy: case OptId::DiskA: case OptId::DiskB:
    case OptId::DiskAReadonly: case OptId::DiskBReadonly: case OptId::DiskSave:
        return "not available in the browser build (a page cannot insert a floppy disk)";
    default:
        return nullptr;
    }
}

// GH #548: the DZRP port `--debugger` implies. `--debugger` asks for "a debugger" without
// naming one, so a run with no debugger window and no protocol port of its own gets DeZog's
// `cspect` remote default. ONE constant: the number is the owner's to confirm.
constexpr int kDebuggerDefaultDzrpPort = 11000;

// The `--dzrp-port` value after `--debugger` is applied. `has_window`: this run has a
// debugger window (the Qt GUI with the debugger built in), which is the debugger. Without one,
// 11000 is implied only when no protocol port at all was given: `--zrcp-port` / `--gdb-port`
// are the ones the user picked, so they are the ones served, and DZRP stays off. An explicit
// `--dzrp-port` (any value, 0 included) is kept as it is. -1 = off, as the option's rule.
inline int debugger_implied_dzrp_port(bool has_window, int dzrp, int zrcp, int gdb) {
    if (has_window || dzrp >= 0 || zrcp >= 0 || gdb >= 0) return dzrp;
    return kDebuggerDefaultDzrpPort;
}

// Find the value of `id` without running the real parse loop (GH #235).
//
// Needed for exactly one reason: `--log-file` decides where the FIRST log line
// goes, and jnext emits its startup banner — and an ffmpeg warning — before the
// parse loop in main() has run a single iteration. So the flag has to be read
// ahead of everything, and then be consumed by the loop like any other option.
//
// It walks with the table's arity rather than searching argv for a string, so
// an option VALUE that happens to spell a flag (`--nex-args "--log-file x"`,
// `--rtc --log-file`) is skipped as the value it is instead of being mistaken
// for a flag. The last occurrence wins, matching the parse loop, where a
// repeated option simply overwrites the earlier one.
//
// Returns nullptr when the option is absent. An unknown argument stops nothing:
// the walk just advances by one, exactly as the parse loop does before it
// reports the argument as unrecognised.
inline const char* prescan_value(int argc, const char* const argv[], OptId id) {
    const char* found = nullptr;
    for (int i = 1; i < argc; ++i) {
        const Option* opt = find(argv[i]);
        if (!opt || i + opt->arity >= argc) continue;
        if (opt->id == id && opt->arity >= 1) found = argv[i + 1];
        i += opt->arity;
    }
    return found;
}

// ---------------------------------------------------------------------------
// `.jns` value parsing (GH #27, owner 2026-09-25)
//
// These live beside the table rather than inside main.cpp's switch for one
// reason: the mapping is the whole point of the change, so it has to be
// assertable. `--snapshot-mode` collapsed two independent booleans
// (`--snapshot-strict`, `--snapshot-force-sdcard`) that nothing stopped a user
// from giving TOGETHER — asking to refuse more and less at once. As a function
// of one MODE string, "both set" is not in the range, and a test can say so
// over every input rather than over the three that happen to be spelled here.
// ---------------------------------------------------------------------------

/// `--snapshot-mode MODE` -> the two restore-policy booleans.
///
/// ONE axis, three positions: `strict` refuses more, `force` refuses less,
/// `normal` is neither. EVERY arm writes BOTH outputs, so a later
/// `--snapshot-mode normal` undoes an earlier `strict` instead of accumulating
/// with it, and no input sets both.
///
/// Returns false and leaves both outputs UNTOUCHED for an unrecognised MODE.
inline bool parse_snapshot_mode(const char* mode, bool& strict,
                                bool& force_sdcard) {
    if (mode == nullptr) return false;
    if (std::strcmp(mode, "normal") == 0) { strict = false; force_sdcard = false; return true; }
    if (std::strcmp(mode, "strict") == 0) { strict = true;  force_sdcard = false; return true; }
    if (std::strcmp(mode, "force")  == 0) { strict = false; force_sdcard = true;  return true; }
    return false;
}

/// `--snapshot-compression STATE` -> "write every member STORED".
///
/// A WRITE option, not a restore policy, which is why it is a separate flag.
/// Returns false and leaves the output UNTOUCHED for an unrecognised STATE.
inline bool parse_snapshot_compression(const char* state, bool& uncompressed) {
    if (state == nullptr) return false;
    if (std::strcmp(state, "on")  == 0) { uncompressed = false; return true; }
    if (std::strcmp(state, "off") == 0) { uncompressed = true;  return true; }
    return false;
}

/// `--quick-snapshot-keep N|unlimited` -> the retention count (0 = unlimited).
/// N is 1..1000000; anything else returns false and leaves `out` UNTOUCHED.
inline bool parse_quick_snapshot_keep(const char* s, int& out) {
    if (s == nullptr) return false;
    if (std::strcmp(s, "unlimited") == 0) { out = 0; return true; }
    char* end = nullptr;
    errno = 0;
    const long n = std::strtol(s, &end, 10);
    if (s[0] < '0' || s[0] > '9') return false;   // no sign, no leading space
    if (errno != 0 || end == s || *end != '\0' || n < 1 || n > 1000000) return false;
    out = static_cast<int>(n);
    return true;
}

/// `--cpu-speed MHZ` -> the NR 0x07 / `startup.cpu_speed` index: 3.5 -> 0, 7 -> 1,
/// 14 -> 2, 28 -> 3. The four speeds exactly, nothing else (GH #417). Returns false
/// and leaves `index` UNTOUCHED otherwise.
inline bool parse_cpu_speed_mhz(const char* s, int& index) {
    if (s == nullptr) return false;
    static const char* const MHZ[4] = { "3.5", "7", "14", "28" };
    for (int i = 0; i < 4; ++i)
        if (std::strcmp(s, MHZ[i]) == 0) { index = i; return true; }
    return false;
}

/// `--crt EFFECT` -> the three `startup.crt_*` settings, as the Preferences
/// pop-up's choices set them (GH #417). `style` is -1 for "leave it" (off,
/// scanlines); `needs_shader` is true for the three GPU looks.
struct CrtEffect {
    bool filter = false;
    bool shader = false;
    int  style  = -1;
    bool needs_shader = false;
};
inline bool parse_crt_effect(const char* s, CrtEffect& out) {
    if (s == nullptr) return false;
    if (std::strcmp(s, "off") == 0)       { out = { false, false, -1, false }; return true; }
    if (std::strcmp(s, "scanlines") == 0) { out = { true,  false, -1, false }; return true; }
    if (std::strcmp(s, "tv") == 0)        { out = { false, true,  0,  true  }; return true; }
    if (std::strcmp(s, "pc") == 0)        { out = { false, true,  1,  true  }; return true; }
    if (std::strcmp(s, "soft") == 0)      { out = { false, true,  2,  true  }; return true; }
    return false;
}

/// A whole decimal number, ALL of `s`, in [lo, hi] (GH #317). Returns false and
/// leaves `out` UNTOUCHED for a null/empty value, trailing junk (`5x`, `1.5`),
/// overflow or a value outside the range. Never throws: a bare std::stoi would
/// abort the process on `x` and read `5x` as 5.
inline bool parse_int(const char* s, long lo, long hi, long& out) {
    if (s == nullptr) return false;
    char* end = nullptr;
    errno = 0;
    const long n = std::strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || n < lo || n > hi) return false;
    out = n;
    return true;
}

/// A 16-bit hexadecimal number: optional 0x/0X, then hex digits only, value
/// 0..FFFF. No sign, no whitespace, no trailing junk. Same untouched-on-false
/// rule as parse_int. (strtoul alone accepts a sign and leading whitespace,
/// hence the first-character guard.)
inline bool parse_hex16(const char* s, uint16_t& out) {
    if (s == nullptr) return false;
    if (!std::isxdigit(static_cast<unsigned char>(s[0]))) return false;
    // A 0x/0X prefix must be followed by a hex digit. glibc's strtoul stops after
    // the 0 of a bare "0x" (the trailing-junk check below then refuses it), but
    // Emscripten's musl consumes both characters and would read it as 0.
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X') &&
        !std::isxdigit(static_cast<unsigned char>(s[2]))) return false;
    char* end = nullptr;
    errno = 0;
    const unsigned long v = std::strtoul(s, &end, 16);
    if (errno != 0 || *end != '\0' || v > 0xFFFFUL) return false;
    out = static_cast<uint16_t>(v);
    return true;
}

/// Largest SECS a seconds-form option accepts. cli::Delay counts seconds in
/// 1/300 s units (int64) and charges one frame per tick, so a delay never
/// overflows; the bound keeps the frame count at the fastest rate, 60 Hz
/// (cli::Delay::frames_left), within an int.
inline constexpr long MAX_DELAY_SECONDS = INT_MAX / 60;

/// GH #26 WP4 — `--script-key FRAME N` (dsl-frontend.md §6.6). FRAME a whole
/// number 0..2^31-1, N a host key 1..8, both in full: `7x` is not 7. A key
/// that silently became another, or a frame that became 0, would fire a
/// different rule at a different time than the one asked. Returns false and
/// leaves the outputs UNTOUCHED on any malformed value.
inline bool parse_script_key(const char* frame_s, const char* key_s, uint32_t& frame, int& key) {
    long f = 0;
    long k = 0;
    if (!parse_int(frame_s, 0, 0x7FFFFFFFL, f) || !parse_int(key_s, 1, 8, k)) return false;
    frame = static_cast<uint32_t>(f);
    key   = static_cast<int>(k);
    return true;
}

// The one option that also accepts an inline value (`--log-level=warn`). It
// predates the table and scripts rely on it, so it is handled ahead of lookup
// in main.cpp rather than generalised to every option (which WOULD be a
// behaviour change: no other flag accepts `=` today).
inline constexpr const char* INLINE_VALUE_PREFIX = "--log-level=";

}  // namespace cli

#endif  // JNEXT_CORE_CLI_OPTIONS_H
