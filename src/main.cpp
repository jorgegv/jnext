#include "audio/audio_recorder.h"
#include "audio/dac_trace_recorder.h"
#include "debug/audio_log_stream.h"
#include "core/cli_options.h"
#include "core/log.h"
#include "core/output_files.h"
#include "core/program_archive.h"
#include "core/warm_start_cache.h"
#include "peripheral/sd_write_journal.h"
#include "core/nex_loader.h"   // probe_version + nex_version_needs_v13_optin (GH #228)
#include "core/esxdos_hostfs.h"
#include "core/rzx_recorder.h"
#include "core/image_lock.h"
#include "core/sdcard_create.h"
#include "core/sdcard_file_add.h"
#include "peripheral/plus3_floppy.h"
#include "core/sdcard_file_extract.h"
#include "core/sdcard_carry.h"
#include "core/sdcard_upgrade.h"
#include "core/sdcard_backup.h"
#include "core/sdcard_provisioner.h"
#include "core/video_recorder.h"
#include "esp01/esp_at.h"          // AtEngine::UNASSOCIATED_IP, for --esp-ip-address
#include "remote/client_link.h"   // --remote-target: parse_link_uri
#include "peripheral/esp_host_policy.h"
#include "peripheral/joy_uart_source.h"   // read_joy_uart_source_file (GH #251)
#include "core/pi_qemu.h"
#include "core/nextpi_provisioner.h"
#include "peripheral/joy_uart_link.h"     // JoyUartEndpoint (GH #252)
// Issue #35 — audio_pacing::WhenSlowPrefer. Header-only and dependency-free;
// included unconditionally because the parsed value is declared alongside the
// other options, before the frontend type is known.
#include "platform/audio_pacing.h"
#include "platform/config_keys.h"       // GH #417 --set
#include "platform/fast_boot.h"        // GH #499 --fast-boot
#include "platform/instant_boot.h"     // GH #643 --instant-boot
#include "platform/pointer_capture.h"   // GH #365 --mouse-release
#include "platform/emulator_boot.h"   // emulator_boot_machine (RZX playback)
#include "platform/quit_signal.h"      // SIGINT/SIGTERM as a quit request (GH #364)
#include "platform/sdcard_upgrade_box.h"   // the SDL frontend's upgrade offer
#ifndef __EMSCRIPTEN__
#include "platform/sdcard_forward.h"   // GH #568: --sdcard-file-add through a running jnext
#endif
#include "platform/startup_report.h"       // GH #555: start-up errors in a message box
#include "platform/startup_error_sdl.h"
#include "platform/pok_trainers.h"     // --delayed-pok-frames / --pok-trainers (GH #381)
#include "core/screenshot.h"   // screenshot_format_for_path (GH #18)
#include "video/renderer.h"
#include "version.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <climits>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>
#include <type_traits>

#ifdef _WIN32
#include "platform/win_console.h"
#endif

// Windows SDL-only build: the exe is linked into the GUI subsystem
// (-Wl,--subsystem,windows in CMakeLists.txt), whose CRT startup calls
// WinMain(). The Qt build gets that bridge from Qt6::EntryPointPrivate /
// Qt5::WinMain. The SDL-only build gets it from SDL3's <SDL3/SDL_main.h>,
// which is a SINGLE-HEADER LIBRARY: including it emits a WinMain() that calls
// SDL_main(), and renames the main() below to SDL_main(). SDL3 ships no
// libSDL3main to link (that is the SDL2 spelling of the same thing).
//
// It must be included in exactly ONE translation unit, and NOT in the Qt
// build — two WinMain definitions would collide, and unlike SDL2's SDL.h
// (which pulled SDL_main.h in unconditionally, leaving the Qt build relying
// on include ORDER for `main=qMain` to win the rename race) SDL3's SDL.h does
// not include it at all. So the configuration is now stated, not inferred.
#if defined(_WIN32) && !defined(ENABLE_QT_UI)
#include <SDL3/SDL_main.h>
#endif

#include "platform/headless_app.h"
#ifdef ENABLE_QT_UI
#include "gui/qt_app.h"
#include "gui/sdcard_download_dialog.h"
#include "gui/startup_error_box.h"
#include "gui/main_window.h"
#ifdef ENABLE_DEBUGGER
#include "debugger/debugger_manager.h"   // GH #517: connect_at_start()
#endif
#include "gui/app_config.h"
#include "gui/emulator_widget.h"      // crt_shader_built_in() for --crt
#include "gui/qt_ctrl_is_command.h"   // GH #417 debugger-key --set
#else
#include "platform/sdl_app.h"
#ifdef JNEXT_BROWSER
#include "platform/browser_frontend.h"
#include "platform/browser_page.h"
#endif
#endif

#ifdef __EMSCRIPTEN__
// The card extracted from a zipped --sdcard (about 40 MiB): removed when the run
// ends, since the process scratch directory's destructor never runs under Emscripten.
static std::string g_extracted_sd_card;
#endif

#ifdef JNEXT_BROWSER
// The --log-file of a page's run: the page's finish flushes it and reports it complete
// (GH #553). A file-scope string because that finish runs after main() has returned.
static std::string g_page_log_file;
#endif

static void crash_handler(int sig) {
    Log::emulator()->critical("signal {} received", sig);
    spdlog::shutdown();
    _Exit(1);
}

// stdout, not stderr (GH #216). This text is only ever printed because the user
// asked for it with --help, which is a successful result and exits 0; POSIX/GNU
// convention puts that on stdout, so `jnext --help > file` and `jnext --help |
// less` work. Usage ERRORS are a different thing and are NOT printed by this
// function — each one prints its own short message and stays on stderr, which is
// where a diagnostic belongs. Keep it that way: making an error path call this
// would move the diagnostic to stdout too.
static void print_usage(const char* prog) {
    // GENERATED FROM cli::OPTIONS — see the Option::help comment in
    // cli_options.h for why. Nothing about the flag set is written here: add a
    // row there and it appears in this output automatically, which is what
    // stopped being true long enough for GH #246's three flags to be missing.
    //
    // Layout: the name column is sized from the widest spelling actually in the
    // table, so it cannot drift out of alignment when a long flag is added.
    fprintf(stdout,
        "  jnext is a ZX Spectrum Next emulator.\n"
        "\n"
        "  Usage: %s [options] [file]\n"
        "\n"
        "  [file]  Program to load (NEX, JNS, TAP, TZX, SNA, SZX, Z80, WAV, RZX).\n"
        "          Equivalent to --load FILE, so 'jnext game.tap' just works.\n"
        "\n",
        prog);

    // Widest "name ARGS" among the spellings we actually print, capped so that
    // one very long flag cannot push every description off the screen.
    std::size_t width = 0;
    for (const cli::Option& o : cli::OPTIONS) {
        if (o.doc == cli::Doc::UndocumentedAlias) continue;
        if (o.doc == cli::Doc::ShortAlias) continue;   // printed on its long form
        std::size_t w = std::strlen(o.name);
        if (o.args[0]) w += 1 + std::strlen(o.args);
        if (w > width) width = w;
    }
    const std::size_t MAX_INLINE = 40;   // fits the longest spelling today (38), so no option wraps onto its own line
    if (width > MAX_INLINE) width = MAX_INLINE;

    for (const cli::Option& o : cli::OPTIONS) {
        // Hidden by design: an alias that exists only so old scripts keep
        // working must not be advertised (see its row for the reason).
        if (o.doc == cli::Doc::UndocumentedAlias) continue;
        // A short alias is shown ON its long form's line, not as its own entry.
        if (o.doc == cli::Doc::ShortAlias) continue;

        std::string left = o.name;
        if (o.args[0]) { left += ' '; left += o.args; }
        // Append any short alias sharing this id, e.g. "--help, -h".
        for (const cli::Option& a : cli::OPTIONS) {
            if (a.doc == cli::Doc::ShortAlias && a.id == o.id) {
                left += ", ";
                left += a.name;
            }
        }

        // The description, one line at a time, indented under the name column.
        const std::string indent(2 + width + 2, ' ');
        std::string       first_gap;
        if (left.size() <= width) first_gap.assign(width - left.size() + 2, ' ');
        else                      first_gap = "\n" + indent;   // too long: wrap

        const char* p = o.help;
        bool        first = true;
        while (*p) {
            const char* nl = std::strchr(p, '\n');
            const std::string line = nl ? std::string(p, nl) : std::string(p);
            if (first) {
                fprintf(stdout, "  %s%s%s\n", left.c_str(), first_gap.c_str(), line.c_str());
                first = false;
            } else {
                fprintf(stdout, "%s%s\n", indent.c_str(), line.c_str());
            }
            if (!nl) break;
            p = nl + 1;
        }
        if (first) fprintf(stdout, "  %s\n", left.c_str());   // no help text at all
    }

    // GH #417 - the keys --set accepts, GENERATED from config_keys::KEYS (a key
    // that is not a setting is not listed). Entry lines have the same shape as the
    // options above: two spaces, then `section.name=VALUES`, then the help.
    fprintf(stdout,
        "\n"
        "  Settings for --set SECTION.KEY=VALUE (the keys of ~/.jnext/jnext.conf;\n"
        "  where a key has a flag of its own it is named after the description):\n"
        "\n");
    for (const config_keys::Key& k : config_keys::KEYS) {
        if (k.not_setting) continue;
        const std::string left = std::string(k.section) + "." + k.name + "=" + k.values;
        std::string text = k.help;
        if (k.flag) text += std::string(" (") + k.flag + ")";
        // The help is wrapped at 60 columns, under the first line's text.
        std::string line = left.size() <= 40 ? left : std::string();
        if (left.size() > 40) fprintf(stdout, "  %s\n", left.c_str());
        bool first = true;
        while (!text.empty()) {
            std::size_t cut = text.size();
            if (cut > 60) {
                cut = text.rfind(' ', 60);
                if (cut == std::string::npos) cut = text.find(' ');
                if (cut == std::string::npos) cut = text.size();
            }
            const std::string piece = text.substr(0, cut);
            text.erase(0, std::min(text.size(), cut + 1));
            fprintf(stdout, "  %-40s  %s\n", first ? line.c_str() : "", piece.c_str());
            first = false;
        }
    }
}

// GH #317 — numeric option values go through cli::parse_int / cli::parse_hex16,
// never a bare std::sto*: that throws (and aborts the process) on `x` and reads
// `5x` as 5. A bad value is a usage error naming the option and the value; the
// caller returns 1. The metavar comes from the option's own table row, so the
// message cannot drift from `--help`.
static std::string first_metavar(const cli::Option* opt) {
    const std::string a = opt->args;
    return a.substr(0, a.find(' '));
}

static bool int_arg(const std::string& arg, const cli::Option* opt, const char* v,
                    long lo, long hi, int& out) {
    long n = 0;
    if (!cli::parse_int(v, lo, hi, n)) {
        startup_report::report("%s: %s must be a whole number from %ld to %ld, not \"%s\".\n",
                arg.c_str(), first_metavar(opt).c_str(), lo, hi, v);
        return false;
    }
    out = static_cast<int>(n);
    return true;
}

static bool hex16_arg(const std::string& arg, const cli::Option* opt, const char* v,
                      uint16_t& out) {
    if (!cli::parse_hex16(v, out)) {
        startup_report::report("%s: %s must be a hexadecimal number from 0 to FFFF (0x prefix optional), "
                "not \"%s\".\n",
                arg.c_str(), first_metavar(opt).c_str(), v);
        return false;
    }
    return true;
}

// GH #417 - a flag that has a jnext.conf key (--machine, --when-slow-prefer,
// --joyN-source/-device, --mouse-release, --quick-snapshot-keep, --audio-gain-*-db)
// accepts exactly the values `--set` accepts for that key, because both ask the
// key table: one vocabulary, two spellings. On true, `out.text` is the canonical
// value; on false the caller prints the flag's own message (they are pinned).
static bool via_table(config_keys::KeyId id, const char* value, config_keys::Assignment& out) {
    const config_keys::Key& k = config_keys::info(id);
    std::string why;
    return config_keys::parse_assignment(
        (std::string(k.section) + "." + k.name + "=" + (value ? value : "")).c_str(), out, why);
}
// --sdcard-writes / --sdcard2-writes: bind FILE as the write journal of the card
// `image` (the one that will be mounted). FILE records that card's identity: the
// digest when `sha256_hex` is given, else size + mtime. Prints and returns false
// on a refusal; a no-op (true) without a FILE.
static bool bind_card_writes(const char* flag, const char* label, const std::string& image,
                             const std::string& file, bool reset, bool readonly,
                             const std::string& sha256_hex)
{
    if (reset && file.empty()) {
        startup_report::report("%s-reset needs %s FILE\n", flag, flag);
        return false;
    }
    if (file.empty()) return true;
    if (readonly) {
        startup_report::report("%s cannot be combined with %s-readonly: "
                        "a write-protected card has no writes to keep.\n",
                flag, std::strncmp(flag, "--sdcard2", 9) == 0 ? "--sdcard2" : "--sdcard");
        return false;
    }
    sd_write_journal::Binding binding;
    std::error_code bind_ec;
    binding.bytes = std::filesystem::file_size(image, bind_ec);
    if (!bind_ec && !sha256_hex.empty()) {
        warm_start::parse_sha256_hex(sha256_hex, binding.sha256);
    } else if (!bind_ec) {
        const auto t = std::filesystem::last_write_time(image, bind_ec);
        binding.mtime = static_cast<int64_t>(t.time_since_epoch().count());
    }
    if (bind_ec) {
        startup_report::report("%s: cannot stat the SD image %s: %s\n", flag, image.c_str(),
                bind_ec.message().c_str());
        return false;
    }
    std::string why;
    if (!sd_write_journal::bind(image, file, binding, reset, why)) {
        if (!reset && sdcard::upgrade::file_belongs_to_backup(sdcard::default_sdcard_dir(), file))
            why += " It holds writes for your previous SD card (" +
                   sdcard::distribution_title(sdcard::upgrade::backup_distribution(sdcard::default_sdcard_dir())) +
                   ", kept as a backup): go back to it "
                   "(--sdcard-go-back), or discard the writes with " + std::string(flag) + "-reset.";
        startup_report::report("%s: %s\n", flag, why.c_str());
        return false;
    }
    if (std::strncmp(flag, "--sdcard2", 9) != 0 && image == sdcard::default_sdcard_image_path()) {
        std::error_code aec;
        sdcard::upgrade::register_overlay(sdcard::default_sdcard_dir(), std::filesystem::absolute(file, aec).string());
    }
    Log::emulator()->info("{} writes are kept in {}; the image is not written", label, file);
    return true;
}

static int run_main(int argc, char* argv[]);   // GH #555: the whole program, below

// GH #555: the real entry point. run_main() is the whole program; when a windowed, attended run
// ends with a failure before its loop started, the reason (kept by startup_report) goes into the
// frontend's own message box too, because a desktop launch has no terminal to show stderr in.
int main(int argc, char* argv[]) {
    const startup_report::Launch launch = startup_report::classify(argc, argv);
    const int rc = run_main(argc, argv);
    if (startup_report::should_show(rc, launch.windowed, launch.unattended,
                                    startup_report::running() || startup_report::dialog_shown())) {
        const std::string text = startup_report::text(rc);
#ifdef ENABLE_QT_UI
        gui::show_startup_error("jnext could not start", text);
#else
        startup_report::show_error_sdl("jnext could not start", text);
#endif
    }
    return rc;
}

static int run_main(int argc, char* argv[]) {
#ifdef _WIN32
    // Must run before any stdout/stderr output and before Qt/SDL init.
    win_attach_parent_console();
#endif

    signal(SIGSEGV, crash_handler);
    signal(SIGABRT, crash_handler);
    signal(SIGFPE,  crash_handler);

#ifdef JNEXT_BROWSER
    // Tell the page which files the run writes for an output option (GH #553). Before the
    // --log-file below, the first of them.
    browser_frontend::install_output_sink();
#endif

    // Where the log goes, and whether it is coloured (GH #235, GH #227).
    //
    // This runs BEFORE Log::init() and before the banner below, and that is the
    // whole point: loggers are built lazily on first use and bound to whatever
    // sink is current at that moment, so a --log-file established after the
    // parse loop would silently drop every line jnext emits while parsing —
    // starting with the version banner. Hence the arity-aware pre-scan of argv
    // rather than a case in the loop; the loop's case below only consumes the
    // value. Applies to every frontend (GUI, SDL, headless): the destination of
    // the log is a logging concern, not a frontend one.
    {
        const auto policy = log_sink_policy::decide(
            cli::prescan_value(argc, argv, cli::OptId::LogFile), std::getenv("NO_COLOR"));
        const Log::SinkResult r = Log::apply_sink_policy(policy);
        if (!r.ok) {
            // Not a log line: the log is precisely what could not be opened.
            startup_report::report("jnext: %s\n", r.error.c_str());
            return 1;
        }
        if (policy.destination == log_sink_policy::Destination::File) output_files::begin(policy.path);
#ifdef JNEXT_BROWSER
        if (policy.destination == log_sink_policy::Destination::File) g_page_log_file = policy.path;
#endif
    }

    // Initialize all loggers at default level (info).
    Log::init();
    startup_report::install_log_tap();   // GH #555: warn/error lines are kept for the start-up error box
    Log::emulator()->info("jnext {}", JNEXT_VERSION_STRING);

    std::string inject_file;
    uint16_t inject_org = 0x8000;
    bool     inject_pc_set = false;
    uint16_t inject_pc  = 0;
    int      inject_delay = 0;
    bool     inject_org_set = false;
    bool     inject_delay_set = false;
    std::string load_file;
    std::string nex_cli_args;      // --nex-args: argument line for a V1.3 CLI buffer
    bool     experimental_nex_v13 = false;  // --experimental-nex-v1.3 (GH #228)
    bool     experimental_core_30303 = false;  // --experimental-core-30303 (GH #629)
    std::string positional_file;   // bare filename arg; shorthand for --load
    std::string sd_card_image;
    bool        sdcard_download_confirm = false;
    bool        sdcard_readonly = false;
    bool        warm_start_regenerate = false;
    std::string sdcard_sha256_arg;     // --sdcard-sha256 as given
    bool        sdcard_sha256_given = false;
    std::string sdcard_writes_file;    // --sdcard-writes FILE
    bool        sdcard_writes_reset = false;
    bool        no_sdcard = false;
    std::string sd_card2_image;        // --sdcard2 FILE: the second SD card (GH #505)
    bool        sdcard2_readonly = false;
    bool        sd_card2_from_prefs = false;   // the path came from Preferences, not the CLI
    std::string sdcard2_writes_file;   // --sdcard2-writes FILE
    bool        sdcard2_writes_reset = false;
    // GH #657 - the +3 floppy interface (--floppy, --disk-*, or --set floppy.*). A `_set` value
    // wins over Preferences.
    bool        floppy_attached = false, floppy_attached_set = false;
    std::string floppy_disk[2];
    bool        floppy_disk_set[2] = {false, false};
    bool        floppy_readonly[2] = {false, false};
    bool        floppy_readonly_set[2] = {false, false};
    bool        floppy_save = false, floppy_save_set = false;
    bool        sdcard_download_force   = false;
    std::string sdcard_upgrade_arg;          // --sdcard-upgrade MODE ("" = not given)
    bool        sdcard_cli_given        = false; // --sdcard on the command line (not the Preferences path)
    // GH #269 — the copy-and-exit SD-card mode.
    std::string sdcard_file_add;       // host file or directory to copy onto the card
    std::string sdcard_file_dest;      // where it lands on the card ("" = root, GH #292)
    int         sdcard_file_add_count  = 0;  // occurrences, so a repeat is refused
    std::string sdcard_create_file, sdcard_create_size;   // GH #640
    std::string sdcard_writes_flatten;   // GH #555: the rescue verbs, terminal commands like file-add
    std::string sdcard_export_dir, sdcard_export_base, sdcard_import_dir;
    int         sdcard_go_back_count = 0, sdcard_delete_backup_count = 0, sdcard_create_count = 0;
    int         sdcard_flatten_count = 0, sdcard_export_count = 0, sdcard_import_count = 0,
                sdcard_export_base_count = 0;
    int         sdcard_file_dest_count = 0;
    std::string sdcard_extract_path;     // GH #557: --sdcard-file-extract PATH (a terminal command)
    int         sdcard_extract_count = 0;
    bool        sdcard_file_force = false;  // permit replacing an existing file
    std::string screenshot_file;
    int         screenshot_delay = 10;        // seconds (used unless screenshot_delay_frames is set)
    bool        screenshot_delay_set = false; // --delayed-screenshot-time given
    int         screenshot_delay_frames = -1; // -1 = unset; if set, overrides screenshot_delay
    uint8_t     screenshot_layers = Renderer::LAYER_ALL;  // --delayed-screenshot-layers
    bool        screenshot_layers_set = false;
    int         auto_exit_delay = -1;         // seconds; -1 = disabled
    int         auto_exit_delay_frames = -1;  // -1 = unset; if set, overrides auto_exit_delay
    std::string snapshot_file;
    int         snapshot_delay_frames = 0;    // --delayed-snapshot-frames
    bool        snapshot_delay_frames_set = false;
    // GH #27 — the two `.jns` flags, held as the three booleans the restore
    // policy already reads. `--snapshot-mode` is ONE axis: setting a position
    // writes BOTH members, so "strict and force at once" — which the two
    // separate booleans this replaced could express and nothing rejected —
    // has no spelling.
    bool        snapshot_uncompressed = false;  // --snapshot-compression off
    int         quick_snapshot_keep = 20;       // --quick-snapshot-keep (0 = unlimited)
    bool        quick_snapshot_keep_set = false;
    bool        snapshot_strict       = false;  // --snapshot-mode strict
    bool        snapshot_force_sdcard = false;  // --snapshot-mode force
    MachineType machine_type = MachineType::ZXN_ISSUE2;
    bool        machine_type_set = false;
    std::string machine_arg = "next";  // raw --machine string, for the benchmark label
    Board       board = Board::Issue2;   // GH #656, --board
    bool        board_set = false;
    bool        headless = false;
    int         benchmark_frames = 0;  // --benchmark N; 0 = disabled
    std::string benchmark_label;       // --benchmark-label; empty = derive
    bool        silent = false;
    bool        silent_set = false;          // GH #417: --silent or --set startup.silent given
    bool        tape_realtime = false;
    bool        tape_realtime_set = false;   // GH #402: --tape-realtime given
    // GH #395 - --tape-auto-play / --no-tape-auto-play: last one wins; `_set`
    // lets the negation override a saved GUI preference.
    bool        tape_auto_play = true;
    bool        tape_auto_play_set = false;
    std::string tape_save_file;
    bool        magic_breakpoint = false;
    bool        persistent_breakpoints = false;
    bool        debugger_start = false;   // GH #548: --debugger / --break-at
    std::string break_at;                 // GH #548: --break-at ADDR|SYMBOL
    bool        remote_target_start = false;   // GH #517: --remote-target given
    // GH #287 — the debugger protocol servers' bind address. Empty means "the
    // user did not say", which leaves EmulatorConfig's loopback default.
    std::string debug_listen_address;
    int         dzrp_port = -1;
    int         zrcp_port = -1;
    int         gdb_port  = -1;
    bool        dzrp_channel = false, zrcp_channel = false, gdb_channel = false;   // GH #545
    std::vector<std::string>              script_files;   // GH #26 WP4
    std::vector<std::pair<uint32_t, int>> script_keys;
    std::string                           map_file;
    std::string                           source_map_file;
    std::string                           annotations_file;
    std::vector<std::string>              import_skoolkit_files;   // GH #389
    std::vector<std::string>              import_ghidra_files;
    std::string                           record_script_file;   // GH #26 WP6
    bool        esxdos_stub = false;
    std::string esxdos_stub_root;
    bool        esxdos_stub_writable = false;
    // GH #25 — emulated ESP-01. `esp_enabled_set` is what makes --no-esp mean
    // something: without it the saved GUI preference could not be told apart
    // from "the user did not ask", and the negation would be unrepresentable.
    bool        esp_enabled = false;
    bool        esp_enabled_set = false;
    // Deduplication and blank rejection live in EspHostPolicy::add, so the CLI
    // and the saved-config reader cannot disagree about what an entry means.
    EspHostPolicy esp_allow;
    bool        esp_allow_set = false;
    // GH #210 — where AT+CIPSERVER binds. Empty means "the user did not say",
    // which leaves EmulatorConfig's loopback default in place; the flag is
    // CLI-only, so there is no saved preference to merge against.
    std::string esp_listen_address;
    // GH #246 — the two edges of a scheduled WiFi outage, in frames. -1 is
    // "never", which is what a run that asks for neither gets.
    int         esp_disassociate_frame = -1;
    int         esp_associate_frame = -1;
    // GH #246 — the station address the module reports. Empty means the
    // module's own synthetic default.
    std::string esp_ip_address;
    // GH #247 — the address reported after the outage ends; empty means "the
    // same one as before".
    std::string esp_ip_address_after;
    // GH #251 — the joystick-connector serial source. Empty path means none;
    // the connector defaults to joy 2, which is the one a real rig uses.
    std::string joy_uart_rx_file;
    long        joy_uart_rx_delay_frames = 0;
    int         joy_uart_connector = 1;
    bool        joy_uart_rx_delay_frames_set = false;
    bool        joy_uart_connector_set = false;
    std::string joy_uart_fifo;
    bool        joy_uart_pty = false;
    // NextPi. `nextpi_enabled_set` is what lets --no-nextpi override a
    // saved preference, as --no-esp does for the ESP.
    bool        nextpi_enabled = false;
    bool        nextpi_enabled_set = false;
    nextpi::CliSettings nextpi_cli;   // --nextpi-dir/-release/-qemu/-audio/-qemu-args (GH #407)
    // NextPi under QEMU. Owned here, by the process, rather than by the
    // Emulator: a hard reset rebuilds the Emulator and must not reboot the Pi
    // (core/pi_qemu.h). Reset explicitly before spdlog shuts down.
#ifndef __EMSCRIPTEN__
    std::unique_ptr<PiQemu> pi_qemu;
#endif
    bool        magic_port_enabled = false;
    uint16_t    magic_port_address = 0;
    bool        magic_script_port_enabled = false;   // GH #644
    uint16_t    magic_script_port_address = 0;
    std::string magic_script_port_file;                  // GH #652
    bool        magic_script_port_file_append = false;
    EmulatorConfig::MagicPortMode magic_port_mode = EmulatorConfig::MagicPortMode::HEX;
    bool        magic_port_mode_set = false;
    std::string record_file;
    std::string wav_record_file;
    std::string wav_record_stems_dir;
    std::string dac_trace_file;
    std::string audio_log_file;
    std::string psg_record_file;
    cli::AudioGainArgs audio_gain;
    std::string rzx_play_file;
    std::string rzx_record_file;
    int         speed_percent = 100;
    bool        speed_percent_set = false;  // Task 66: was --speed given?
    // Issue #35 — what a host that cannot emulate in real time sacrifices.
    audio_pacing::WhenSlowPrefer when_slow_prefer =
        audio_pacing::WhenSlowPrefer::Audio;
    bool        when_slow_prefer_set = false;  // was --when-slow-prefer given?
    // GH #499 - the fast boot's length, in seconds (0 = off); `_set` lets the command line win over the saved one.
    int         fast_boot_seconds = fast_boot::DEFAULT_SECONDS;
    bool        full_border = false, full_border_set = false;   // GH #594 --full-border / --set startup.full_border
    bool        fast_boot_hide = false, fast_boot_hide_set = false;   // GH #544 --set startup.fast_boot_hide_screen
    bool        instant_boot = false, instant_boot_set = false;   // GH #643 --instant-boot / --set startup.instant_boot
    bool        fast_boot_set = false;         // was --fast-boot (or --set startup.fast_boot_seconds) given?
    // GH #365 — how a captured mouse is released.
    pointer_capture::ReleaseMethod mouse_release = pointer_capture::kDefaultReleaseMethod;
    bool        mouse_release_set = false;     // was --mouse-release given?
    std::string gamepad_mappings;              // GH #626 - SDL gamecontrollerdb-format file
    bool        gamepad_mappings_set = false;  // was --gamepad-mappings given?
    int         rewind_buffer_frames = 0;
    bool        trace_enabled = false;
    bool        coverage_enabled = false;
    std::string export_skoolkit_dir;       // GH #389
    std::string export_ghidra_dir;
    std::string bug_report_path;           // GH #492
    std::string compositor_trace_path;
    int         compositor_trace_frame = 250;
    bool        compositor_trace_frame_set = false;
    bool        profile_enabled = false;
    std::string profile_output_path = "profile.dat";
    bool        profile_output_set = false;
    std::string rtc_fixed_arg;
    std::tm     rtc_fixed_tm{};
    // Task 79 — per-connector host input source (Joy 1 / Joy 2). Defaults Sdl;
    // *_set tracks whether the CLI gave a value (for CLI-wins config merge).
    JoySource   joy_source[2]   = { JoySource::Sdl, JoySource::Sdl };
    bool        joy_source_set[2] = { false, false };
    // GH #311 — --joyN-device: the canonical controller id, empty = not given.
    std::string joy_device_id[2];
    // GH #417 - `--set input.joyN_device=` (empty) is a GIVEN Automatic, which an
    // empty joy_device_id could not say.
    bool        joy_device_set[2] = { false, false };
    struct DelayedKeyArg { int delay; std::string key; bool in_frames; };
    std::vector<DelayedKeyArg> delayed_keys;
    struct DelayedNmiArg { int delay; std::string button; bool in_frames; };
    std::vector<DelayedNmiArg> delayed_nmis;
    struct DelayedSdInsertArg { int delay; std::string image; int slot; };
    std::vector<DelayedSdInsertArg> delayed_sd_inserts;   // GH #93
    // GH #381 (owner Q1) - --delayed-pok-frames N FILE and --pok-trainers LIST. The
    // counts are occurrences: a repeat is refused (one POK file per run), and
    // either option without the other is refused below the loop.
    int         pok_frames = 0;
    std::string pok_file;
    int         pok_frames_count = 0;
    std::string pok_trainers_text;
    int         pok_trainers_count = 0;

    // GH #417 - `--set SECTION.KEY=VALUE` and the flags --cpu-speed, --scale and
    // --crt. Every one is translated AT PARSE TIME into the same variables the
    // older flags set, in argument order, so the later of two settings of one key
    // wins whatever its spelling. Nothing here ever reaches jnext.conf: the Qt
    // session merges these into its own copy of the saved values (below), which
    // is never saved.
    std::optional<int> cpu_speed_opt;                           // startup.cpu_speed, an index 0..3
    std::vector<config_keys::Assignment> qt_assignments;        // the keys only the Qt window has
    std::vector<std::pair<std::string, std::string>> debug_key_assignments;   // debugger_keys.ID=COMBO
    std::optional<bool> debugger_attached_opt;                  // debugger.attached
    std::optional<bool> debugger_physical_opt;                  // debugger.physical_addresses
    std::optional<std::string> source_dirs_text;                // paths.source_dirs / --source-dir (GH #420)
    // How each key was spelled on the command line, for the "has no effect" warnings.
    std::vector<std::pair<config_keys::KeyId, std::string>> given_as;
    auto note_given = [&](config_keys::KeyId id, const std::string& spelling) {
        given_as.emplace_back(id, spelling);
    };
    auto spelled = [&](config_keys::KeyId id, const char* fallback) {
        for (auto it = given_as.rbegin(); it != given_as.rend(); ++it)
            if (it->first == id) return it->second;
        return std::string(fallback);
    };
    auto apply_assignment = [&](const config_keys::Assignment& a) {
        using config_keys::KeyId;
        const std::string& t = a.text;
        const bool on  = (t == "true");
        const long num = std::strtol(t.c_str(), nullptr, 10);
        auto gain = [&](cli::OptId id) {
            (void)cli::assign_audio_gain(id, static_cast<float>(std::strtod(t.c_str(), nullptr)), audio_gain);
        };
        auto host_list = [&]() {
            esp_allow = EspHostPolicy{};
            size_t begin = 0;
            while (!t.empty()) {
                const size_t comma = t.find(',', begin);
                esp_allow.add(t.substr(begin, comma == std::string::npos ? std::string::npos : comma - begin));
                if (comma == std::string::npos) break;
                begin = comma + 1;
            }
            esp_allow_set = true;
        };
        // No `default`: the jnext target builds with -Werror=switch, so a row added
        // to config_keys::KEYS fails to compile until it has an arm here.
        switch (a.id) {
        case KeyId::StartupMachineType:
            parse_machine_type(t, machine_type);
            machine_type_set = true;
            machine_arg = t;
            break;
        case KeyId::StartupBoard:
            parse_board(t, board);
            board_set = true;
            break;
        case KeyId::StartupCpuSpeed:
            cpu_speed_opt = static_cast<int>(num);
            break;
        case KeyId::StartupEmulatorSpeedPercent:
            speed_percent = static_cast<int>(num);
            speed_percent_set = true;
            break;
        case KeyId::StartupFullBorder:
            full_border = on;
            full_border_set = true;
            break;
        case KeyId::StartupWindowScale:
        case KeyId::StartupFullscreenFit:
        case KeyId::StartupCrtFilter:
        case KeyId::StartupCrtShader:
        case KeyId::StartupCrtShaderStyle:
        case KeyId::StartupCheckForUpdates:
        case KeyId::StartupReloadOnChange:
        case KeyId::PathsLastLoadDir:
        case KeyId::PathsScreenshotDir:
        case KeyId::SdManagerCard:
        case KeyId::SdManagerCardDir:
        case KeyId::SdManagerHostDir:
        case KeyId::SdManagerStyle:
        case KeyId::ScreenshotQuickDir:
        case KeyId::ScreenshotQuickFormat:
        case KeyId::SourceColourScheme:
        case KeyId::RemoteHost:
        case KeyId::RemotePort:
        case KeyId::RemoteConnectTimeoutMs:
        case KeyId::RemoteResponseTimeoutMs:
        case KeyId::RemoteProgram:
            qt_assignments.push_back(a);   // merged into the Qt session's copy (merge_cli_assignments)
            break;
        case KeyId::StartupSilent:
            silent = on;
            silent_set = true;
            break;
        case KeyId::StartupTapeFastLoad:
            tape_realtime = !on;
            tape_realtime_set = true;
            break;
        case KeyId::StartupTapeAutoPlay:
            tape_auto_play = on;
            tape_auto_play_set = true;
            break;
        case KeyId::StartupFastBootSeconds:
            fast_boot_seconds = static_cast<int>(num);
            fast_boot_set = true;
            break;
        case KeyId::StartupFastBootHideScreen:
            fast_boot_hide = on;
            fast_boot_hide_set = true;
            break;
        case KeyId::StartupInstantBoot:
            instant_boot = on;
            instant_boot_set = true;
            break;
        case KeyId::StartupWhenSlowPrefer:
            when_slow_prefer = (t == "video") ? audio_pacing::WhenSlowPrefer::Video
                                              : audio_pacing::WhenSlowPrefer::Audio;
            when_slow_prefer_set = true;
            break;
        case KeyId::AudioGainDb:       gain(cli::OptId::AudioGainDb); break;
        case KeyId::AudioGainBeeperDb: gain(cli::OptId::AudioGainBeeperDb); break;
        case KeyId::AudioGainAy0Db:    gain(cli::OptId::AudioGainAy0Db); break;
        case KeyId::AudioGainAy1Db:    gain(cli::OptId::AudioGainAy1Db); break;
        case KeyId::AudioGainAy2Db:    gain(cli::OptId::AudioGainAy2Db); break;
        case KeyId::AudioGainDacDb:    gain(cli::OptId::AudioGainDacDb); break;
        case KeyId::PathsSdCardPath:
            sd_card_image = t;
            break;
        case KeyId::PathsSdCard2Path:
            sd_card2_image = t;     // GH #505: an explicit --set, like --sdcard2
            break;
        case KeyId::FloppyAttached:
            floppy_attached = on;
            floppy_attached_set = true;
            break;
        case KeyId::FloppyDiskA:
        case KeyId::FloppyDiskB: {
            const int d = a.id == KeyId::FloppyDiskA ? 0 : 1;
            floppy_disk[d] = t;
            floppy_disk_set[d] = true;
            break;
        }
        case KeyId::FloppyDiskAReadonly:
        case KeyId::FloppyDiskBReadonly: {
            const int d = a.id == KeyId::FloppyDiskAReadonly ? 0 : 1;
            floppy_readonly[d] = on;
            floppy_readonly_set[d] = true;
            break;
        }
        case KeyId::FloppySaveOnExit:
            floppy_save = on;
            floppy_save_set = true;
            break;
        case KeyId::PathsSourceDirs:
            source_dirs_text = t;   // a later --set replaces everything before it; --source-dir appends
            break;
        case KeyId::SnapshotQuickKeep:
            quick_snapshot_keep = (t == "unlimited") ? 0 : static_cast<int>(num);
            quick_snapshot_keep_set = true;
            break;
        case KeyId::InputJoy1Source:
        case KeyId::InputJoy2Source: {
            const int idx = (a.id == KeyId::InputJoy1Source) ? 0 : 1;
            parse_joy_source(t.c_str(), joy_source[idx]);
            joy_source_set[idx] = true;
            break;
        }
        case KeyId::InputJoy1Device:
        case KeyId::InputJoy2Device: {
            const int idx = (a.id == KeyId::InputJoy1Device) ? 0 : 1;
            joy_device_id[idx]  = t;
            joy_device_set[idx] = true;
            break;
        }
        case KeyId::InputMouseRelease:
            pointer_capture::parse_release_method(t, mouse_release);
            mouse_release_set = true;
            break;
        case KeyId::InputGamepadMappings:
            gamepad_mappings = t;
            gamepad_mappings_set = true;
            break;
        case KeyId::DebuggerKey: {
            // A later entry for one action replaces the earlier one.
            bool replaced = false;
            for (auto& e : debug_key_assignments)
                if (e.first == a.family_name) { e.second = t; replaced = true; }
            if (!replaced) debug_key_assignments.emplace_back(a.family_name, t);
            break;
        }
        case KeyId::EspEnabled:
            esp_enabled = on;
            esp_enabled_set = true;
            break;
        case KeyId::EspAllowedHosts:
            host_list();
            break;
        case KeyId::NextpiEnabled:
            nextpi_enabled = on;
            nextpi_enabled_set = true;
            break;
        case KeyId::NextpiDir:        nextpi_cli.dir = t; break;
        case KeyId::NextpiRelease:    nextpi_cli.release = t; break;
        case KeyId::NextpiQemuBinary: nextpi_cli.qemu_binary = t; break;
        case KeyId::NextpiAudio:      nextpi_cli.audio = t; break;
        case KeyId::NextpiQemuArgs:   nextpi_cli.qemu_args = t; break;
        case KeyId::DebuggerAttached:
            debugger_attached_opt = on;
            break;
        case KeyId::DebuggerPhysicalAddresses:
            debugger_physical_opt = on;
            break;
        // Not settings (parse_assignment refuses them before they get here):
        // history, derived names, the file format version, remembered geometry.
        case KeyId::RecentFiles:
        case KeyId::InputJoy1DeviceName:
        case KeyId::InputJoy2DeviceName:
        case KeyId::ConfigVersion:
        case KeyId::DebuggerSize:
        case KeyId::DebuggerPosition:
        case KeyId::DebuggerLayout:
        case KeyId::Count:
            break;
        }
    };

    // Parse command-line arguments.
    //
    // Dispatch is driven by cli::OPTIONS (src/core/cli_options.h), which is the
    // single source of truth for which flags exist and how many values each one
    // takes (issue #43). A flag absent from that table cannot be parsed here, so
    // the table can be diffed against the man page and the two cannot drift.
    //
    // Argument-shortage behaviour is deliberately unchanged: an option whose
    // values run past the end of argv is reported as an unknown option, exactly
    // as the previous `arg == "--x" && i + 1 < argc` chain did.
    const char* card1_spelling[5] = {nullptr, nullptr, nullptr, nullptr, nullptr};   // GH #568
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];

        // The one inline-value form, handled ahead of the table lookup.
        if (arg.rfind(cli::INLINE_VALUE_PREFIX, 0) == 0) {
            Log::parse_levels(arg.substr(std::strlen(cli::INLINE_VALUE_PREFIX)));
            continue;
        }

        const cli::Option* opt = cli::find(arg.c_str());
        if (opt && i + opt->arity < argc) {
            // v[0], v[1] are this option's values; advance past them now so the
            // loop's ++i lands on the next argument.
            const char* const* v = &argv[i + 1];
            i += opt->arity;

#ifdef __EMSCRIPTEN__
            // The browser build has no processes, sockets or script host: a
            // flag that needs one is refused with its reason, never ignored.
            if (const char* why = cli::browser_refusal(opt->id)) {
                startup_report::report("%s: %s\n", arg.c_str(), why);
                return 1;
            }
#ifdef JNEXT_BROWSER
            if (const char* why = browser_page::option_refusal(opt->id)) {
                startup_report::report("%s: %s\n", arg.c_str(), why);
                return 1;
            }
#endif
#endif
#ifndef JNEXT_BROWSER
            // GH #545: the page's debug channel exists only in a page.
            if (const char* why = cli::page_only_refusal(opt->id)) {
                startup_report::report("%s: %s\n", arg.c_str(), why);
                return 1;
            }
#endif

            // GH #568: the first card's options have two spellings (--sdcard / --sdcard1, ...). One
            // spelling per option on a command line: a repeat of the SAME spelling keeps its old meaning
            // (the last wins, or the list grows), two different spellings of one option are refused.
            {
                int slot = -1;
                switch (opt->id) {
                case cli::OptId::Sdcard:                    slot = 0; break;
                case cli::OptId::SdcardReadonly:            slot = 1; break;
                case cli::OptId::SdcardWrites:              slot = 2; break;
                case cli::OptId::SdcardWritesReset:         slot = 3; break;
                case cli::OptId::DelayedSdcardInsertFrames: slot = 4; break;
                default: break;
                }
                if (slot >= 0) {
                    if (card1_spelling[slot] && std::strcmp(card1_spelling[slot], opt->name) != 0) {
                        startup_report::report("%s and %s are the same option; give it once\n",
                                               card1_spelling[slot], opt->name);
                        return 1;
                    }
                    card1_spelling[slot] = opt->name;
                }
            }

            switch (opt->id) {
            case cli::OptId::LogLevel:
                Log::parse_levels(v[0]);
                break;
            case cli::OptId::LogFile:
                // Already applied by the pre-scan above — it had to be, to
                // catch the lines emitted before this loop started. The case
                // exists so the value is consumed rather than reported as an
                // unknown argument (-Wswitch requires it too).
                break;
            case cli::OptId::Inject:
                inject_file = v[0];
                break;
            case cli::OptId::InjectOrg:
                if (!hex16_arg(arg, opt, v[0], inject_org)) return 1;
                inject_org_set = true;
                break;
            case cli::OptId::InjectPc:
                if (!hex16_arg(arg, opt, v[0], inject_pc)) return 1;
                inject_pc_set = true;
                break;
            case cli::OptId::InjectDelay:
                if (!int_arg(arg, opt, v[0], 0, INT_MAX, inject_delay)) return 1;
                inject_delay_set = true;
                break;
            case cli::OptId::Load:
                load_file = v[0];
                break;
            case cli::OptId::NexArgs:
                // Taken verbatim, including spaces and an empty string: the
                // value IS the argument line the guest reads. Whether it can
                // be delivered depends on the NEX header, so the diagnostics
                // live in NexLoader::apply(), which knows the version and the
                // declared buffer (GH #172).
                nex_cli_args = v[0];
                break;
            case cli::OptId::ExperimentalNexV13:
                experimental_nex_v13 = true;
                break;
            case cli::OptId::ExperimentalCore30303:
                experimental_core_30303 = true;
                break;
            case cli::OptId::Sdcard:
                // --sdcard is canonical; --sd-card is a silent (undocumented)
                // alias kept for backward compatibility. Both land here and
                // both consume the FILE argument.
                sd_card_image = v[0];
                sdcard_cli_given = true;
                break;
            case cli::OptId::SdcardDownloadConfirm:
                sdcard_download_confirm = true;
                break;
            case cli::OptId::SdcardDownloadForce:
                sdcard_download_force = true;
                break;
            case cli::OptId::SdcardUpgrade:
                if (std::strcmp(v[0], "ask") != 0 && std::strcmp(v[0], "yes") != 0 &&
                    std::strcmp(v[0], "no") != 0 && std::strcmp(v[0], "never") != 0 &&
                    std::strcmp(v[0], "fresh") != 0) {
                    startup_report::report("--sdcard-upgrade: '%s' is not ask, yes, fresh, no or never.\n", v[0]);
                    return 1;
                }
                sdcard_upgrade_arg = v[0];
                break;
            case cli::OptId::SdcardReadonly:
                sdcard_readonly = true;
                break;
            case cli::OptId::SdcardFileAdd:
                sdcard_file_add = v[0];
                ++sdcard_file_add_count;
                break;
            case cli::OptId::SdcardFileExtract:
                sdcard_extract_path = v[0];
                ++sdcard_extract_count;
                break;
            case cli::OptId::SdcardCreate:
                sdcard_create_file = v[0];
                sdcard_create_size = v[1];
                ++sdcard_create_count;
                break;
            case cli::OptId::SdcardWritesFlatten:
                sdcard_writes_flatten = v[0];
                ++sdcard_flatten_count;
                break;
            case cli::OptId::SdcardExportChanges:
                sdcard_export_dir = v[0];
                ++sdcard_export_count;
                break;
            case cli::OptId::SdcardExportBase:
                sdcard_export_base = v[0];
                ++sdcard_export_base_count;
                break;
            case cli::OptId::SdcardImportChanges:
                sdcard_import_dir = v[0];
                ++sdcard_import_count;
                break;
            case cli::OptId::SdcardGoBack:
                ++sdcard_go_back_count;
                break;
            case cli::OptId::SdcardDeleteBackup:
                ++sdcard_delete_backup_count;
                break;
            case cli::OptId::SdcardFileDest:
                sdcard_file_dest = v[0];
                ++sdcard_file_dest_count;
                break;
            case cli::OptId::SdcardFileForce:
                sdcard_file_force = true;
                break;
            case cli::OptId::WarmStartRegenerate:
                warm_start_regenerate = true;
                break;
            case cli::OptId::SdcardSha256:
                sdcard_sha256_arg = v[0];
                sdcard_sha256_given = true;
                break;
            case cli::OptId::SdcardWrites:
                sdcard_writes_file = v[0];
                break;
            case cli::OptId::SdcardWritesReset:
                sdcard_writes_reset = true;
                break;
            case cli::OptId::NoSdcard:
                no_sdcard = true;
                break;
            case cli::OptId::Sdcard2:
                sd_card2_image = v[0];
                break;
            case cli::OptId::Sdcard2Readonly:
                sdcard2_readonly = true;
                break;
            case cli::OptId::Sdcard2Writes:
                sdcard2_writes_file = v[0];
                break;
            case cli::OptId::Floppy:
                floppy_attached = floppy_attached_set = true;
                break;
            case cli::OptId::DiskA:
            case cli::OptId::DiskB: {
                const int d = opt->id == cli::OptId::DiskA ? 0 : 1;
                floppy_disk[d] = v[0];
                floppy_disk_set[d] = true;
                break;
            }
            case cli::OptId::DiskAReadonly:
            case cli::OptId::DiskBReadonly: {
                const int d = opt->id == cli::OptId::DiskAReadonly ? 0 : 1;
                floppy_readonly[d] = floppy_readonly_set[d] = true;
                break;
            }
            case cli::OptId::DiskSave:
                floppy_save = floppy_save_set = true;
                break;
            case cli::OptId::Sdcard2WritesReset:
                sdcard2_writes_reset = true;
                break;
            case cli::OptId::DelayedScreenshot:
                screenshot_file = v[0];
                break;
            case cli::OptId::DelayedScreenshotTime:
                if (!int_arg(arg, opt, v[0], 0, cli::MAX_DELAY_SECONDS, screenshot_delay)) return 1;
                screenshot_delay_set = true;
                break;
            case cli::OptId::DelayedScreenshotFrames:
                if (!int_arg(arg, opt, v[0], 0, INT_MAX, screenshot_delay_frames)) return 1;
                break;
            case cli::OptId::DelayedScreenshotLayers: {
                std::string err;
                if (!Renderer::parse_layer_mask(v[0], screenshot_layers, err)) {
                    startup_report::report("--delayed-screenshot-layers: %s\n", err.c_str());
                    return 1;
                }
                screenshot_layers_set = true;
                break;
            }
            case cli::OptId::DelayedAutomaticExit:
                if (!int_arg(arg, opt, v[0], 0, cli::MAX_DELAY_SECONDS, auto_exit_delay)) return 1;
                break;
            case cli::OptId::DelayedAutomaticExitFrames:
                if (!int_arg(arg, opt, v[0], 0, INT_MAX, auto_exit_delay_frames)) return 1;
                break;
            case cli::OptId::DelayedSnapshot:
                snapshot_file = v[0];
                break;
            case cli::OptId::DelayedSnapshotFrames:
                if (!int_arg(arg, opt, v[0], 0, INT_MAX, snapshot_delay_frames)) return 1;
                snapshot_delay_frames_set = true;
                break;
            // GH #27 — the two `.jns` flags (design §15.1). They reach the
            // emulator through EmulatorConfig, because both the save and the
            // load happen inside it and the frontends only carry the file
            // name.
            case cli::OptId::SnapshotCompression:
                // A WRITE option, not a restore policy — which is why it is
                // its own flag and not a `--snapshot-mode` position.
                if (!cli::parse_snapshot_compression(v[0], snapshot_uncompressed)) {
                    startup_report::report("--snapshot-compression: STATE must be on or off, "
                                 "not \"%s\".\n",
                                 v[0]);
                    return 1;
                }
                break;
            case cli::OptId::QuickSnapshotKeep:
                if (!cli::parse_quick_snapshot_keep(v[0], quick_snapshot_keep)) {
                    startup_report::report("--quick-snapshot-keep: N must be a whole number from 1 to "
                                 "1000000, or \"unlimited\", not \"%s\".\n", v[0]);
                    return 1;
                }
                quick_snapshot_keep_set = true;
                note_given(config_keys::KeyId::SnapshotQuickKeep, arg);
                break;
            case cli::OptId::SnapshotMode:
                // The mapping lives in `cli_options.h` so a test can assert it
                // directly. It writes BOTH booleans on every accepted MODE,
                // which is what makes "strict and force at once" — spellable
                // with the two flags this replaced — unreachable here.
                if (!cli::parse_snapshot_mode(v[0], snapshot_strict,
                                              snapshot_force_sdcard)) {
                    startup_report::report("--snapshot-mode: MODE must be strict, normal or "
                                 "force, not \"%s\".\n",
                                 v[0]);
                    return 1;
                }
                break;
            case cli::OptId::Machine:
                if (config_keys::Assignment a;
                    !via_table(config_keys::KeyId::StartupMachineType, v[0], a) ||
                    !parse_machine_type(a.text, machine_type)) {
                    startup_report::report("Unknown machine type: %s (valid: 48k, 128k, plus3, pentagon, next)\n", v[0]);
                    return 1;
                }
                machine_type_set = true;
                machine_arg = v[0];
                break;
            case cli::OptId::Board:
                if (config_keys::Assignment a;
                    !via_table(config_keys::KeyId::StartupBoard, v[0], a) ||
                    !parse_board(a.text, board)) {
                    startup_report::report("Unknown board: %s (valid: issue2, issue4, issue5, or ks1, ks2, ks3)\n", v[0]);
                    return 1;
                }
                board_set = true;
                break;
            case cli::OptId::Headless:
                headless = true;
                break;
            case cli::OptId::Benchmark:
                if (!int_arg(arg, opt, v[0], 1, INT_MAX, benchmark_frames)) return 1;
                break;
            case cli::OptId::BenchmarkLabel:
                // Canonical workload name for the BENCH line (Task 27 T1 review):
                // bench.sh passes its workload names through so BENCH lines and
                // baseline files agree; grep-ability across tasks depends on it.
                benchmark_label = v[0];
                if (benchmark_label.empty() ||
                    benchmark_label.find_first_of(" \t") != std::string::npos) {
                    startup_report::report("--benchmark-label: label must be non-empty with no "
                            "whitespace (the BENCH line is space-delimited)\n");
                    return 1;
                }
                break;
            case cli::OptId::Silent:
                silent = true;
                silent_set = true;
                break;
            case cli::OptId::FullBorder:
                full_border = true;
                full_border_set = true;
                break;
            case cli::OptId::InstantBoot:
                instant_boot = true;
                instant_boot_set = true;
                break;
            case cli::OptId::TapeRealtime:
                tape_realtime = true;
                tape_realtime_set = true;
                break;
            case cli::OptId::TapeAutoPlay:
                tape_auto_play = true;
                tape_auto_play_set = true;
                break;
            case cli::OptId::NoTapeAutoPlay:
                tape_auto_play = false;
                tape_auto_play_set = true;
                break;
            case cli::OptId::TapeSave:
                tape_save_file = v[0];
                break;
            case cli::OptId::MagicBreakpoint:
                magic_breakpoint = true;
                break;
            case cli::OptId::PersistentBreakpoints:
                persistent_breakpoints = true;
                break;
            case cli::OptId::Debugger:
                debugger_start = true;
                break;
            case cli::OptId::BreakAt:
                // GH #548: implies --debugger. An empty value names nothing to stop at.
                if (v[0][0] == '\0') {
                    startup_report::report("--break-at: ADDR|SYMBOL must not be empty.\n");
                    return 1;
                }
                break_at = v[0];
                debugger_start = true;
                break;
            case cli::OptId::DzrpPort: {
                // A port that silently became another one would be a server
                // the user cannot find, so anything but 0..65535, whole, is a
                // usage error — `11000x` is not 11000.
                long n = 0;
                if (!cli::parse_int(v[0], 0, 65535, n)) {
                    startup_report::report("--dzrp-port: PORT must be a number from 0 to 65535, not \"%s\" "
                            "(0 binds an OS-chosen port and logs it).\n",
                            v[0]);
                    return 1;
                }
                dzrp_port = static_cast<int>(n);
                break;
            }
            case cli::OptId::GdbPort: {
                // GH #281 — the same rule, for the same reason, as --dzrp-port.
                long n = 0;
                if (!cli::parse_int(v[0], 0, 65535, n)) {
                    startup_report::report("--gdb-port: PORT must be a number from 0 to 65535, not \"%s\" "
                            "(0 binds an OS-chosen port and logs it).\n",
                            v[0]);
                    return 1;
                }
                gdb_port = static_cast<int>(n);
                break;
            }
            case cli::OptId::Script:
                script_files.emplace_back(v[0]);
                break;
            case cli::OptId::ScriptKey: {
                // GH #26 WP4 (§6.6) — both whole numbers (cli::parse_script_key).
                uint32_t frame = 0;
                int      key   = 0;
                if (!cli::parse_script_key(v[0], v[1], frame, key)) {
                    startup_report::report("--script-key: FRAME must be a whole number from 0 and N a key from 1 "
                            "to 8, not \"%s\" \"%s\".\n",
                            v[0], v[1]);
                    return 1;
                }
                script_keys.emplace_back(frame, key);
                break;
            }
            case cli::OptId::Map:
                map_file = v[0];
                break;
            case cli::OptId::SourceMap:
                source_map_file = v[0];
                break;
            case cli::OptId::Annotations:
                annotations_file = v[0];
                break;
            case cli::OptId::ImportSkoolkit:
                import_skoolkit_files.push_back(v[0]);
                break;
            case cli::OptId::ImportGhidra:
                import_ghidra_files.push_back(v[0]);
                break;
            case cli::OptId::SourceDir: {
                // ONE directory per occurrence, appended to the list --set may have
                // given (the esp-allow semantics). Merged into the Qt session's copy
                // below; never written to jnext.conf.
                std::string list = source_dirs_text.value_or(std::string());
                std::string why;
                if (!config_keys::append_list_entry(list, v[0], why)) {
                    startup_report::report("%s\n", why.c_str());
                    return 1;
                }
                source_dirs_text = list;
                note_given(config_keys::KeyId::PathsSourceDirs, arg);
                break;
            }
            case cli::OptId::RecordScript:
                record_script_file = v[0];
                break;
            case cli::OptId::ZrcpPort: {
                // GH #280 — the same port rule and the same strictness as
                // --dzrp-port: `10000x` is not 10000.
                long n = 0;
                if (!cli::parse_int(v[0], 0, 65535, n)) {
                    startup_report::report("--zrcp-port: PORT must be a number from 0 to 65535, not \"%s\" "
                            "(0 binds an OS-chosen port and logs it).\n",
                            v[0]);
                    return 1;
                }
                zrcp_port = static_cast<int>(n);
                break;
            }
            case cli::OptId::DebugChannel: {
                cli::DebugProtocol dp;
                if (!cli::parse_debug_protocol(v[0], dp)) {
                    startup_report::report("--debug-channel: PROTOCOL must be dzrp, zrcp or gdb, not \"%s\".\n",
                            v[0]);
                    return 1;
                }
                (dp == cli::DebugProtocol::Dzrp   ? dzrp_channel
                 : dp == cli::DebugProtocol::Zrcp ? zrcp_channel
                                                  : gdb_channel) = true;
                break;
            }
            case cli::OptId::DebugListenAddress: {
                // Validated HERE, as --esp-listen-address is and for the same
                // reason: a typo in the one control that decides who may reach
                // an unauthenticated debugger must be a usage error at once,
                // not a bind failure reported by a server much later.
                esp::IpAddress parsed;
                if (!esp::parse_ip(v[0], parsed)) {
                    startup_report::report("--debug-listen-address: ADDR must be a numeric IP address "
                            "(e.g. 127.0.0.1 or 0.0.0.0), not \"%s\".\n"
                            "  A name is rejected on purpose: a bind address resolved "
                            "through DNS could change under you.\n",
                            v[0]);
                    return 1;
                }
                debug_listen_address = v[0];
                break;
            }
            case cli::OptId::RemoteTarget: {
                // GH #517: the address becomes remote.host / remote.port in the SAME stream
                // --set feeds, at this position: the later of this flag and a --set wins.
                jnext::remote::LinkSpec spec;
                std::string why;
                if (!jnext::remote::parse_link_uri(v[0], spec, why)) {
                    startup_report::report("--remote-target: \"%s\": %s\n", v[0], why.c_str());
                    return 1;
                }
                note_given(config_keys::KeyId::RemoteHost, arg);
                apply_assignment({ config_keys::KeyId::RemoteHost, {}, spec.host });
                note_given(config_keys::KeyId::RemotePort, arg);
                apply_assignment({ config_keys::KeyId::RemotePort, {}, std::to_string(spec.port) });
                remote_target_start = true;
                break;
            }
            case cli::OptId::EsxdosStub:
                esxdos_stub = true;
                break;
            case cli::OptId::EsxdosStubRoot:
                esxdos_stub_root = v[0];
                esxdos_stub = true;   // the root IS the stub, served properly
                break;
            case cli::OptId::EsxdosStubWritable:
                esxdos_stub_writable = true;
                break;
            // --esp / --no-esp: last one wins, like any other repeated flag.
            case cli::OptId::Esp:
                esp_enabled = true;
                esp_enabled_set = true;
                break;
            case cli::OptId::NoEsp:
                esp_enabled = false;
                esp_enabled_set = true;
                break;
            case cli::OptId::EspAllow:
                // ONE host per occurrence; repeat the option for more. A comma
                // is rejected rather than taken literally, because taking it
                // literally is the dangerous reading: `--esp-allow a.com,b.com`
                // would be stored as the single unmatchable host name
                // "a.com,b.com", every connection would be refused, and the
                // user would be looking at an allowlist that appears to list
                // the two hosts they wanted. The mistake is invited by the
                // config file, whose `allowed_hosts` IS comma-separated (it is
                // a QSettings string list), so the two formats must not fail
                // silently at each other. No legal host name contains a comma.
                if (std::strchr(v[0], ',') != nullptr) {
                    startup_report::report("--esp-allow: HOST must be a single host name; commas are not "
                            "separators here.\n"
                            "  Repeat the option instead: --esp-allow a.example "
                            "--esp-allow b.example\n");
                    return 1;
                }
                // A blank entry is rejected rather than dropped: a silently
                // ignored allowlist entry would leave the user believing a
                // restriction is in force that is not.
                if (!esp_allow.add(v[0])) {
                    startup_report::report("--esp-allow: HOST must not be empty.\n");
                    return 1;
                }
                esp_allow_set = true;
                note_given(config_keys::KeyId::EspAllowedHosts, arg);
                break;
            case cli::OptId::EspListenAddress: {
                // Validated HERE rather than at bind time, because a typo in a
                // security control must be a usage error the user sees at once,
                // not an `ERROR` the guest gets minutes later with no way to
                // tell it from a port already in use.
                esp::IpAddress parsed;
                if (!esp::parse_ip(v[0], parsed)) {
                    startup_report::report("--esp-listen-address: ADDR must be a numeric IP address "
                            "(e.g. 127.0.0.1 or 0.0.0.0), not \"%s\".\n"
                            "  A name is rejected on purpose: a bind address resolved "
                            "through DNS could change under you.\n",
                            v[0]);
                    return 1;
                }
                esp_listen_address = v[0];
                break;
            }
            case cli::OptId::EspDelayedDisassociateFrames:
            case cli::OptId::EspDelayedAssociateFrames: {
                // Parsed here rather than stored raw, because a schedule that
                // silently does nothing is the failure this option exists to
                // avoid: the whole point is a bench that can execute the
                // guest's "the address went away" path, and a run that never
                // reached the edge would report a green pass for a path it
                // never took. A negative frame is refused for the same reason
                // (there is no frame before the first one), and so is a value
                // with trailing junk — `10s` reading as frame 10 would be a
                // different outage than the one asked for.
                const bool down = (opt->id == cli::OptId::EspDelayedDisassociateFrames);
                long n = 0;
                if (!cli::parse_int(v[0], 0, INT_MAX, n)) {
                    startup_report::report("%s: N must be a non-negative frame number, not \"%s\".\n",
                            arg.c_str(), v[0]);
                    return 1;
                }
                (down ? esp_disassociate_frame : esp_associate_frame) = static_cast<int>(n);
                break;
            }
            case cli::OptId::EspIpAddress:
            case cli::OptId::EspIpAddressAfter: {
                // ONE arm for both addresses (GH #247): the validation is
                // identical, and two copies of it are how the pre- and
                // post-outage flags would come to disagree about what a legal
                // address is.
                //
                // Numeric only, and validated HERE for the same reason
                // --esp-listen-address is: a typo must be a usage error the
                // user sees at once, not a malformed string the guest is
                // handed minutes later inside an otherwise-normal AT reply.
                // A NAME is refused too — this is what the module CLAIMS its
                // address is, and a claim that depends on DNS is one that
                // could differ between two runs of the same command.
                esp::IpAddress parsed;
                if (!esp::parse_ip(v[0], parsed)) {
                    startup_report::report("%s: ADDR must be a numeric IP address "
                            "(e.g. 192.168.1.50), not \"%s\".\n",
                            arg.c_str(), v[0]);
                    return 1;
                }
                // 0.0.0.0 is the address the module reports while it is OFF
                // its network (GH #246). Accepting it as the configured one
                // would make "associated" and "not associated" indis-
                // tinguishable to the guest, which is the single observation
                // this whole feature exists to make.
                //
                // Compared NUMERICALLY, not as text: `000.000.000.000` and
                // `0.0.0.0` are the same address, and a string compare accepts
                // the first (review finding, GH #246).
                esp::IpAddress unassociated;
                esp::parse_ip(esp::AtEngine::UNASSOCIATED_IP, unassociated);
                if (parsed == unassociated) {
                    startup_report::report("%s: %s is what the module reports while it is "
                            "NOT associated, so it cannot also be its address.\n",
                            arg.c_str(), esp::AtEngine::UNASSOCIATED_IP);
                    return 1;
                }
                if (opt->id == cli::OptId::EspIpAddress) esp_ip_address = v[0];
                else                                     esp_ip_address_after = v[0];
                break;
            }
            case cli::OptId::MagicPort:
                magic_port_enabled = true;
                if (!hex16_arg(arg, opt, v[0], magic_port_address)) return 1;
                break;
            case cli::OptId::MagicScriptPort:
                magic_script_port_enabled = true;
                if (!hex16_arg(arg, opt, v[0], magic_script_port_address)) return 1;
                break;
            case cli::OptId::MagicScriptPortFile:
                magic_script_port_file = v[0];
                break;
            case cli::OptId::MagicScriptPortFileAppend:
                magic_script_port_file_append = true;
                break;
            case cli::OptId::MagicPortMode: {
                std::string mode = v[0];
                for (auto& c : mode) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                if (mode == "hex") magic_port_mode = EmulatorConfig::MagicPortMode::HEX;
                else if (mode == "dec") magic_port_mode = EmulatorConfig::MagicPortMode::DEC;
                else if (mode == "ascii") magic_port_mode = EmulatorConfig::MagicPortMode::ASCII;
                else if (mode == "line") magic_port_mode = EmulatorConfig::MagicPortMode::LINE;
                else { startup_report::report("Unknown magic port mode: %s (valid: hex, dec, ascii, line)\n", v[0]); return 1; }
                magic_port_mode_set = true;
                break;
            }
            case cli::OptId::Record:
                record_file = v[0];
                break;
            case cli::OptId::WavRecord:
                wav_record_file = v[0];
                break;
            case cli::OptId::WavRecordStems:
                wav_record_stems_dir = v[0];
                break;
            case cli::OptId::DacTrace:
                dac_trace_file = v[0];
                break;
            case cli::OptId::AudioLog:
                audio_log_file = v[0];
                break;
            case cli::OptId::PsgRecord:
                psg_record_file = v[0];
                break;
            case cli::OptId::AudioGainDb:
            case cli::OptId::AudioGainBeeperDb:
            case cli::OptId::AudioGainAy0Db:
            case cli::OptId::AudioGainAy1Db:
            case cli::OptId::AudioGainAy2Db:
            case cli::OptId::AudioGainDacDb: {
                // The same values --set audio.gain_*_db takes (the key table).
                config_keys::KeyId gk = config_keys::KeyId::AudioGainDb;
                switch (opt->id) {
                case cli::OptId::AudioGainBeeperDb: gk = config_keys::KeyId::AudioGainBeeperDb; break;
                case cli::OptId::AudioGainAy0Db:    gk = config_keys::KeyId::AudioGainAy0Db; break;
                case cli::OptId::AudioGainAy1Db:    gk = config_keys::KeyId::AudioGainAy1Db; break;
                case cli::OptId::AudioGainAy2Db:    gk = config_keys::KeyId::AudioGainAy2Db; break;
                case cli::OptId::AudioGainDacDb:    gk = config_keys::KeyId::AudioGainDacDb; break;
                default: break;
                }
                config_keys::Assignment ga;
                if (!via_table(gk, v[0], ga)) {
                    startup_report::report("%s: expected a number from -24 to +24 dB, not \"%s\".\n",
                            arg.c_str(), v[0]);
                    return 1;
                }
                (void)cli::assign_audio_gain(opt->id, static_cast<float>(std::strtod(ga.text.c_str(), nullptr)),
                                             audio_gain);
                break;
            }
            case cli::OptId::RzxPlay:
                rzx_play_file = v[0];
                break;
            case cli::OptId::RzxRecord:
                rzx_record_file = v[0];
                break;
            case cli::OptId::Speed:
                {
                    long n = 0;
                    if (!cli::parse_int(v[0], INT_MIN, INT_MAX, n)) {
                        startup_report::report("--speed: PERCENT must be a whole number (outside 10..1000 it "
                                "is clamped), not \"%s\".\n", v[0]);
                        return 1;
                    }
                    speed_percent = static_cast<int>(n);
                }
                if (speed_percent < 10) speed_percent = 10;
                if (speed_percent > 1000) speed_percent = 1000;
                speed_percent_set = true;
                note_given(config_keys::KeyId::StartupEmulatorSpeedPercent, arg);
                break;
            case cli::OptId::FastBoot: {
                config_keys::Assignment fa;
                if (!via_table(config_keys::KeyId::StartupFastBootSeconds, v[0], fa)) {
                    startup_report::report("--fast-boot: SECONDS must be a whole number from 0 to %d, not \"%s\".\n",
                            fast_boot::MAX_SECONDS, v[0]);
                    return 1;
                }
                fast_boot_seconds = static_cast<int>(std::strtol(fa.text.c_str(), nullptr, 10));
                fast_boot_set = true;
                note_given(config_keys::KeyId::StartupFastBootSeconds, arg);
                break;
            }
            case cli::OptId::WhenSlowPrefer: {
                config_keys::Assignment wa;
                if (via_table(config_keys::KeyId::StartupWhenSlowPrefer, v[0], wa)) {
                    when_slow_prefer = wa.text == "video" ? audio_pacing::WhenSlowPrefer::Video
                                                          : audio_pacing::WhenSlowPrefer::Audio;
                } else {
                    startup_report::report("Unknown --when-slow-prefer value: %s (valid: audio, video)\n",
                            v[0]);
                    return 1;
                }
                when_slow_prefer_set = true;
                note_given(config_keys::KeyId::StartupWhenSlowPrefer, arg);
                break;
            }
            case cli::OptId::Joy1Source:
            case cli::OptId::Joy2Source: {
                const int idx = (opt->id == cli::OptId::Joy1Source) ? 0 : 1;
                JoySource src;
                config_keys::Assignment ja;
                if (!via_table(idx == 0 ? config_keys::KeyId::InputJoy1Source
                                        : config_keys::KeyId::InputJoy2Source, v[0], ja) ||
                    !parse_joy_source(ja.text.c_str(), src)) {
                    startup_report::report("Invalid %s value '%s' (expected 'sdl', 'keys' or 'none')\n",
                                 arg.c_str(), v[0]);
                    return 1;
                }
                joy_source[idx]     = src;
                joy_source_set[idx] = true;
                note_given(idx == 0 ? config_keys::KeyId::InputJoy1Source
                                    : config_keys::KeyId::InputJoy2Source, arg);
                break;
            }
            case cli::OptId::Joy1Device:
            case cli::OptId::Joy2Device: {
                const int idx = (opt->id == cli::OptId::Joy1Device) ? 0 : 1;
                config_keys::Assignment da;
                if (!via_table(idx == 0 ? config_keys::KeyId::InputJoy1Device
                                        : config_keys::KeyId::InputJoy2Device, v[0], da)) {
                    startup_report::report("Invalid %s value '%s' (expected the 32-hex-digit controller id "
                        "jnext logs, optionally followed by #N)\n", arg.c_str(), v[0]);
                    return 1;
                }
                joy_device_id[idx]  = da.text;   // empty = Automatic, as --set input.joyN_device= says
                joy_device_set[idx] = true;
                note_given(idx == 0 ? config_keys::KeyId::InputJoy1Device
                                    : config_keys::KeyId::InputJoy2Device, arg);
                break;
            }
            case cli::OptId::GamepadMappings:
                gamepad_mappings = v[0];
                gamepad_mappings_set = true;
                note_given(config_keys::KeyId::InputGamepadMappings, arg);
                break;
            case cli::OptId::MouseRelease:
                if (config_keys::Assignment ma;
                    !via_table(config_keys::KeyId::InputMouseRelease, v[0], ma) ||
                    !pointer_capture::parse_release_method(ma.text, mouse_release)) {
                    startup_report::report("Unknown --mouse-release value: %s (valid: ctrl-alt, middle-click, esc)\n",
                        v[0]);
                    return 1;
                }
                mouse_release_set = true;
                note_given(config_keys::KeyId::InputMouseRelease, arg);
                break;
            case cli::OptId::TouchKeyboard: {
                cli::TouchKeyboard tk;
                if (!cli::parse_touch_keyboard(v[0], tk)) {
                    startup_report::report("Unknown --touch-keyboard value: %s (valid: auto, on, off)\n", v[0]);
                    return 1;
                }
#ifdef JNEXT_BROWSER
                browser_frontend::set_touch_keyboard(static_cast<int>(tk));
#else
                startup_report::report("warning: --touch-keyboard has no effect outside a browser page; ignoring.\n");
#endif
                break;
            }
            case cli::OptId::JoyUartRx:
                joy_uart_rx_file = v[0];
                break;
            case cli::OptId::JoyUartFifo:
                joy_uart_fifo = v[0];
                break;
            case cli::OptId::JoyUartPty:
                joy_uart_pty = true;
                break;
            case cli::OptId::Nextpi:
                nextpi_enabled = true;
                nextpi_enabled_set = true;
                break;
            case cli::OptId::NoNextpi:
                nextpi_enabled = false;
                nextpi_enabled_set = true;
                break;
            case cli::OptId::NextpiDir:      nextpi_cli.dir = v[0]; break;
            case cli::OptId::NextpiRelease:  nextpi_cli.release = v[0]; break;
            case cli::OptId::NextpiQemu:     nextpi_cli.qemu_binary = v[0]; break;
            case cli::OptId::NextpiAudio:    nextpi_cli.audio = v[0]; break;
            case cli::OptId::NextpiQemuArgs: nextpi_cli.qemu_args = v[0]; break;
            case cli::OptId::JoyUartRxDelayFrames: {
                // Parsed here so a typo is a usage error, not a stream that
                // starts at frame 0 and is spent before the guest is listening
                // — the exact silent no-op this option exists to prevent.
                if (!cli::parse_int(v[0], 0, INT_MAX, joy_uart_rx_delay_frames)) {
                    startup_report::report("--joy-uart-rx-delay-frames: N must be a non-negative "
                                 "whole number of frames, not \"%s\".\n", v[0]);
                    return 1;
                }
                joy_uart_rx_delay_frames_set = true;
                break;
            }
            case cli::OptId::JoyUartConnector: {
                // 1 or 2 — the user-facing names for the two sockets, matching
                // --joy1-source / --joy2-source. Stored 0-based, as the VHDL
                // LEFT/RIGHT pair is.
                if (std::strcmp(v[0], "1") == 0)      joy_uart_connector = 0;
                else if (std::strcmp(v[0], "2") == 0) joy_uart_connector = 1;
                else {
                    startup_report::report("--joy-uart-connector: N must be 1 or 2, not \"%s\".\n",
                                 v[0]);
                    return 1;
                }
                joy_uart_connector_set = true;
                break;
            }
            case cli::OptId::DelayedKeypress:
            case cli::OptId::DelayedKeypressFrames: {
                // SECS form: stored as-is; HeadlessApp converts to frames at
                // run() start using the active machine's framerate.
                // FRAMES form: stored as frames directly.
                const bool in_frames = (opt->id == cli::OptId::DelayedKeypressFrames);
                int dk_n = 0;
                if (!int_arg(arg, opt, v[0], 0, in_frames ? INT_MAX : cli::MAX_DELAY_SECONDS, dk_n)) return 1;
                std::string dk_key = v[1];
                // Key-name parsing (single char, ENTER/SPACE/cursor names,
                // punctuation, sym+X / caps+X compounds) lives in
                // HeadlessApp::set_delayed_keypress, which rejects unknown
                // names loudly (Task 57). Just store the raw name here.
                // Queued UNCONDITIONALLY, including an empty name (GH #317): the
                // parser rejects what it does not recognise, and skipping it here
                // would drop the press silently.
                delayed_keys.push_back({dk_n, dk_key, in_frames});
                break;
            }
            case cli::OptId::DelayedNmi:
            case cli::OptId::DelayedNmiFrames: {
                // Same two-form shape as --delayed-keypress: SECS is
                // converted to frames by HeadlessApp at run() start
                // using the active machine's framerate; FRAMES is
                // stored directly. Button-name parsing (mf/m1 vs
                // divmmc/drive) lives in HeadlessApp::set_delayed_nmi,
                // which rejects unknown names loudly. Store the raw
                // name here (GH #209).
                const bool in_frames = (opt->id == cli::OptId::DelayedNmiFrames);
                int dn_n = 0;
                if (!int_arg(arg, opt, v[0], 0, in_frames ? INT_MAX : cli::MAX_DELAY_SECONDS, dn_n)) return 1;
                // Queued UNCONDITIONALLY, including an empty name: the
                // parser below rejects what it does not recognise, and an
                // empty BUTTON is exactly such a name. Skipping it here
                // instead would drop the press silently, which is the one
                // outcome this option must never produce.
                delayed_nmis.push_back({dn_n, v[1], in_frames});
                break;
            }
            case cli::OptId::DelayedSdcardInsertFrames:
            case cli::OptId::DelayedSdcard2InsertFrames: {
                // GH #93. The image is checked when the change is performed,
                // which refuses an unreadable one and fails the run. Two things
                // are refused HERE, because each would otherwise run on and
                // exit 0: an empty FILE is an EJECT to the emulator (a script
                // with an unset variable would pull the card), and a bad N.
                const bool second = opt->id == cli::OptId::DelayedSdcard2InsertFrames;
                const char* flag = opt->name;   // as typed (--delayed-sdcard1-insert-frames is the first slot's alias)
                long n = 0;
                if (!cli::parse_int(v[0], 0, INT_MAX, n)) {
                    startup_report::report("%s: N must be a "
                                    "non-negative frame number, not \"%s\".\n", flag, v[0]);
                    return 1;
                }
                if (*v[1] == '\0') {
                    startup_report::report("%s: FILE is empty. "
                                    "It names the SD-card image to insert.\n", flag);
                    return 1;
                }
                delayed_sd_inserts.push_back({static_cast<int>(n), v[1], second ? 1 : 0});
                break;
            }
            case cli::OptId::DelayedPokFrames:
                // GH #381. N is checked here; the file and the list are read below
                // the loop, once --help and --version have had their say.
                if (!int_arg(arg, opt, v[0], 0, INT_MAX, pok_frames)) return 1;
                pok_file = v[1];
                ++pok_frames_count;
                break;
            case cli::OptId::PokTrainers:
                pok_trainers_text = v[0];
                ++pok_trainers_count;
                break;
            case cli::OptId::RewindBufferSize:
                if (!int_arg(arg, opt, v[0], 0, INT_MAX, rewind_buffer_frames)) return 1;
                break;
            case cli::OptId::Trace:
                trace_enabled = true;
                break;
            case cli::OptId::Coverage:
                coverage_enabled = true;
                break;
            case cli::OptId::ExportSkoolkit:
                export_skoolkit_dir = v[0];
                break;
            case cli::OptId::ExportGhidra:
                export_ghidra_dir = v[0];
                break;
            case cli::OptId::BugReport:
                bug_report_path = v[0];
                break;
            case cli::OptId::CompositorTrace:
                compositor_trace_path = v[0];
                break;
            case cli::OptId::CompositorTraceFrame:
                if (!int_arg(arg, opt, v[0], 0, INT_MAX, compositor_trace_frame)) return 1;
                compositor_trace_frame_set = true;
                break;
            case cli::OptId::Profile:
                profile_enabled = true;
                break;
            case cli::OptId::ProfileOutput:
                profile_output_path = v[0];
                profile_output_set = true;
                break;
            case cli::OptId::Rtc:
                rtc_fixed_arg = v[0];
                if (!parse_rtc_datetime(rtc_fixed_arg, rtc_fixed_tm)) {
                    startup_report::report("Invalid --rtc value: '%s' (expected \"YYYY-MM-DD HH:MM:SS\" "
                            "or YYYY-MM-DDTHH:MM:SS)\n",
                            rtc_fixed_arg.c_str());
                    return 1;
                }
                break;
            case cli::OptId::Set: {
                config_keys::Assignment a;
                std::string why;
                if (!config_keys::parse_assignment(v[0], a, why)) {
                    startup_report::report("--set: %s\n", why.c_str());
                    return 1;
                }
                const config_keys::Key& info = config_keys::info(a.id);
                const std::string key = std::string(info.section) + "." +
                    (a.id == config_keys::KeyId::DebuggerKey ? a.family_name : std::string(info.name));
#ifdef __EMSCRIPTEN__
                if (const char* why = config_keys::browser_refusal(info)) {
                    startup_report::report("--set %s: %s\n", key.c_str(), why);
                    return 1;
                }
#endif
                note_given(a.id, "--set " + key);
                apply_assignment(a);
                break;
            }
            case cli::OptId::CpuSpeed: {
                int index = 0;
                if (!cli::parse_cpu_speed_mhz(v[0], index)) {
                    startup_report::report("--cpu-speed: MHZ must be 3.5, 7, 14 or 28, not \"%s\".\n", v[0]);
                    return 1;
                }
                cpu_speed_opt = index;
                break;
            }
            case cli::OptId::Scale: {
                int n = 0;
                if (!int_arg(arg, opt, v[0], 1, 3, n)) return 1;
                qt_assignments.push_back({ config_keys::KeyId::StartupWindowScale, {}, std::to_string(n) });
                note_given(config_keys::KeyId::StartupWindowScale, arg);
                break;
            }
            case cli::OptId::Crt: {
                cli::CrtEffect e;
                if (!cli::parse_crt_effect(v[0], e)) {
                    startup_report::report("--crt: EFFECT must be off, scanlines, soft, tv or pc, not \"%s\".\n", v[0]);
                    return 1;
                }
#ifdef ENABLE_QT_UI
                if (e.needs_shader && !EmulatorWidget::crt_shader_built_in()) {
                    startup_report::report("--crt: \"%s\" needs the GPU shader, which this build does not have "
                                    "(off and scanlines are available).\n", v[0]);
                    return 1;
                }
#endif
                config_keys::append_crt_effect(qt_assignments, e.filter, e.shader, e.style);
                note_given(config_keys::KeyId::StartupCrtFilter, arg);
                break;
            }
            case cli::OptId::Help:
                print_usage(argv[0]);
                return 0;
            case cli::OptId::Version:
                fprintf(stdout, "jnext %s\n", JNEXT_VERSION_STRING);
                return 0;
            }
        } else if (!opt && !arg.empty() && arg[0] != '-') {
            // A bare argument is the program to load, so `jnext game.tap` works
            // like `jnext --load game.tap`. Anything starting with '-' is still an
            // unknown option, not a filename — a mistyped flag must not be
            // silently swallowed as a file.
            if (!positional_file.empty()) {
                startup_report::report("Only one file may be given ('%s' and '%s').\n"
                        "Run '%s --help' for a list of available options.\n",
                        positional_file.c_str(), arg.c_str(), argv[0]);
                return 1;
            }
            positional_file = arg;
        } else {
            startup_report::report("Unknown option: %s\nRun '%s --help' for a list of available options.\n", arg.c_str(), argv[0]);
            return 1;
        }
    }

    // GH #517: --remote-target opens the debugger window on another jnext. The action cannot
    // happen with a second target choice for the same window, nor without that window: refused
    // here, before anything connects.
    if (remote_target_start) {
        if (debugger_start) {
            startup_report::report("--remote-target: cannot be combined with --debugger or --break-at "
                "(both choose what the debugger window opens on, one target per window); give one.\n");
            return 1;
        }
#if !(defined(ENABLE_QT_UI) && defined(ENABLE_DEBUGGER))
        constexpr bool qt_debugger_build = false;
#else
        const bool qt_debugger_build = true;
#endif
        if (headless || !qt_debugger_build) {
            startup_report::report("--remote-target: needs the debugger window of the Qt build; not started.\n");
            return 1;
        }
    }

    // Packaging Task 67 follow-up: warn once, in every mode (headless
    // included), when ffmpeg is not on PATH — --record / File > Record
    // MPEG4 Video will not work without it. A PATH lookup, no process (GH #446),
    // done once the command line has parsed (so --help exits first) and
    // cached: the File > Record menu greying reuses the answer.
    if (!VideoRecorder::ffmpeg_available()) {
        Log::emulator()->warn("ffmpeg not found in PATH; MPEG4 video recording will be unavailable.");
    }

    // A bare filename is shorthand for --load. Giving both is ambiguous — say so
    // rather than silently picking one.
    if (!positional_file.empty()) {
        if (!load_file.empty()) {
            startup_report::report("--load %s and the file argument %s cannot be combined; give only one.\n",
                    load_file.c_str(), positional_file.c_str());
            return 1;
        }
        load_file = positional_file;
    }
#ifdef JNEXT_BROWSER
    // GH #541: a .zip is checked after its extraction, below (a NEX archive is accepted).
    if (!load_file.empty() && !program_archive::is_archive_path(load_file)) {
        if (const char* why = browser_page::program_refusal(load_file)) {
            startup_report::report("--load %s: %s\n", load_file.c_str(), why);
            return 1;
        }
    }
#endif

    // A NextBASIC program is started by NextZXOS, never by JNEXT's loaders: say
    // so, and what works, before the machine starts (a browser page refused it above).
    if (!load_file.empty() && program_archive::is_nextbasic_ext(load_file)) {
        startup_report::report("--load: %s.\n", program_archive::nextbasic_refusal(
                                   load_file.substr(load_file.find_last_of("/\\") + 1)).c_str());
        return 1;
    }

    // GH #392 - a program inside a .zip archive: extract the one program to a
    // file of its own extension, and carry on with that path, so every check
    // below (RZX rules, warm start, the pending-load dispatch) sees an ordinary
    // file. Several programs, none, or an unreadable archive refuse with exit 1.
#ifdef ENABLE_QT_UI
    const std::string load_file_given = load_file;   // GH #406: File > Recent Files names the archive
#endif
    if (!load_file.empty() && program_archive::is_archive_path(load_file)) {
        std::string extracted, member, why;
#ifdef JNEXT_BROWSER
        // A browser page accepts only an archive whose program is a NEX; any other
        // (none, several, a TAP, unreadable) is refused with the usual page text.
        {
            program_archive::ProgramArchive archive;
            std::string chosen, ignored;
            if (!archive.open(load_file, ignored) || !archive.choose(chosen, ignored) ||
                !browser_page::archive_program_allowed(chosen)) {
                startup_report::report("--load %s: %s\n", load_file.c_str(),
                        browser_page::program_refusal(load_file));
                return 1;
            }
        }
#endif
        std::string notice;
        if (!program_archive::extract_single_program(load_file, extracted, why, &member, &notice)) {
            startup_report::report("--load %s: %s.\n", load_file.c_str(), why.c_str());
            return 1;
        }
        Log::emulator()->info("--load {}: loading {} from the archive", load_file,
                              program_archive::display_name(member));
        if (!notice.empty()) Log::emulator()->warn("--load {}: {}", load_file, notice);
        load_file = extracted;
    }

    // --no-sdcard: a NEX that never touches NextZXOS runs on the synthetic
    // machine with no card at all (no ROMs, no warm start); its files come from
    // the esxDOS stand-in. Anything that needs a card, or a ROM to run, is
    // refused rather than silently ignored.
    if (no_sdcard) {
        const char* card_opt = (sdcard_cli_given || !sd_card_image.empty()) ? "--sdcard"   // also its --set spelling
                             : sdcard_download_confirm         ? "--sdcard-download-confirm"
                             : sdcard_download_force           ? "--sdcard-download-force"
                             : !sdcard_upgrade_arg.empty()     ? "--sdcard-upgrade"
                             : sdcard_readonly                 ? "--sdcard-readonly"
                             : sdcard_file_add_count > 0       ? "--sdcard-file-add"
                             : sdcard_extract_count > 0        ? "--sdcard-file-extract"
                             : sdcard_flatten_count > 0        ? "--sdcard-writes-flatten"
                             : sdcard_export_count > 0         ? "--sdcard-export-changes"
                             : sdcard_import_count > 0         ? "--sdcard-import-changes"
                             : sdcard_file_dest_count > 0      ? "--sdcard-file-dest"
                             : sdcard_file_force               ? "--sdcard-file-force"
                             : sdcard_sha256_given             ? "--sdcard-sha256"
                             : !sdcard_writes_file.empty()     ? "--sdcard-writes"
                             : sdcard_writes_reset             ? "--sdcard-writes-reset"
                             : !sd_card2_image.empty()         ? "--sdcard2"
                             : sdcard2_readonly                ? "--sdcard2-readonly"
                             : !sdcard2_writes_file.empty()    ? "--sdcard2-writes"
                             : sdcard2_writes_reset            ? "--sdcard2-writes-reset"
                             : warm_start_regenerate           ? "--warm-start-regenerate"
                             : !delayed_sd_inserts.empty()     ? (delayed_sd_inserts.front().slot == 1
                                                                  ? "--delayed-sdcard2-insert-frames"
                                                                  : "--delayed-sdcard-insert-frames")
                                                               : nullptr;
        if (card_opt) {
            startup_report::report("--no-sdcard cannot be combined with %s: there is no SD card.\n", card_opt);
            return 1;
        }
        // The NMI buttons page in the Multiface or DivMMC ROM, which come from the card.
        if (!delayed_nmis.empty()) {
            startup_report::report("--no-sdcard cannot be combined with --delayed-nmi: there is no ROM to "
                            "service an NMI.\n");
            return 1;
        }
        if (machine_type != MachineType::ZXN_ISSUE2) {
            startup_report::report("--no-sdcard needs the Next: the other machines run from ROMs on the SD card.\n");
            return 1;
        }
        std::string ext;
        if (auto dot = load_file.rfind('.'); dot != std::string::npos) {
            ext = load_file.substr(dot);
            for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        if (load_file.empty() || ext != ".nex") {
            startup_report::report("--no-sdcard needs --load of a .nex (directly, or in a .zip): with no SD card "
                            "there are no ROMs to run anything else.\n");
            return 1;
        }
        // With no card nothing but the stand-in can answer a file call, so it
        // serves the NEX's own directory unless --esxdos-stub-root names one.
        esxdos_stub = true;
    }

    // RZX combinations that cannot do what they say. Each used to be accepted
    // and to do something else without a word: the second RZX silently won,
    // the loaded program was wiped by the recording's own snapshot, and a
    // recording made during playback held no input at all.
    {
        std::string load_ext;
        if (auto dot = load_file.rfind('.'); dot != std::string::npos) {
            load_ext = load_file.substr(dot);
            for (auto& c : load_ext)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        const bool load_is_rzx = (load_ext == ".rzx");   // --load x.rzx plays it
        const bool plays       = load_is_rzx || !rzx_play_file.empty();
        if (load_is_rzx && !rzx_play_file.empty()) {
            startup_report::report("--load %s and --rzx-play %s: only one RZX recording can play.\n",
                    load_file.c_str(), rzx_play_file.c_str());
            return 1;
        }
        if (plays && !rzx_record_file.empty()) {
            startup_report::report("--rzx-record cannot record during RZX playback: every IN is answered "
                    "from the file being played, so the recording would hold no input.\n");
            return 1;
        }
        if (plays && ((!load_file.empty() && !load_is_rzx) || !inject_file.empty())) {
            startup_report::report("RZX playback cannot be combined with %s: the recording replaces the "
                    "machine with its own snapshot.\n",
                    !inject_file.empty() ? "--inject" : "--load");
            return 1;
        }
        if ((plays || !rzx_record_file.empty()) && !tape_save_file.empty()) {
            startup_report::report("--tape-save cannot be combined with RZX recording or playback: its SAVE "
                    "trap skips the ROM routine, which a recording cannot replay.\n");
            return 1;
        }
    }

    // GH #31 review — a --esxdos-stub-root that cannot be served is FATAL, not
    // a warning. Parsing the flag also sets esxdos_stub, so carrying on would
    // quietly serve the single in-memory file instead: a typo in a CI script
    // would go green with the feature silently off, which is the failure mode
    // --rzx-record's start-up check above exists to prevent.
    if (!esxdos_stub_root.empty()) {
        std::string why;
        if (!EsxdosHostFs::validate_root(esxdos_stub_root, why)) {
            startup_report::report("--esxdos-stub-root: %s\n", why.c_str());
            return 1;
        }
    }

    // GH #234 — the warm start itself is no longer a flag, but the REGENERATE
    // lever still only reaches the NEX load path, so a run that cannot get
    // there has nothing to regenerate. Saying so is not pedantry: a user who
    // types it expects a fresh recording, and getting no recording with no
    // word said is the failure mode the #138 enumeration was about. A warning
    // rather than an error, because the rest of the command line is perfectly
    // runnable. (The machine-type and no-SD cases are reported by the
    // emulator itself, which is where the machine is known.)
    if (warm_start_regenerate) {
        std::string ws_ext;
        if (auto dot = load_file.rfind('.'); dot != std::string::npos) {
            ws_ext = load_file.substr(dot);
            for (auto& c : ws_ext)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        // GH #643 - an instant boot regenerates its own recording; a saved Preference that turns
        // it on is not known here, so the warning is for a run with neither it nor a program.
        if (load_file.empty() && !instant_boot) {
            startup_report::report("--warm-start-regenerate has nothing to regenerate without "
                            "--load, unless instant boot is on (--instant-boot, or the Preference): a run with "
                            "no program boots the firmware anyway.\n");
        } else if (!load_file.empty() && ws_ext != ".nex") {
            startup_report::report("--warm-start-regenerate applies to .nex files only; '%s' "
                            "loads as it always has.\n", load_file.c_str());
        }
    }

    // --delayed-screenshot-layers only means anything with a screenshot to
    // apply it to. Say so instead of quietly doing nothing.
    if (screenshot_layers_set && screenshot_file.empty()) {
        startup_report::report("--delayed-screenshot-layers requires --delayed-screenshot FILE.\n");
        return 1;
    }
    // ...and nothing to apply it to is also what a `.SCR` target is: a .SCR
    // is a dump of the ULA layer's own memory, so there is no compositor pass
    // for a layer mask to change (GH #18). Refused rather than ignored, for
    // the same reason as the check above.
    if (screenshot_layers_set
        && screenshot_format_for_path(screenshot_file) == ScreenshotFormat::Scr) {
        startup_report::report("--delayed-screenshot-layers cannot be used with a .scr screenshot: "
                "a .SCR records the ULA screen memory, not the composited layers.\n");
        return 1;
    }
    // The same for every other option that only qualifies another one (#138's
    // enumeration found these accepted and doing nothing, in every frontend).
    {
        struct Needs { bool given; const char* option; bool base; const char* needs; };
        const Needs needs[] = {
            { screenshot_delay_set,         "--delayed-screenshot-time",   !screenshot_file.empty(),
              "--delayed-screenshot FILE" },
            { screenshot_delay_frames >= 0, "--delayed-screenshot-frames", !screenshot_file.empty(),
              "--delayed-screenshot FILE" },
            { snapshot_delay_frames_set,    "--delayed-snapshot-frames",   !snapshot_file.empty(),
              "--delayed-snapshot FILE" },
            { inject_org_set,               "--inject-org",                !inject_file.empty(),
              "--inject FILE" },
            { inject_pc_set,                "--inject-pc",                 !inject_file.empty(),
              "--inject FILE" },
            { inject_delay_set,             "--inject-delay",              !inject_file.empty(),
              "--inject FILE" },
            { compositor_trace_frame_set,   "--compositor-trace-frame",    !compositor_trace_path.empty(),
              "--compositor-trace FILE" },
            { profile_output_set,           "--profile-output",            profile_enabled,
              "--profile" },
            { magic_port_mode_set,          "--magic-port-mode",           magic_port_enabled,
              "--magic-port PORT" },
            { !magic_script_port_file.empty(), "--magic-script-port-file", magic_script_port_enabled,
              "--magic-script-port PORT" },
            { magic_script_port_file_append, "--magic-script-port-file-append", !magic_script_port_file.empty(),
              "--magic-script-port-file FILE" },
            { pok_trainers_count > 0,       "--pok-trainers",              pok_frames_count > 0,
              "--delayed-pok-frames N FILE" },
            { pok_frames_count > 0,         "--delayed-pok-frames",        pok_trainers_count > 0,
              "--pok-trainers LIST" },
        };
        for (const Needs& n : needs) {
            if (n.given && !n.base) {
                startup_report::report("%s requires %s.\n", n.option, n.needs);
                return 1;
            }
        }
        if (magic_script_port_enabled && magic_port_enabled &&
            magic_script_port_address == magic_port_address) {
            startup_report::report("--magic-script-port and --magic-port cannot share port 0x%04X.\n",
                                   magic_port_address);
            return 1;
        }
    }
    // GH #381 (owner Q1) - a POK trainer file from the command line. The pair is
    // given once; the file and the list are read NOW, so that a typo in a CI script
    // fails at once and not after the run has gone on to its end. The Qt window
    // has Machine > POK Trainers..., so it refuses both.
    std::optional<jnext::pok::CliRequest> pok_request;
    if (pok_frames_count > 0) {
        if (pok_frames_count > 1 || pok_trainers_count > 1) {
            startup_report::report("--delayed-pok-frames and --pok-trainers can each be given once: "
                            "one POK file per run.\n");
            return 1;
        }
#ifdef ENABLE_QT_UI
        if (!headless) {
            startup_report::report("--delayed-pok-frames is not available in the Qt window: use Machine > "
                            "POK Trainers... (it works with --headless, and in the SDL-only build).\n");
            return 1;
        }
#endif
        std::vector<jnext::pok::Pick> picks;
        std::string pok_err;
        if (!jnext::pok::parse_picks(pok_trainers_text, picks, pok_err)) {
            startup_report::report("--pok-trainers: %s\n", pok_err.c_str());
            return 1;
        }
        jnext::pok::CliRequest request;
        pok_err = jnext::pok::make_cli_request(pok_file, picks, request);
        if (!pok_err.empty()) {
            startup_report::report("--delayed-pok-frames: %s\n", pok_err.c_str());
            return 1;
        }
        pok_request = std::move(request);
    }
    // GH #269 / #292 — how --sdcard-file-add, -dest and -force combine: one
    // source per run, dest optional, either order (see file_add_usage_error).
    {
        const std::string usage = sdcard::file_add_usage_error(
            sdcard_file_add_count, sdcard_file_dest_count,
            sdcard_file_dest.empty(), sdcard_file_force);
        if (!usage.empty()) {
            startup_report::report("%s\n", usage.c_str());
            return 1;
        }
    }
    // GH #568 - the SD card commands (file-add, file-extract, writes-flatten, export-changes, import-changes)
    // act on ONE card. Card 1 is named by --sdcard (or --sdcard1, or --set paths.sd_card_path) and card 2 by
    // --sdcard2 (or --set paths.sd_card2_path), on the command line: saved Preferences never redirect a
    // command. Naming both is refused; naming neither means card 1, as before. A command on card 2 never
    // resolves, provisions, locks or mounts card 1, and a command on card 1 never mounts or locks card 2.
    // The card-2 command is then run as the one-card command it is: the second card's image, writes file,
    // reset and read-only flag stand in for the first card's below, and the card-1-only options are refused.
    int verb_slot = 0;
    const bool sd_verb = sdcard_file_add_count > 0 || sdcard_extract_count > 0 || sdcard_flatten_count > 0 ||
                         sdcard_export_count > 0 || sdcard_import_count > 0;
    if (sd_verb) {
        const char* verb = sdcard_file_add_count > 0   ? "--sdcard-file-add"
                         : sdcard_extract_count > 0    ? "--sdcard-file-extract"
                         : sdcard_flatten_count > 0    ? "--sdcard-writes-flatten"
                         : sdcard_export_count > 0     ? "--sdcard-export-changes"
                                                       : "--sdcard-import-changes";
        if (!sd_card_image.empty() && !sd_card2_image.empty()) {
            startup_report::report("%s acts on one SD card: give --sdcard (or --sdcard1) or --sdcard2, not both.\n", verb);
            return 1;
        }
        if (!sd_card2_image.empty()) {
            const char* first_only = sdcard_readonly                 ? "--sdcard-readonly"
                                   : !sdcard_writes_file.empty()     ? "--sdcard-writes"
                                   : sdcard_writes_reset             ? "--sdcard-writes-reset"
                                   : sdcard_sha256_given             ? "--sdcard-sha256"
                                   : sdcard_download_confirm         ? "--sdcard-download-confirm"
                                   : sdcard_download_force           ? "--sdcard-download-force"
                                   : !sdcard_upgrade_arg.empty()     ? "--sdcard-upgrade"
                                                                     : nullptr;
            if (first_only) {
                startup_report::report("%s is a first-card option; this command acts on the second card (--sdcard2)\n", first_only);
                return 1;
            }
            if (sdcard2_readonly && (sdcard_file_add_count > 0 || sdcard_import_count > 0)) {
                startup_report::report("%s cannot be combined with --sdcard2-readonly: it exists to write the card.\n", verb);
                return 1;
            }
            verb_slot = 1;
            sd_card_image = sd_card2_image;
            sdcard_writes_file = sdcard2_writes_file;
            sdcard_writes_reset = sdcard2_writes_reset;
            sdcard_readonly = sdcard2_readonly;
            sdcard_cli_given = true;
            sd_card2_image.clear();
            sdcard2_writes_file.clear();
            sdcard2_writes_reset = false;
            sdcard2_readonly = false;
        }
    }
    const char* const verb_writes_flag = verb_slot == 1 ? "--sdcard2-writes" : "--sdcard-writes";

    // GH #269 — --sdcard-file-add is a copy-and-exit mode, so anything that
    // says "and then run this" contradicts it, and --sdcard-readonly says
    // "never write the image" to a mode whose whole job is writing it. Both
    // used to be the #138 failure shape: accepted, and one of them silently
    // ignored. --sdcard-writes is NOT refused: the copy then goes into the
    // writes file and the image is left alone (GH #507).
    if (sdcard_file_add_count > 0) {
        if (sdcard_readonly) {
            startup_report::report("--sdcard-file-add cannot be combined with --sdcard-readonly: "
                    "it exists to write the image.\n");
            return 1;
        }
        // The closed set is "the program to run": --load, the bare file name
        // (already folded into load_file above) and --inject. Every OTHER flag
        // is inert here simply because no machine starts, and enumerating
        // those would be a list with no end; these three are the ones a user
        // can reasonably expect to mean "copy this, then run it".
        const char* runs = !load_file.empty()   ? "--load (or a bare file name)"
                         : !inject_file.empty() ? "--inject"
                                                : nullptr;
        if (runs) {
            startup_report::report("--sdcard-file-add cannot be combined with %s: it copies the file "
                    "onto the card and exits without starting emulation.\n", runs);
            return 1;
        }
    }
    // GH #557 - --sdcard-file-extract is a terminal command too: once, with a path, alone, and never with
    // "and then run this". --sdcard-readonly is fine: it never writes the card.
    if (sdcard_extract_count > 0) {
        const char* usage = nullptr;
        if (sdcard_extract_count > 1)
            usage = "--sdcard-file-extract may be given once.";
        else if (sdcard_extract_path.empty())
            usage = "--sdcard-file-extract needs a non-empty card path.";
        else if (sdcard_file_add_count > 0 || sdcard_flatten_count > 0 || sdcard_export_count > 0 ||
                 sdcard_import_count > 0 || sdcard_go_back_count > 0 || sdcard_delete_backup_count > 0)
            usage = "--sdcard-file-extract is a separate command from the other SD card commands: give one per run.";
        else if (!load_file.empty() || !inject_file.empty())
            usage = "--sdcard-file-extract cannot be combined with --load or --inject: it runs without starting emulation.";
        if (usage) {
            startup_report::report("%s\n", usage);
            return 1;
        }
        headless = true;
    }
    // GH #555 - the rescue verbs (flatten, export, import) are terminal commands too: one per run,
    // each with what it needs, none combined with "and then run this".
    {
        const int verbs = (sdcard_file_add_count > 0) + (sdcard_flatten_count > 0) +
                          (sdcard_export_count > 0) + (sdcard_import_count > 0);
        const int repeats = sdcard_flatten_count > 1 || sdcard_export_count > 1 ||
                            sdcard_import_count > 1 || sdcard_export_base_count > 1;
        const char* usage = nullptr;
        std::string usage_text;
        if (repeats) usage = "--sdcard-writes-flatten, --sdcard-export-changes, --sdcard-export-base and --sdcard-import-changes may each be given once.";
        else if (verbs > 1) usage = "--sdcard-file-add, --sdcard-writes-flatten, --sdcard-export-changes and --sdcard-import-changes are separate commands: give one per run.";
        else if (sdcard_export_base_count > 0 && sdcard_export_count == 0) usage = "--sdcard-export-base requires --sdcard-export-changes DIR.";
        else if (sdcard_flatten_count > 0 && sdcard_writes_file.empty()) {
            usage_text = std::string("--sdcard-writes-flatten requires ") + verb_writes_flag + " FILE.";
            usage = usage_text.c_str();
        }
        else if ((sdcard_flatten_count > 0 && sdcard_writes_flatten.empty()) ||
                 (sdcard_export_count > 0 && sdcard_export_dir.empty()) ||
                 (sdcard_import_count > 0 && sdcard_import_dir.empty()) ||
                 (sdcard_export_base_count > 0 && sdcard_export_base.empty()))
            usage = "--sdcard-writes-flatten, --sdcard-export-changes, --sdcard-export-base and --sdcard-import-changes need a non-empty value.";
        else if (sdcard_import_count > 0 && sdcard_readonly)
            usage = "--sdcard-import-changes cannot be combined with --sdcard-readonly: it exists to write the card.";
        else if (verbs > 0 && sdcard_file_add_count == 0 && (!load_file.empty() || !inject_file.empty())) {
            usage_text = std::string(sdcard_flatten_count ? "--sdcard-writes-flatten" : sdcard_export_count ? "--sdcard-export-changes" : "--sdcard-import-changes") +
                         " cannot be combined with --load or --inject: it runs without starting emulation.";
            usage = usage_text.c_str();
        }
        if (usage) {
            startup_report::report("%s\n", usage);
            return 1;
        }
        // A terminal command starts no window: its SD provisioning is headless too (no dialogs, no
        // upgrade offer), as --sdcard-file-add's is by its own count.
        if (verbs > 0 && sdcard_file_add_count == 0) headless = true;
    }
    // GH #555 S6 - --sdcard-go-back and --sdcard-delete-backup act on the default location's backup:
    // terminal commands, one per run, never with an explicit card or another verb or a program.
    if (sdcard_go_back_count > 0 || sdcard_delete_backup_count > 0) {
        const char* verb = sdcard_go_back_count ? "--sdcard-go-back" : "--sdcard-delete-backup";
        const char* usage = nullptr;
        if (sdcard_go_back_count + sdcard_delete_backup_count > 1)
            usage = "--sdcard-go-back and --sdcard-delete-backup are separate commands: give one, once.";
        else if (sdcard_file_add_count > 0 || sdcard_flatten_count > 0 || sdcard_export_count > 0 ||
                 sdcard_import_count > 0)
            usage = "--sdcard-go-back and --sdcard-delete-backup cannot be combined with another SD card command.";
        else if (!load_file.empty() || !inject_file.empty())
            usage = "--sdcard-go-back and --sdcard-delete-backup cannot be combined with --load or --inject: they run without starting emulation.";
        if (usage) {
            startup_report::report("%s\n", usage);
            return 1;
        }
        if (sdcard_cli_given) {
            startup_report::report("%s cannot be used with --sdcard: it acts on the default SD card's backup.\n", verb);
            return 1;
        }
        headless = true;
    }
    // GH #640 - --sdcard-create FILE SIZE makes a new empty card and exits: once, alone, never with "and
    // then run this". It runs here, before any card is resolved, provisioned, locked or mounted, so it
    // touches no card of the user's: the only thing it writes is the new FILE, created exclusively.
    if (sdcard_create_count > 0) {
        const char* usage = nullptr;
        if (sdcard_create_count > 1)
            usage = "--sdcard-create may be given once.";
        else if (sdcard_file_add_count > 0 || sdcard_extract_count > 0 || sdcard_flatten_count > 0 ||
                 sdcard_export_count > 0 || sdcard_import_count > 0 || sdcard_go_back_count > 0 ||
                 sdcard_delete_backup_count > 0)
            usage = "--sdcard-create is a separate command from the other SD card commands: give one per run.";
        else if (!load_file.empty() || !inject_file.empty())
            usage = "--sdcard-create cannot be combined with --load or --inject: it runs without starting emulation.";
        if (usage) {
            startup_report::report("%s\n", usage);
            return 1;
        }
        uint64_t create_bytes = 0;
        std::string cerr_text;
        if (!sdcard::parse_card_size(sdcard_create_size, create_bytes, cerr_text)) {
            std::fprintf(stderr, "error: --sdcard-create: %s\n", cerr_text.c_str());   // terminal verb: no start-up box
            return static_cast<int>(sdcard::FileAddStatus::DestInvalid);
        }
        sdcard::CreatedCard created;
        const sdcard::FileAddStatus st = sdcard::create_card(sdcard_create_file, create_bytes, cerr_text, &created);
        if (st != sdcard::FileAddStatus::Ok) {
            std::fprintf(stderr, "error: --sdcard-create: %s\n", cerr_text.c_str());   // terminal verb: no start-up box
            return static_cast<int>(st);
        }
        std::fprintf(stdout, "Created '%s': %llu MiB, FAT32, %u clusters of %u bytes, empty\n",
                     sdcard_create_file.c_str(), static_cast<unsigned long long>(created.bytes >> 20),
                     created.clusters, created.cluster_bytes);
        return 0;
    }
    // Headless automation (each says so in --help): the windowed frontends
    // never read these, so there they were accepted and did nothing (#138).
    if (!headless) {
        const char* headless_only = !delayed_keys.empty()  ? "--delayed-keypress"
                                  : !delayed_nmis.empty()  ? "--delayed-nmi"
                                  : !delayed_sd_inserts.empty()
                                      ? (delayed_sd_inserts.front().slot == 1
                                             ? "--delayed-sdcard2-insert-frames"
                                             : "--delayed-sdcard-insert-frames")
                                  : !snapshot_file.empty() ? "--delayed-snapshot"
                                  : !script_keys.empty()   ? "--script-key"
                                  : nullptr;
        if (headless_only) {
            startup_report::report("%s requires --headless (it is a headless automation option).\n",
                    headless_only);
            return 1;
        }
    }

    if (!inject_pc_set) inject_pc = inject_org;

    // --benchmark is headless-only (Task 27 T1): the GUI frontends pace to
    // wall clock, so a "benchmark" there would measure the frame timer.
    if (benchmark_frames > 0 && !headless) {
        startup_report::report("--benchmark requires --headless.\n");
        return 1;
    }
    if (!benchmark_label.empty() && benchmark_frames <= 0) {
        startup_report::report("--benchmark-label requires --benchmark N.\n");
        return 1;
    }
    if (silent && !wav_record_file.empty()) {
        startup_report::report("--wav-record cannot be combined with --silent because --silent disables mixer synthesis.\n");
        return 1;
    }
    if (silent && !wav_record_stems_dir.empty()) {
        startup_report::report(
                "--wav-record-stems cannot be combined with --silent because --silent disables mixer synthesis.\n");
        return 1;
    }

    // GH #420 - a --set / --source-dir list goes to the session copy, like the other Qt keys.
    if (source_dirs_text)
        qt_assignments.push_back({ config_keys::KeyId::PathsSourceDirs, {}, *source_dirs_text });

    // --sdcard-sha256: 64 hex digits, and a claim about the --sdcard file the
    // CLI names (never a default image chosen later), so both are checked now.
    std::string sdcard_sha256_norm;
    if (sdcard_sha256_given) {
        std::array<uint8_t, 32> dg{};
        if (!warm_start::parse_sha256_hex(sdcard_sha256_arg, dg)) {
            startup_report::report("--sdcard-sha256: '%s' is not a SHA-256 (64 hex digits)\n",
                    sdcard_sha256_arg.c_str());
            return 1;
        }
        // All zeros is the cache header's "no digest": it would silently fall
        // back to a size-only key. No file has that SHA-256.
        if (dg == std::array<uint8_t, 32>{}) {
            startup_report::report("--sdcard-sha256: all zeros is not the SHA-256 of any file\n");
            return 1;
        }
        if (sd_card_image.empty()) {
            startup_report::report("--sdcard-sha256 needs --sdcard: it describes that file\n");
            return 1;
        }
        sdcard_sha256_norm = sdcard_sha256_arg;
        for (auto& c : sdcard_sha256_norm)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }

    // Task 66 (Configurability) — load saved GUI preferences once, early
    // enough to seed the SD-card resolution below. Only ever done for the
    // real (non-headless) Qt GUI path: HeadlessApp never runs through here
    // with headless==false, and the SDL-only build has no AppConfig at all.
    // CLI always wins: sd_card_path only fills in when --sdcard was NOT
    // given (sd_card_image still empty at this point). The regression suite
    // sets $JNEXT_CONFIG_DIR so this never reads a developer's real
    // ~/.jnext/jnext.conf during automated non-headless runs.
#ifdef ENABLE_QT_UI
    AppConfig gui_app_config;
    // GH #417 - the debugger keys of THIS run: the saved ones with the --set
    // entries over them. Kept apart from gui_app_config and from MainWindow's
    // own AppConfig, which only ever hold what is in the file.
    jnext::dbgkeys::Keymap session_debug_keys;
    bool                   session_debug_keys_given = false;
    if (!headless) {
        gui_app_config.load();
        // GH #417 - the Qt-only --set keys and --scale/--crt, then the CPU speed,
        // over the saved values. gui_app_config is this function's copy and is
        // never saved; MainWindow loads its own.
        merge_cli_assignments(gui_app_config.data(), qt_assignments);
        if (cpu_speed_opt) gui_app_config.data().cpu_speed = static_cast<CpuSpeed>(*cpu_speed_opt);
#ifdef ENABLE_DEBUGGER   // without the debugger there is nothing to bind: the warning above says so
        if (!debug_key_assignments.empty()) {
            session_debug_keys = gui_app_config.data().debug_keys;
            std::string why;
            if (!jnext::dbgkeys::apply_overrides(session_debug_keys, debug_key_assignments, why,
                                                 kQtCtrlIsCommand)) {
                startup_report::report("--set debugger_keys: %s\n", why.c_str());
                return 1;
            }
            session_debug_keys_given = true;
        }
#endif
        if (!no_sdcard && sd_card_image.empty() && !gui_app_config.data().sd_card_path.isEmpty()) {
            sd_card_image = gui_app_config.data().sd_card_path.toStdString();
        }
        // GH #505: the saved second-card path, when no --sdcard2 / --set gave one. A saved
        // path that no longer works is logged and leaves the slot empty (only an explicit
        // flag refuses to start); a card that equals the first one is not mounted twice.
        if (!no_sdcard && !sd_verb && sd_card2_image.empty() && !gui_app_config.data().sd_card2_path.isEmpty()) {
            const std::string saved = gui_app_config.data().sd_card2_path.toStdString();
            const std::string why = Emulator::sd_image_refusal(saved);
            if (!why.empty()) {
                Log::emulator()->error("Preferences: the second SD card image is not used: {}", why);
            } else {
                sd_card2_image = saved;
                sd_card2_from_prefs = true;
            }
        }
    }
#endif

    // --sdcard is mandatory at the CLI level: jnext is a ZX Spectrum Next
    // emulator and the SD-card image is the canonical source for all peripheral
    // ROMs (DivMMC, Multiface, NextZXOS) and machine ROMs (48K, 128K, +3) —
    // same as real Next hardware. Unit-test fixtures construct Emulator
    // directly with their own EmulatorConfig and may legitimately leave
    // sd_card_image empty for hermetic tests; that path remains intact (the
    // check lives only here in main.cpp, not in Emulator::init).
    // Resolve the SD-card image (Task 27). Precedence:
    //   1. explicit --sdcard FILE (unless --sdcard-download-force is set)
    //   2. the default location $HOME/.jnext/sdcard/jnext-sdcard.img (or the old cspect-next-1gb-fixed.img when only that exists)
    //   3. offer to download the canonical distribution image (kept pristine as
    //      cspect-next-1gb.img) and produce the patched jnext-sdcard.img
    // Unit-test fixtures construct Emulator directly and never reach this
    // path. When resolution ultimately fails, fall back to the historical
    // "--sdcard is required" error so behaviour is unchanged for scripts.
#ifdef _WIN32
    // Past this point the process is no longer a quick CLI command: SD-card
    // provisioning can sit in a confirm prompt or a download for minutes, and
    // everything after it is the app session. Disarm the GH #212 completion
    // signal here — every exit it exists for (--help, --version, unknown
    // option, argument validation) has already happened during parsing,
    // milliseconds ago (see win_console.h).
    win_console_note_app_running();
#endif
    // An explicit card (--sdcard, or the Preferences path) is never offered an upgrade: there is
    // nothing of jnext's to upgrade. The option is refused with --sdcard, where it would be
    // silently ignored; with the Preferences path it is ignored like the rest of the default flow.
    if (!sdcard_upgrade_arg.empty() && sdcard_cli_given) {
        startup_report::report("--sdcard-upgrade cannot be used with --sdcard: an explicit SD card image is "
                        "never offered an upgrade.\n");
        return 1;
    }
    // GH #555 S6 - go back to the previous card / delete the backup: the default location only, under
    // the card's lock, then exit. 0 done, 2 no backup, 3 failed (nothing changed), 4 the card is in use.
    if (sdcard_go_back_count > 0 || sdcard_delete_backup_count > 0) {
        const std::string sd_dir  = sdcard::default_sdcard_dir();
        const std::string sd_card = sdcard::default_sdcard_image_path();
        sdcard::sd_locks::set_enabled(true);
        std::string lock_why;
        // the lock is on the PATH, not on the file: mid-switch of another process the card is absent for a moment
        if (!sdcard::sd_locks::hold(0, sd_card, "", lock_why)) {
            Log::emulator()->error("SD card refused: {}", lock_why);
            startup_report::report("error: %s\n", lock_why.c_str());
            return 4;
        }
        std::string berr;
        {
            std::string unote;
            if (!sdcard::upgrade::recover(sd_dir, unote, berr)) {
                startup_report::report("error: an interrupted upgrade could not be finished: %s\n", berr.c_str());
                return 3;
            }
        }
        if (!sdcard::backup::recover(sd_dir, berr)) {
            startup_report::report("error: an interrupted go-back could not be finished: %s\n", berr.c_str());
            return 3;
        }
        const sdcard::backup::Result br = sdcard_go_back_count > 0 ? sdcard::backup::go_back(sd_dir, berr)
                                                                    : sdcard::backup::delete_backup(sd_dir, berr);
        if (br == sdcard::backup::Result::NoBackup) {
            std::fprintf(stderr, "%s\n", berr.c_str());   // terminal verb: no start-up box
            return 2;
        }
        if (br == sdcard::backup::Result::Failed) {
            std::fprintf(stderr, "error: %s\n", berr.c_str());   // terminal verb: no start-up box
            return 3;
        }
        if (sdcard_go_back_count > 0)
            std::fprintf(stdout, "Went back to the previous SD card; the card that was in use is the backup now\n");
        else
            std::fprintf(stdout, "Deleted the previous SD card backup\n");
        return 0;
    }
    // GH #568 - a card another jnext holds, for --sdcard-file-add: ask that jnext to take the copy through its ZRCP
    // server. Only a refusal "held by another process" (the LockHolder says so) is forwarded, and only before
    // anything touches the writes file (every site precedes bind_card_writes, so this process never binds, compacts
    // or resets the holder's writes file). Returns true with the exit status in `rc` when it handled the refusal.
    auto forward_file_add = [&](const sdcard::LockHolder& holder, const std::string& why, const std::string& image,
                                int& rc) -> bool {
#ifdef __EMSCRIPTEN__
        (void)holder; (void)why; (void)image; (void)rc;
        return false;
#else
        if (sdcard_file_add_count == 0 || (holder.pid <= 0 && !holder.has_endpoint)) return false;
        const std::string proc = holder.pid > 0 ? std::to_string(holder.pid) : std::string("?");
        const char* acts = sdcard_writes_reset                      ? (verb_slot == 1 ? "--sdcard2-writes-reset" : "--sdcard-writes-reset")
                         : sdcard_download_force                    ? "--sdcard-download-force"
                         : !sdcard_upgrade_arg.empty()              ? "--sdcard-upgrade"
                         : sdcard_sha256_given                      ? "--sdcard-sha256"
                                                                    : nullptr;
        if (acts) {
            startup_report::report("error: %s cannot be used for a copy through a running jnext (process %s): it acts on "
                                   "the card itself\n", acts, proc.c_str());
            rc = static_cast<int>(sdcard::FileAddStatus::ImageUnusable);
            return true;
        }
        namespace fs_ = std::filesystem;
        std::error_code aec;
        sdforward::ForwardRequest fr;
        fr.image = fs_::absolute(fs_::path(image), aec).string();   // absolute, never canonical: a link keeps its name
        fr.host = fs_::absolute(fs_::path(sdcard_file_add), aec).string();
        fr.slot = verb_slot;
        fr.force = sdcard_file_force;
        fr.writes_lock = why.rfind("the SD-writes file", 0) == 0;
        if (!sdcard_writes_file.empty()) {
            fr.writes_given = true;
            fr.writes = fs_::absolute(fs_::path(sdcard_writes_file), aec).string();
        }
        fr.card_path = sdcard_file_dest;
        if (fr.card_path.empty()) {
            std::string derr;
            if (!sdcard::default_dest_path(sdcard_file_add, fr.card_path, derr)) {   // the name as typed
                startup_report::report("error: --sdcard-file-add: %s\n", derr.c_str());
                rc = static_cast<int>(sdcard::FileAddStatus::DestInvalid);
                return true;
            }
        }
        std::string text;
        rc = sdforward::forward_file_add(holder, fr, text);
        if (rc == 0) std::fprintf(stdout, "%s\n", text.c_str());
        else         startup_report::report("%s\n", text.c_str());
        return true;
#endif
    };
    if (verb_slot == 1) {
        // The second card is validated with the rules a live change applies, as --sdcard2 always was.
        const std::string why = Emulator::sd_image_refusal(sd_card_image);
        if (!why.empty()) {
            startup_report::report("--sdcard2: %s\n", why.c_str());
            return 1;
        }
    }
    if (!no_sdcard) {
        sdcard::ProvisionOptions opts;
        opts.explicit_path   = sd_card_image;
        if (sdcard_upgrade_arg == "ask")        opts.upgrade_mode = sdcard::UpgradeMode::Ask;
        else if (sdcard_upgrade_arg == "yes")   opts.upgrade_mode = sdcard::UpgradeMode::Yes;
        else if (sdcard_upgrade_arg == "no")    opts.upgrade_mode = sdcard::UpgradeMode::No;
        else if (sdcard_upgrade_arg == "never") opts.upgrade_mode = sdcard::UpgradeMode::Never;
        else if (sdcard_upgrade_arg == "fresh") opts.upgrade_mode = sdcard::UpgradeMode::Fresh;
        if (!sdcard_writes_file.empty()) {
            std::error_code aec;
            opts.overlays.push_back(std::filesystem::absolute(sdcard_writes_file, aec).string());
        }
        opts.auto_confirm    = sdcard_download_confirm;
        opts.force_download  = sdcard_download_force;
        opts.download        = sdcard::default_http_download;
#ifdef __EMSCRIPTEN__
        // The browser cannot download an image and has no terminal to ask on
        // (a stdin read there is window.prompt()): decline without reading
        // stdin. A page supplies the card with --sdcard.
        opts.confirm  = [](const std::string&) {
            Log::emulator()->error("SD-card image: the WebAssembly build cannot download "
                                   "one; give --sdcard FILE (a web page provides it)");
            return false;
        };
        opts.progress = sdcard::make_cli_progress();
        opts.busy     = sdcard::cli_busy;
#else
#ifdef ENABLE_QT_UI
        // GUI helper owns a single temporary QApplication spanning both the
        // confirm prompt and the progress dialog (torn down when it leaves
        // this scope, before QtApp constructs its own QApplication).
        SdcardGuiProvisioner gui_prov;
        // GH #269 — --sdcard-file-add is a terminal command, not an app
        // session, so it provisions through the CLI prompts even in a Qt
        // build: popping a modal dialog out of `jnext --sdcard-file-add ...`
        // in a script would hang it with nothing to click.
        const bool sd_gui_dialogs = !headless && sdcard_file_add_count == 0;
        if (sd_gui_dialogs) {
            opts.confirm  = [&](const std::string& m) { return gui_prov.confirm(m); };
            opts.progress = [&](uint64_t d, uint64_t t) { return gui_prov.progress(d, t); };
            opts.busy     = [&](const std::string& p, const std::function<bool()>& w) {
                return gui_prov.busy(p, w);
            };
            opts.upgrade  = [&](const std::string& f, const std::string& t, const std::string& m, bool carries) {
                return gui_prov.offer_upgrade(f, t, m, carries);
            };
            opts.sleep    = [&](unsigned ms, const std::string& n) { gui_prov.retry_wait(ms, n); };
            opts.show_report = [&](const std::string& rep) { gui_prov.show_report(rep); };
            opts.notice   = [&](const std::string& m) { gui_prov.warn(m); };
        } else {
            opts.confirm  = sdcard::cli_confirm;
            opts.progress = sdcard::make_cli_progress();
            opts.busy     = sdcard::cli_busy;
        }
#else
        opts.confirm  = sdcard::cli_confirm;
        opts.progress = sdcard::make_cli_progress();
        opts.busy     = sdcard::cli_busy;
        // The SDL window frontend asks with a message box; --headless and the terminal
        // command --sdcard-file-add never ask (they log how to upgrade).
        if (!headless && sdcard_file_add_count == 0) {
            opts.upgrade = sdcard::sdl_offer_upgrade;
            opts.show_report = sdcard::sdl_show_report;
            opts.notice = sdcard::sdl_show_notice;
        }
#endif
#endif   // __EMSCRIPTEN__
        // GH #555 - the default location's card set is guarded by the card's lock from the first moment:
        // crash recovery, the offer and the upgrade (which moves the card and its overlays) all run under
        // it, so a card another jnext has open gets no offer and no upgrade, only the lock message.
        if (sd_card_image.empty()) {
            sdcard::sd_locks::set_enabled(true);
            std::string early_why;
            sdcard::LockHolder early_holder;
            if (!sdcard::sd_locks::hold(0, sdcard::default_sdcard_image_path(), sdcard_writes_file, early_why, &early_holder)) {
                if (int fwd_rc = 0; forward_file_add(early_holder, early_why, sdcard::default_sdcard_image_path(), fwd_rc)) return fwd_rc;
                Log::emulator()->error("SD card refused: {}", early_why);
                startup_report::report("error: %s\n", early_why.c_str());
                return (sdcard_file_add_count > 0 || sdcard_flatten_count > 0 || sdcard_export_count > 0 ||
                        sdcard_import_count > 0 || sdcard_extract_count > 0)
                    ? static_cast<int>(sdcard::FileAddStatus::ImageUnusable) : 1;
            }
        }
        sdcard::ProvisionResult res = sdcard::provision_sd_card(opts);
        if (res.status == sdcard::ProvisionStatus::Ok) {
            sd_card_image = res.path;
            if (!res.warning.empty()) {
                Log::emulator()->warn("SD-card image: {}", res.warning);
                startup_report::report("warning: %s\n", res.warning.c_str());
#ifdef ENABLE_QT_UI
                if (sd_gui_dialogs) gui_prov.warn(res.warning);
#endif
            }
        } else {
            bool logged = false;
#ifdef ENABLE_QT_UI
            // GH #358: a download that stalled or failed in the GUI used to make
            // the dialog vanish and jnext exit, the reason on stderr only, which
            // an icon-launched user never sees. Declining is the user's own
            // answer and needs no report.
            if (sd_gui_dialogs && res.status == sdcard::ProvisionStatus::Failed && !res.error.empty()) {
                Log::emulator()->error("SD-card image: {}", res.error);
                gui_prov.warn(res.refused ? "The SD card was not changed:\n\n" + res.error
                                          : "The SD-card image could not be installed:\n\n" + res.error +
                                            "\n\njnext cannot start without one.");
                logged = true;
            }
#endif
            // GH #385: every other frontend (headless, SDL, --sdcard-file-add) printed the
            // reason to stderr and nowhere else, so a run with --log-file kept no trace of it.
            if (!logged && res.status == sdcard::ProvisionStatus::Failed && !res.error.empty())
                Log::emulator()->error("SD-card image: {}", res.error);
            if (res.refused) {   // a refusal of what was asked, the card is there and untouched: the reason only
                startup_report::report("error: %s\n", res.error.c_str());
                return 1;
            }
            if (!res.error.empty())
                startup_report::report("error: SD-card image: %s\n", res.error.c_str());
            startup_report::report("error: no SD-card image available.\n"
                "jnext is a ZX Spectrum Next emulator and the SD card image is the canonical\n"
                "source for all peripheral ROMs (DivMMC, Multiface, NextZXOS) and machine\n"
                "ROMs (48K, 128K, +3) - same as real hardware. Provide one with --sdcard FILE,\n"
                "or accept the download prompt to install it at ~/.jnext/sdcard/jnext-sdcard.img.\n"
                "Use --sdcard-download-confirm to confirm download without asking.\n");
            return 1;
        }
    }

    // A ZIP archive is not an SD card. The firmware would read garbage and the
    // ROM extractor would fail without saying why. The browser build is given
    // the page's download as a zip and extracts its single .img or .mmc (the zip's
    // SHA-256 stands for its member); every other build refuses.
    if (program_archive::is_archive_path(sd_card_image)) {
#ifdef __EMSCRIPTEN__
        std::string extracted, member, why;
        if (!program_archive::extract_single_sd_image(sd_card_image, extracted, why, &member)) {
            startup_report::report("--sdcard %s: %s.\n", sd_card_image.c_str(), why.c_str());
            return 1;
        }
        Log::emulator()->info("SD card image: using {} from {}",
                              program_archive::display_name(member), sd_card_image);
        std::error_code rm_ec;
        std::filesystem::remove(sd_card_image, rm_ec);   // the page keeps the original
        sd_card_image = extracted;
        g_extracted_sd_card = extracted;
#else
        startup_report::report("--sdcard %s: is a ZIP archive, not an SD card image; unzip it first\n",
                sd_card_image.c_str());
        return 1;
#endif
    }

    // GH #555 - one jnext per card image: the image (and its --sdcard-writes FILE) is locked for
    // the life of the process, before anything reads or writes it. --sdcard-file-add writes the
    // image, so a locked one is its "image unusable" (exit 5).
    sdcard::sd_locks::set_enabled(true);
    {
        std::string lock_why;
        sdcard::LockHolder lock_holder;
        if (!sd_card_image.empty() &&
            !sdcard::sd_locks::hold(0, sd_card_image, sdcard_writes_file, lock_why, &lock_holder)) {
            if (int fwd_rc = 0; forward_file_add(lock_holder, lock_why, sd_card_image, fwd_rc)) return fwd_rc;
            Log::emulator()->error("SD card refused: {}", lock_why);
            startup_report::report("error: %s\n", lock_why.c_str());
            return (sdcard_file_add_count > 0 || sdcard_flatten_count > 0 || sdcard_export_count > 0 ||
                    sdcard_import_count > 0 || sdcard_extract_count > 0)
                ? static_cast<int>(sdcard::FileAddStatus::ImageUnusable) : 1;
        }
    }

    // --sdcard-writes: the guest's writes go to FILE and the image is never
    // written. Bound here, after resolution and after a browser zip has been
    // extracted, so it is the card that will be mounted; FILE records that
    // card's identity: the --sdcard-sha256 digest when given, else size + mtime.
    if (!bind_card_writes(verb_writes_flag, verb_slot == 1 ? "second SD card" : "SD card", sd_card_image,
                          sdcard_writes_file, sdcard_writes_reset, sdcard_readonly, sdcard_sha256_norm))
        return 1;

    // GH #505 - the second card. Validated with the same rules a live change
    // applies, and refused (never silently dropped) when it cannot be mounted.
    if (sd_card2_image.empty()) {
        const char* needs = sdcard2_readonly            ? "--sdcard2-readonly"
                          : !sdcard2_writes_file.empty() ? "--sdcard2-writes"
                          : sdcard2_writes_reset         ? "--sdcard2-writes-reset"
                                                         : nullptr;
        if (needs) {
            startup_report::report("%s needs --sdcard2 FILE\n", needs);
            return 1;
        }
    } else {
        const std::string why = Emulator::sd_image_refusal(sd_card2_image);
        if (!why.empty()) {
            startup_report::report("--sdcard2: %s\n", why.c_str());
            return 1;
        }
        if (sd_card2_from_prefs && sdcard::same_image_file(sd_card2_image, sd_card_image)) {
            Log::emulator()->error("Preferences: the second SD card image is the first card's "
                                   "image; the second slot stays empty");
            sd_card2_image.clear();
        } else if (sdcard::same_image_file(sd_card2_image, sd_card_image)) {
            startup_report::report("--sdcard2 %s: is the first SD card's image; the two slots "
                            "need two different images\n", sd_card2_image.c_str());
            return 1;
        }
        if (!sd_card2_image.empty()) {
            std::string lock_why;
            if (!sdcard::sd_locks::hold(1, sd_card2_image, sdcard2_writes_file, lock_why)) {
                Log::emulator()->error("second SD card refused: {}", lock_why);
                startup_report::report("error: %s\n", lock_why.c_str());
                return 1;
            }
        }
        if (!sd_card2_image.empty() &&
            !bind_card_writes("--sdcard2-writes", "second SD card", sd_card2_image,
                              sdcard2_writes_file, sdcard2_writes_reset, sdcard2_readonly, ""))
            return 1;
    }

    // ---------------------------------------------------------------------
    // GH #269 — --sdcard-file-add: copy a host file onto the card and EXIT.
    //
    // Placed here, after resolution, so it operates on exactly the image a
    // normal run would boot: --sdcard FILE when given, else the default
    // ~/.jnext/sdcard/jnext-sdcard.img (provisioning it first if it
    // is not there yet — a card is needed either way).
    // ---------------------------------------------------------------------
    if (sdcard_file_add_count > 0) {
        // A file or a directory (GH #292); no --sdcard-file-dest = the card
        // root under the source's own name.
        std::string add_err;
        sdcard::AddSummary summary;
        const sdcard::FileAddStatus st = sdcard::add_to_image(
            sd_card_image, sdcard_file_add, sdcard_file_dest,
            sdcard_file_force, add_err, &summary);
        if (st != sdcard::FileAddStatus::Ok) {
            startup_report::report("error: --sdcard-file-add: %s\n", add_err.c_str());
            return static_cast<int>(st);
        }
        // In journal mode the copy is in the writes file, not the image.
        std::fprintf(stdout, "%s\n",
                     sdcard::file_add_success_text(sdcard_file_add, sd_card_image, sdcard_writes_file,
                                                   summary).c_str());
        return 0;
    }

    // ---------------------------------------------------------------------
    // GH #557 - --sdcard-file-extract: the card's file or directory into the current directory. Reads the
    // card as a run with the same options would see it (image plus --sdcard-writes), writes neither.
    // ---------------------------------------------------------------------
    if (sdcard_extract_count > 0) {
        std::error_code cwd_ec;
        const std::string dest = std::filesystem::current_path(cwd_ec).string();
        sdcard::ExtractSummary sum;
        std::string xerr;
        const sdcard::FileAddStatus st = cwd_ec
            ? sdcard::FileAddStatus::DestInvalid
            : sdcard::extract_from_image(sd_card_image, sdcard_extract_path, dest, xerr, &sum);
        if (cwd_ec) xerr = "cannot find the current directory (" + cwd_ec.message() + ")";
        if (st != sdcard::FileAddStatus::Ok) {
            std::fprintf(stderr, "error: --sdcard-file-extract: %s\n", xerr.c_str());   // terminal verb: no start-up box
            return static_cast<int>(st);
        }
        const std::string via = sum.through_writes ? ", read through " + sdcard_writes_file : std::string();
        std::fprintf(stdout, "Extracted '%s' from %s to '%s' (%u file(s), %u director%s, %llu bytes)%s\n",
                     sum.card_path.c_str(), sd_card_image.c_str(), sum.host_path.c_str(), sum.files,
                     sum.dirs, sum.dirs == 1 ? "y" : "ies", static_cast<unsigned long long>(sum.bytes),
                     via.c_str());
        for (const std::string& n : sum.escaped)
            std::fprintf(stdout, "  written with an escaped name: %s\n", n.c_str());
        return 0;
    }

    // ---------------------------------------------------------------------
    // GH #555 - the rescue verbs. Like --sdcard-file-add they run on exactly the image a normal run
    // would boot, after the image lock, and exit; they share its exit statuses.
    // ---------------------------------------------------------------------
    if (sdcard_flatten_count > 0) {
        const auto journal = sd_write_journal::for_image(sd_card_image);
        std::string ferr;
        const sdcard::FileAddStatus st = journal
            ? sdcard::carry::flatten(sd_card_image, *journal, sdcard_writes_flatten, ferr)
            : sdcard::FileAddStatus::DestInvalid;
        if (!journal) ferr = "no writes file is bound to the SD image";
        if (st != sdcard::FileAddStatus::Ok) {
            std::fprintf(stderr, "error: --sdcard-writes-flatten: %s\n", ferr.c_str());   // terminal verb: no start-up box
            return static_cast<int>(st);
        }
        std::fprintf(stdout, "Wrote '%s': '%s' with the writes of '%s' laid over it\n",
                     sdcard_writes_flatten.c_str(), sd_card_image.c_str(), sdcard_writes_file.c_str());
        return 0;
    }
    if (sdcard_export_count > 0) {
        sdcard::carry::ExportRequest req;
        req.image = sd_card_image;
        req.journal = sd_write_journal::for_image(sd_card_image);
        req.base_image = sdcard_export_base;
        req.dir = sdcard_export_dir;
        req.is_default_card = sdcard::same_image_file(sd_card_image, sdcard::default_sdcard_image_path());
        sdcard::carry::ExportReport rep;
        std::string eerr;
        const sdcard::FileAddStatus st = sdcard::carry::export_changes(req, rep, eerr);
        if (st != sdcard::FileAddStatus::Ok) {
            std::fprintf(stderr, "error: --sdcard-export-changes: %s\n", eerr.c_str());   // terminal verb: no start-up box
            return static_cast<int>(st);
        }
        std::fprintf(stdout,
                     "Exported %u added and %u changed file(s) and %u director%s of '%s' to '%s' "
                     "(compared against: %s; %u removed file(s) listed, not exported)\n",
                     rep.added, rep.changed, rep.dirs, rep.dirs == 1 ? "y" : "ies",
                     sd_card_image.c_str(), sdcard_export_dir.c_str(), rep.base.c_str(), rep.removed);
        for (const std::string& n : rep.escaped)
            std::fprintf(stdout, "  written with an escaped name: %s\n", n.c_str());
        for (const std::string& n : rep.skipped)
            std::fprintf(stdout, "  not exported (a name jnext cannot address, a trailing space or dot): %s\n", n.c_str());
        return 0;
    }
    if (sdcard_import_count > 0) {
        sdcard::carry::ImportReport rep;
        std::string ierr;
        const sdcard::FileAddStatus st = sdcard::carry::import_changes(sd_card_image, sdcard_import_dir, rep, ierr);
        if (st != sdcard::FileAddStatus::Ok) {
            std::fprintf(stderr, "error: --sdcard-import-changes: %s\n", ierr.c_str());   // terminal verb: no start-up box
            return static_cast<int>(st);
        }
        const std::string kept = sdcard_writes_file.empty()
            ? std::string()
            : ", kept in " + sdcard_writes_file + " (the image is not written)";
        std::fprintf(stdout, "Imported %zu file(s) into %s (%zu new, %zu replaced, %u new director%s)%s\n",
                     rep.written.size() + rep.replaced.size(), sd_card_image.c_str(), rep.written.size(),
                     rep.replaced.size(), rep.dirs_created, rep.dirs_created == 1 ? "y" : "ies", kept.c_str());
        for (const std::string& p : rep.written)  std::fprintf(stdout, "  written  %s\n", p.c_str());
        for (const std::string& p : rep.replaced) std::fprintf(stdout, "  replaced %s\n", p.c_str());
        return 0;
    }

    // Task 79 — --joyN-source only has an effect in the interactive frontends
    // (SDL / Qt); headless has no host input dispatcher, so warn loudly rather than
    // silently accepting an inert flag. GH #417: --set input.joyN_source / _device
    // are the same settings and are covered by the same warning.
    if (headless && (joy_source_set[0] || joy_source_set[1] ||
                     joy_device_set[0] || joy_device_set[1])) {
        startup_report::report("warning: --joy1-source/--joy2-source/--joy1-device/--joy2-device (and --set input.joyN_source, "
            "input.joyN_device) have no effect with --headless "
            "(no host joystick input in headless mode); ignoring.\n");
    }

    // Issue #35 — same shape: the degradation policy only means anything where
    // emulation is paced against real time. Headless is uncapped and opens no
    // audio device, so there is nothing to trade off and nothing to degrade.
    // The next three print the spelling the user used (--set startup.x or the flag).
    if (headless && when_slow_prefer_set) {
        startup_report::report("warning: %s has no effect with --headless "
            "(headless runs uncapped with no audio device); ignoring.\n",
            spelled(config_keys::KeyId::StartupWhenSlowPrefer, "--when-slow-prefer").c_str());
    }
    // GH #365 — pointer capture exists only in the interactive frontends.
    if (headless && mouse_release_set) {
        startup_report::report("warning: %s has no effect with --headless "
            "(no host mouse in headless mode); ignoring.\n",
            spelled(config_keys::KeyId::InputMouseRelease, "--mouse-release").c_str());
    }
    // --speed is a pace, and headless has none: it runs uncapped. Said, as
    // for --when-slow-prefer, rather than quietly ignored.
    if (headless && speed_percent_set) {
        startup_report::report("warning: %s has no effect with --headless (headless runs "
            "uncapped); ignoring.\n",
            spelled(config_keys::KeyId::StartupEmulatorSpeedPercent, "--speed").c_str());
    }
    // GH #417 - every other key (or new flag) that the running frontend does not
    // have: say so and carry on, so one command line can serve the Qt window, the
    // SDL-only build and --headless. Those with a warning of their own are above.
    {
        using config_keys::KeyId;
#ifdef ENABLE_QT_UI
        const uint8_t running = headless ? config_keys::HEADLESS : config_keys::QT;
#elif defined(JNEXT_BROWSER)
        const uint8_t running = headless ? config_keys::HEADLESS : static_cast<uint8_t>(config_keys::SDL | config_keys::WEB);
#else
        const uint8_t running = headless ? config_keys::HEADLESS : config_keys::SDL;
#endif
#ifdef ENABLE_DEBUGGER
        const bool have_debugger = true;
#else
        const bool have_debugger = false;
#endif
        std::vector<std::string> said;
        for (const auto& g : given_as) {
            switch (g.first) {   // the keys whose warning is printed above
            case KeyId::StartupEmulatorSpeedPercent:
            case KeyId::StartupWhenSlowPrefer:
            case KeyId::InputMouseRelease:
            case KeyId::InputJoy1Source:
            case KeyId::InputJoy2Source:
            case KeyId::InputJoy1Device:
            case KeyId::InputJoy2Device:
                continue;
            default:
                break;
            }
            const config_keys::Key& k = config_keys::info(g.first);
            const char* why = nullptr;
            if (!(k.frontends & running))
                why = headless ? "with --headless (it is a setting of the interactive window)"
                               : "in the SDL-only build (it is a setting of the Qt window)";
            else if (k.needs_debugger && !have_debugger)
                why = "in a build without the debugger";
            if (!why) continue;
            bool dup = false;
            for (const std::string& d : said) dup = dup || d == g.second;
            if (dup) continue;
            said.push_back(g.second);
            startup_report::report("warning: %s has no effect %s; ignoring.\n", g.second.c_str(), why);
        }
    }

    // Task 79 — cursor keys can drive only one connector.
    if (joy_source[0] == JoySource::CursorKeys && joy_source[1] == JoySource::CursorKeys) {
        startup_report::report("error: --joy1-source and --joy2-source cannot both be 'keys' "
            "(the host cursor keys can drive only one connector).\n");
        return 1;
    }
    // GH #311 — one controller drives at most one connector.
    if (!joy_device_id[0].empty() && joy_device_id[0] == joy_device_id[1]) {
        startup_report::report("error: --joy1-device and --joy2-device cannot name the same controller.\n");
        return 1;
    }
    // ---------------------------------------------------------------------
    // NextPi under QEMU on UART 1 (core/pi_qemu.h). Wanted when
    // --nextpi says so, or — in a GUI session, with neither flag given — when
    // the saved [nextpi] preference does. Its directory is provisioned exactly
    // as the SD image is (core/nextpi_provisioner.h): on first use, after
    // asking, with a progress bar. Started HERE, after every quick argument
    // check (so a typo never triggers a 6 GB download) and before the machine
    // boots (so its FIFOs exist when Emulator::init() opens them). QEMU is
    // looked for FIRST (PiQemu::find_programs, GH #357), so nobody is offered
    // 6 GB to learn that the program that runs it is missing.
    //
    // A Pi asked for on the command line that cannot start is an error, like
    // any other unusable option. One that is merely enabled in Preferences is
    // not allowed to stop jnext from starting: it is reported, and the session
    // goes on without it. Declining the download is neither — a choice the
    // dialog says leads to "NextPi is not started", and that is all.
    // ---------------------------------------------------------------------
    // The machine this session boots (GH #419): the CLI-over-saved merge, then the machine a
    // snapshot/.jns/RZX load names. configure_and_run uses the same two values for cfg.type.
    const MachineType configured_machine = [&] {
#ifdef ENABLE_QT_UI
        if (!headless)
            return merge_cli_precedence(machine_type_set, machine_type,
                                        gui_app_config.data().machine_type);
#endif
        return machine_type;
    }();
    // GH #656: the board, merged the same way.
    const Board configured_board = [&] {
#ifdef ENABLE_QT_UI
        if (!headless)
            return merge_cli_precedence(board_set, board, gui_app_config.data().board);
#endif
        return board;
    }();
    // GH #657: the floppy interface, merged the same way. Asked for on the command line it needs
    // the issue 5 board; a saved preference is just not applied to another board.
    bool floppy_asked = (floppy_attached_set && floppy_attached) || (floppy_save_set && floppy_save);
    for (int d = 0; d < 2; ++d)
        floppy_asked = floppy_asked || !floppy_disk[d].empty() || floppy_readonly[d];
    if (floppy_asked && configured_board != Board::Issue5) {
        startup_report::report("The +3 floppy interface needs the KS3 board: add --board issue5.\n");
        return 1;
    }
    for (int d = 0; d < 2; ++d) {   // a disk named on the command line must be one, before anything starts
        if (floppy_disk[d].empty()) continue;
        Plus3Floppy probe;
        std::vector<uint8_t> bytes;
        std::vector<std::string> notes;
        std::string why;
        if (!Plus3Floppy::read_image_file(floppy_disk[d], bytes, why) ||
            !probe.insert_image(0, bytes, FloppyMedium{}, 0, why, notes)) {
            startup_report::report("%s %s: %s\n", d == 0 ? "--disk-a" : "--disk-b",
                                   floppy_disk[d].c_str(), why.c_str());
            return 1;
        }
    }
    bool configured_floppy = floppy_attached;
    std::string configured_disk[2] = {floppy_disk[0], floppy_disk[1]};
    bool configured_readonly[2] = {floppy_readonly[0], floppy_readonly[1]};
    bool configured_disk_save = floppy_save;
#ifdef ENABLE_QT_UI
    if (!headless) {
        const auto& saved = gui_app_config.data();
        const QString saved_disk[2] = {saved.floppy_disk_a, saved.floppy_disk_b};
        const bool saved_ro[2] = {saved.floppy_disk_a_readonly, saved.floppy_disk_b_readonly};
        configured_floppy = merge_cli_precedence(floppy_attached_set, floppy_attached,
                                                 saved.floppy_attached);
        for (int d = 0; d < 2; ++d) {
            configured_disk[d] = merge_cli_precedence(floppy_disk_set[d], floppy_disk[d],
                                                      saved_disk[d].toStdString());
            configured_readonly[d] = merge_cli_precedence(floppy_readonly_set[d],
                                                          floppy_readonly[d], saved_ro[d]);
        }
        configured_disk_save = merge_cli_precedence(floppy_save_set, floppy_save,
                                                    saved.floppy_save_on_exit);
    }
#endif
    // A disk on the command line attaches the interface by itself.
    if (!floppy_disk[0].empty() || !floppy_disk[1].empty()) configured_floppy = true;
    if (configured_board != Board::Issue5) configured_floppy = false;
    // --no-sdcard runs the Next's synthetic machine: the saved Preferences machine joins the CLI
    // one in the merge above, so the check made with the CLI value alone (above) cannot see it.
    if (no_sdcard && configured_machine != MachineType::ZXN_ISSUE2) {
        startup_report::report("--no-sdcard needs the Next: the other machines run from ROMs on the SD card "
                        "(the saved machine is %s: give --machine next).\n",
                machine_type_str(configured_machine));
        return 1;
    }
    const MachineType startup_machine = emulator_startup_machine(
        load_file.empty() ? rzx_play_file : load_file, configured_machine, machine_type_set);
#ifndef __EMSCRIPTEN__
    {
        bool gui = false, saved_enabled = false;
        nextpi::ProvisionOptions popts;
        PiQemu::Spec spec;
        nextpi::Settings np_saved;   // the [nextpi] text settings; GUI sessions only
#ifdef ENABLE_QT_UI
        if (!headless) {
            const AppConfigData& saved = gui_app_config.data();
            gui               = true;
            saved_enabled     = saved.nextpi_enabled;
            np_saved.dir         = saved.nextpi_dir.toStdString();
            np_saved.release     = saved.nextpi_release.toStdString();
            np_saved.audio       = saved.nextpi_audio.toStdString();
            np_saved.qemu_binary = saved.nextpi_qemu_binary.toStdString();
            np_saved.qemu_args   = saved.nextpi_qemu_args.toStdString();
        }
#endif
        // A --nextpi-* flag replaces the saved value for this run, in any kind of session.
        const nextpi::Settings np = nextpi::merge_settings(np_saved, nextpi_cli);
        popts.dir     = np.dir;
        popts.release = np.release;
        spec.audio    = np.audio;
        if (!np.qemu_binary.empty()) spec.qemu_binary = np.qemu_binary;
        const std::string& qemu_args_text = np.qemu_args;
        // The decision (nextpi::start_request) and what follows a failed start
        // (nextpi::start_outcome) are pure functions, so both are tested; the
        // one `asked_on_cli` drives the report, the policy and the exit.
        const nextpi::StartRequest req = nextpi::start_request(
            gui, nextpi_enabled_set, nextpi_enabled, saved_enabled, startup_machine);
        if (req.held_for_machine)   // GH #419: the preference starts NextPi on the ZX Next only
            Log::uart()->info("NextPi is not started: the machine is the {}, and Settings > Preferences "
                              "> NextPi starts it only on the ZX Next (use --nextpi to start it on any "
                              "machine)", machine_type_str(startup_machine));
        if (!req.wanted) {
            // A setting flag with no NextPi to apply it to: say so, do not drop it quietly.
            for (const std::string& f : nextpi::given_flags(nextpi_cli)) {
                if (req.held_for_machine)
                    Log::uart()->warn("{} is ignored: NextPi is not started on the {} (use --nextpi to "
                                      "start it on any machine)", f, machine_type_str(startup_machine));
                else
                    Log::uart()->warn("{} is ignored: NextPi is not enabled (use --nextpi, or enable it in "
                                      "Settings > Preferences > NextPi)", f);
            }
        }
        if (req.wanted) {
            std::function<void(const std::string&)> report = [](const std::string& m) {
                Log::uart()->error("NextPi: {}", m);   // kept by --log-file; stderr may go nowhere
                startup_report::report("error: NextPi: %s\n", m.c_str());
            };
            popts.download = sdcard::default_http_download;
            popts.confirm  = sdcard::cli_confirm;
            popts.progress = nextpi::make_cli_progress();
            popts.busy     = nextpi::cli_busy;
            // GH #385: with no dialog the console says what the dialog would: a release list or a
            // checksum that takes more than a second, and any transfer that stalls.
            popts.short_fetch = nextpi::CliShortFetch();
#ifdef ENABLE_QT_UI
            SdcardGuiProvisioner gui_prov;   // one temporary QApplication, gone before QtApp's
            if (!headless) {
                gui_prov.set_texts("jnext - NextPi", "NextPi image not found",
                                   "jnext - Preparing NextPi", "Downloading NextPi…");
                popts.confirm  = [&](const std::string& m) { return gui_prov.confirm(m); };
                popts.progress = [&](uint64_t d, uint64_t t) { return gui_prov.progress(d, t); };
                popts.busy     = [&](const std::string& p, const std::function<bool()>& w) {
                    return gui_prov.busy(p, w);
                };
                // GH #385: the release list and the .md5 files are short fetches; the dialog
                // appears only if one is slow (it needs the label; the console's line, set above,
                // names the address too).
                popts.short_fetch = [&](const std::string& l, const std::string&,
                                        const std::function<bool(const sdcard::ProgressFn&)>& f) {
                    return gui_prov.short_fetch(l, f);
                };
                // A failure is shown in a dialog either way: from Preferences jnext starts
                // without NextPi, from --nextpi it exits (and says so on stderr too).
                report = [&](const std::string& m) {
                    Log::uart()->error("NextPi: {}", m);
                    if (req.asked_on_cli) startup_report::report("error: NextPi: %s\n", m.c_str());
                    gui_prov.warn("NextPi could not be started:\n\n" + m +
                                  (req.asked_on_cli ? "\n\njnext exits, because --nextpi asked for it."
                                                    : "\n\njnext starts without it."));
                };
            }
#endif
            std::string error, qemu_path, qemu_img_path;
            nextpi::ProvisionResult res;   // status Failed unless provision() runs
            spec.dir = popts.dir.empty() ? nextpi::default_dir() : popts.dir;
            // The extra QEMU arguments are split BEFORE anything is looked up or downloaded: a
            // malformed value refuses the start (no download is offered for a start that would be
            // refused) and says so, rather than starting without what the user asked for.
            std::string split_error;
            if (!PiQemu::split_extra_args(qemu_args_text, spec.extra_args, split_error)) {
                res.error = "extra QEMU arguments (--nextpi-qemu-args or Settings > Preferences > NextPi): " + split_error;
            } else {
                if (!spec.extra_args.empty()) {
                    std::string shown;
                    for (const std::string& a : spec.extra_args) shown += " \"" + a + "\"";
                    Log::uart()->info("NextPi: {} extra QEMU arguments, after jnext's own:{}",
                                      spec.extra_args.size(), shown);
                }
                if (PiQemu::find_programs(spec, qemu_path, qemu_img_path, error))
                    res = nextpi::provision(popts);
                else
                    res.error = error;
            }
            if (res.status == sdcard::ProvisionStatus::Ok) {
                if (!res.warning.empty()) {
                    Log::uart()->warn("NextPi: {}", res.warning);
#ifdef ENABLE_QT_UI
                    // GH #385: "latest" could not read the mirror's list and carries on with the
                    // release it has. Only the log said so; a GUI user is told too.
                    if (!headless) gui_prov.warn("NextPi:\n\n" + res.warning);
#endif
                }
                spec.dir = res.dir;
                pi_qemu  = std::make_unique<PiQemu>();
                if (!pi_qemu->start(spec, error)) pi_qemu.reset();
            } else {
                error = res.error;
            }
            switch (nextpi::start_outcome(req.asked_on_cli, res.status, pi_qemu != nullptr)) {
            case nextpi::StartOutcome::Started:
                break;
            case nextpi::StartOutcome::Declined:
                Log::uart()->info("NextPi download declined; starting without NextPi");
                break;
            case nextpi::StartOutcome::WarnAndContinue:
                report(error);
                break;
            case nextpi::StartOutcome::Exit:
                report(error);
                return 1;
            }
        }
    }

#endif

#ifdef JNEXT_BROWSER
    // The page's loop outlives main(): these are captured by reference by the
    // emulator's callbacks and read by the loop's teardown.
    // (A lambda cannot name a static in its capture list, so the locals are
    // references to them; a reference captured by reference binds the object.)
    static AudioRecorder audio_recorder_static;
    static DacTraceRecorder dac_trace_recorder_static;
    static jnext::dbg::AudioLogStream audio_log_static;
    AudioRecorder& audio_recorder = audio_recorder_static;
    DacTraceRecorder& dac_trace_recorder = dac_trace_recorder_static;
    jnext::dbg::AudioLogStream& audio_log = audio_log_static;
#else
    AudioRecorder audio_recorder;
    DacTraceRecorder dac_trace_recorder;
    jnext::dbg::AudioLogStream audio_log;
#endif

    // Helper lambda: configure and run any app object with the common interface.
    auto configure_and_run = [&](auto& app) -> int {
        // Configure emulator before init.
        EmulatorConfig cfg;
        cfg.type = configured_machine;
        cfg.board = configured_board;
        cfg.sd_card_image = sd_card_image;
        cfg.sd_card_readonly = sdcard_readonly;
        cfg.no_sdcard = no_sdcard;
        cfg.sd_card2_image = sd_card2_image;
        cfg.sd_card2_readonly = sdcard2_readonly;
        cfg.floppy_attached = configured_floppy;
        for (int d = 0; d < 2; ++d) {
            cfg.floppy_disk[d] = configured_disk[d];
            cfg.floppy_readonly[d] = configured_readonly[d];
        }
        cfg.floppy_save_on_exit = configured_disk_save;
        if (!sdcard_sha256_norm.empty()) {
            cfg.sd_card_sha256     = sdcard_sha256_norm;
            cfg.sd_card_sha256_for = sd_card_image;   // the (extracted) card it describes
        }
        cfg.warm_start_regenerate = warm_start_regenerate;
        // Propagate --load path to EmulatorConfig so the boot-ROM auto-load
        // gate (Emulator::init) can distinguish "firmware boot" from
        // "direct NEX/TAP launch": when a --load is present, the embedded
        // nextboot.rom default-load is skipped to avoid corrupting the
        // demo's reset vector at 0x0000-0x1FFF (Wave 0.1 follow-up,
        // 2026-05-04). Pure --sdcard boots leave load_file empty and
        // get the firmware overlay.
        cfg.load_file = load_file;
        // --rzx-play FILE starts the machine exactly as `--load FILE.rzx` (and
        // a bare FILE.rzx) do: with the file as the load. It used to leave
        // load_file empty, which on the Next armed the boot-ROM overlay that a
        // --load skips — the same recording then replayed differently
        // depending on how it was named on the command line.
        if (cfg.load_file.empty()) cfg.load_file = rzx_play_file;
        cfg.nex_cli_args = nex_cli_args;
        cfg.allow_experimental_nex_v13 = experimental_nex_v13;
        cfg.experimental_core_30303 = experimental_core_30303;
        cfg.magic_breakpoint = magic_breakpoint;
        cfg.persistent_breakpoints = persistent_breakpoints;
        // GH #287. CLI-only, like --esp-listen-address: a listening address that
        // could arrive from a config file is one the user cannot audit by
        // reading the command they ran.
        if (!debug_listen_address.empty()) cfg.debug_listen_address = debug_listen_address;
        // GH #548: --debugger waits for "a debugger" without naming one. A run with a debugger
        // window (the Qt GUI) is its own; any other gets DZRP on the default port unless the
        // user chose a protocol port. Before the --debug-listen-address check below, which
        // asks for a server port.
        bool debugger_has_window = false;
#if defined(ENABLE_QT_UI) && defined(ENABLE_DEBUGGER)
        debugger_has_window = !headless;
#endif
        cfg.debugger_start = debugger_start;
        cfg.break_at = break_at;
        cfg.dzrp_port = debugger_start
            ? cli::debugger_implied_dzrp_port(debugger_has_window, dzrp_port, zrcp_port, gdb_port)
            : dzrp_port;
        cfg.zrcp_port = zrcp_port;
        cfg.gdb_port = gdb_port;
        cfg.dzrp_channel = dzrp_channel;
        cfg.zrcp_channel = zrcp_channel;
        cfg.gdb_channel  = gdb_channel;
        cfg.script_files = script_files;   // GH #26 WP4
        cfg.script_keys  = script_keys;
        cfg.map_file     = map_file;
        cfg.source_map_file = source_map_file;
        cfg.annotations_file = annotations_file;
        cfg.import_skoolkit_files = import_skoolkit_files;
        cfg.import_ghidra_files = import_ghidra_files;
        // GH #351: with no program to load (no --load, or an RZX replay: --rzx-play R or
        // --load R.rzx) only a z88dk dot command's map is accepted; the frontend attaches it
        // at start-up, pending, and refuses any other map.
        {
            std::string ext;
            if (const auto dot = load_file.rfind('.'); dot != std::string::npos) {
                ext = load_file.substr(dot);
                for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            const bool rzx = !rzx_play_file.empty() || ext == ".rzx";
            cfg.source_map_no_program = source_map_file.empty() ? 0 : rzx ? 2 : load_file.empty() ? 1 : 0;
        }
        cfg.record_script_file = record_script_file;   // GH #26 WP6
        cfg.esxdos_stub = esxdos_stub;
        cfg.esxdos_stub_root = esxdos_stub_root;
        cfg.esxdos_stub_writable = esxdos_stub_writable;
        cfg.tape_save_file = tape_save_file;
        cfg.jns_uncompressed = snapshot_uncompressed;
        cfg.jns_strict       = snapshot_strict;
        cfg.jns_force_sdcard = snapshot_force_sdcard;
        cfg.quick_snapshot_keep = quick_snapshot_keep;
        cfg.quick_snapshot_keep_cli = quick_snapshot_keep_set;
        cfg.magic_port_enabled = magic_port_enabled;
        cfg.magic_port_address = magic_port_address;
        cfg.magic_port_mode = magic_port_mode;
        cfg.magic_script_port_enabled = magic_script_port_enabled;
        cfg.magic_script_port_address = magic_script_port_address;
        cfg.magic_script_port_file = magic_script_port_file;
        cfg.magic_script_port_file_append = magic_script_port_file_append;
        cfg.rewind_buffer_frames = rewind_buffer_frames;
        cfg.trace = trace_enabled;
        cfg.coverage = coverage_enabled;
        cfg.export_skoolkit_dir = export_skoolkit_dir;
        cfg.export_ghidra_dir   = export_ghidra_dir;
        cfg.bug_report_path     = bug_report_path;
        cfg.command_line.assign(argv, argv + argc);   // GH #492: what the bug report records
        cfg.compositor_trace_path  = compositor_trace_path;
        cfg.compositor_trace_frame = compositor_trace_frame;
        cfg.profile                = profile_enabled;
        cfg.profile_output_path    = profile_output_path;
        cfg.rtc_fixed              = !rtc_fixed_arg.empty();
        cfg.rtc_fixed_tm           = rtc_fixed_tm;
        cfg.silent                 = silent;
        cfg.full_border            = full_border;    // GH #594 (CLI value; the Qt window merges its saved one below)
        cfg.audio_gain_db          = audio_gain.master;
        cfg.audio_gain_beeper_db   = audio_gain.beeper;
        for (int chip = 0; chip < 3; ++chip)
            cfg.audio_gain_ay_db[chip] = audio_gain.ay[chip];
        cfg.audio_gain_dac_db      = audio_gain.dac;
        cfg.joy_source[0]          = joy_source[0];   // Task 79 (CLI value)
        cfg.joy_source[1]          = joy_source[1];
        cfg.gamepad_mappings       = gamepad_mappings;   // GH #626 (CLI value; SDL-only has no config)
        cfg.joy_device[0].id       = joy_device_id[0];   // GH #311 (CLI value; SDL-only has no config)
        cfg.joy_device[1].id       = joy_device_id[1];
        cfg.esp_enabled            = esp_enabled;     // GH #25 (CLI value)
        cfg.tape_auto_play         = tape_auto_play;  // GH #395 (CLI value)
        cfg.esp_allowed_hosts      = esp_allow.allowed_hosts;
        // GH #210. No merge and no saved form: an unset flag leaves the
        // config's own loopback default, which is the safe value.
        if (!esp_listen_address.empty()) cfg.esp_listen_address = esp_listen_address;
        // GH #246. CLI-only, like the listen address: an outage that could
        // arrive from a config file is one the user cannot see in the command
        // they ran, and every consumer of this is a scripted bench anyway.
        cfg.esp_disassociate_frame = esp_disassociate_frame;
        cfg.esp_associate_frame    = esp_associate_frame;
        cfg.esp_ip_address         = esp_ip_address;
        cfg.esp_ip_address_after   = esp_ip_address_after;
        // GH #251 — CLI-only, and for the same reason: every consumer is a
        // scripted bench, and a serial source arriving from a config file is one
        // the user cannot see in the command they ran.
        cfg.joy_uart_rx_file         = joy_uart_rx_file;
        cfg.joy_uart_connector       = joy_uart_connector;
        cfg.joy_uart_rx_delay_frames = static_cast<uint32_t>(joy_uart_rx_delay_frames);
        cfg.joy_uart_fifo            = joy_uart_fifo;
        cfg.joy_uart_pty             = joy_uart_pty;
#ifndef __EMSCRIPTEN__
        if (pi_qemu) pi_qemu->link_config(cfg);   // NextPi, started before the app below
#endif

        // Task 66 — saved GUI preferences fill in fields the CLI left at
        // their default; merge_cli_precedence() (src/gui/app_config.h) always
        // prefers the CLI value when it was explicitly provided. `silent` can
        // only ever be set to true by --silent (never explicitly back to
        // false), so `silent` itself doubles as both the "was --silent given"
        // flag and its own CLI value.
#ifdef ENABLE_QT_UI
        if constexpr (std::is_same_v<std::decay_t<decltype(app)>, QtApp>) {
            cfg.silent = merge_cli_precedence(silent_set, silent, gui_app_config.data().silent);
            cfg.full_border = merge_cli_precedence(full_border_set, full_border,
                                                   gui_app_config.data().full_border);   // GH #594
            cfg.quick_snapshot_keep = merge_cli_precedence(
                quick_snapshot_keep_set, quick_snapshot_keep,
                gui_app_config.data().quick_snapshot_keep);
            cfg.audio_gain_db = merge_cli_precedence(
                audio_gain.master_set, audio_gain.master,
                gui_app_config.data().audio_gain_db);
            cfg.audio_gain_beeper_db = merge_cli_precedence(
                audio_gain.beeper_set, audio_gain.beeper,
                gui_app_config.data().audio_gain_beeper_db);
            for (int chip = 0; chip < 3; ++chip)
                cfg.audio_gain_ay_db[chip] = merge_cli_precedence(
                    audio_gain.ay_set[chip], audio_gain.ay[chip],
                    gui_app_config.data().audio_gain_ay_db[chip]);
            cfg.audio_gain_dac_db = merge_cli_precedence(
                audio_gain.dac_set, audio_gain.dac,
                gui_app_config.data().audio_gain_dac_db);
            // Task 79 — per-connector input source: CLI wins, else saved config.
            cfg.joy_source[0] = merge_cli_precedence(joy_source_set[0], joy_source[0],
                                                     gui_app_config.data().joy_source[0]);
            cfg.joy_source[1] = merge_cli_precedence(joy_source_set[1], joy_source[1],
                                                     gui_app_config.data().joy_source[1]);
            // GH #626 — controller mappings file: the CLI value wins for the run (a given empty
            // value means none). Nothing from the command line is saved; a Preferences Apply takes
            // over with the dialog's saved path, as for every other setting.
            if (gamepad_mappings_set)
                gui_app_config.data().gamepad_mappings = QString::fromStdString(gamepad_mappings);
            cfg.gamepad_mappings = gui_app_config.data().gamepad_mappings.toStdString();
            // GH #311 — controller assignment: the CLI wins per connector. The
            // saved name goes with the id only when the id is the saved one.
            // GH #417: a GIVEN empty id (`--set input.joyN_device=`) is Automatic.
            for (int i = 0; i < 2; ++i) {
                const std::string saved = gui_app_config.data().joy_device[i].toStdString();
                if (joy_device_set[i]) {
                    cfg.joy_device[i].id   = joy_device_id[i];
                    cfg.joy_device[i].name = (joy_device_id[i] == saved)
                        ? gui_app_config.data().joy_device_name[i].toStdString() : std::string();
                } else {
                    cfg.joy_device[i].id   = saved;
                    cfg.joy_device[i].name = gui_app_config.data().joy_device_name[i].toStdString();
                }
            }
            // The CLI id may equal the OTHER connector's saved one: the CLI wins.
            if (!cfg.joy_device[0].id.empty() && cfg.joy_device[0].id == cfg.joy_device[1].id)
                cfg.joy_device[joy_device_set[0] ? 1 : 0] = JoyDeviceRef{};
            // The merged pair could disagree with the one-cursor rule (e.g.
            // saved keys on Joy 2 + CLI keys on Joy 1); resolve to CLI intent
            // by keeping the CLI-provided connector and reverting the other.
            if (cfg.joy_source[0] == JoySource::CursorKeys &&
                cfg.joy_source[1] == JoySource::CursorKeys) {
                cfg.joy_source[joy_source_set[0] ? 1 : 0] = JoySource::Sdl;
            }
            // GH #25 — the ESP. CLI wins in BOTH directions: --esp turns it on
            // when the preference is off, --no-esp turns it off when the
            // preference is on. The allowlist is REPLACED rather than merged
            // when the CLI gives any --esp-allow, because a merge would mean a
            // saved entry the user cannot get rid of from the command line.
            cfg.esp_enabled = merge_cli_precedence(esp_enabled_set, esp_enabled,
                                                   gui_app_config.data().esp_enabled);
            // GH #395 - the same CLI-over-saved resolution; the merged value
            // reaches the machine through cfg and the Tape menu through the
            // saved-config mirror below.
            cfg.tape_auto_play = merge_cli_precedence(tape_auto_play_set, tape_auto_play,
                                                      gui_app_config.data().tape_auto_play);
            gui_app_config.data().tape_auto_play = cfg.tape_auto_play;
            // GH #402 - ONE fast/real-time setting, the Tape > Fast Load toggle:
            // Tape > Open, File > Load, --load of a .tap/.tzx and a .jns restore
            // all read it. --tape-realtime sets it for this session (CLI over
            // saved, like --tape-auto-play); it reaches the toggle through the
            // startup mirror below and is never written to the preferences file.
            gui_app_config.data().tape_fast_load = merge_cli_precedence(
                tape_realtime_set, !tape_realtime, gui_app_config.data().tape_fast_load);
            cfg.esp_allowed_hosts = merge_cli_precedence(
                esp_allow_set, esp_allow.allowed_hosts,
                gui_app_config.data().esp_allowed_hosts);
        }
#endif
        Log::emulator()->info("Tape automatic play/stop: {}", cfg.tape_auto_play ? "on" : "off");
        // An RZX recording replays only on the machine it was made on, so a
        // playback boots that machine (emulator_boot_machine()) — the same
        // rule every cold boot applies. An explicit --machine wins, and
        // Emulator::load_rzx() warns when it disagrees with the recording.
        // A `.jns` (GH #321) and a `.sna`/`.szx`/`.z80` (GH #323) name their
        // machine too and win even over --machine.
        {
            const MachineType given = cfg.type;
            cfg.type = startup_machine;
            // GH #323: a snapshot runs on the machine it was saved on, even
            // over an explicit --machine; say so rather than do it silently.
            if (machine_type_set && cfg.type != given)
                Log::emulator()->warn("--machine {}: '{}' was saved on the {}; running the {}",
                                      machine_type_key(given), cfg.load_file,
                                      machine_type_str(cfg.type), machine_type_str(cfg.type));
        }

        // An allowlist with nothing to restrict is a user error worth naming:
        // it reads as "I have restricted the ESP" when in fact the ESP is off.
        // (An EMPTY list given with --set esp.allowed_hosts= restricts nothing, so it
        // claims nothing and is not refused.)
        if (esp_allow_set && !esp_allow.allowed_hosts.empty() && !cfg.esp_enabled) {
            startup_report::report("%s requires the ESP to be enabled (--esp).\n",
                    spelled(config_keys::KeyId::EspAllowedHosts, "--esp-allow").c_str());
            return 1;
        }
        // Same reasoning: a bind address given for a module that is off reads
        // as "I have configured where it listens" when nothing will listen.
        if (!esp_listen_address.empty() && !cfg.esp_enabled) {
            startup_report::report("--esp-listen-address requires the ESP to be enabled (--esp).\n");
            return 1;
        }
        // GH #12 (owner decision), the same reasoning for the debugger: an
        // address for protocol servers that are all off configures nothing.
        if (!debug_listen_address.empty() && cfg.dzrp_port < 0 && cfg.zrcp_port < 0 &&
            cfg.gdb_port < 0) {
            startup_report::report("--debug-listen-address requires a debugger server port "
                            "(--dzrp-port, --zrcp-port or --gdb-port).\n");
            return 1;
        }
        // GH #246, and the same reasoning a third time: a scheduled outage for
        // a module that is off is a user who believes their bench exercised
        // the disconnected path when nothing was ever connected.
        if (!esp_ip_address.empty() && !cfg.esp_enabled) {
            startup_report::report("--esp-ip-address requires the ESP to be enabled (--esp).\n");
            return 1;
        }
        if (!esp_ip_address_after.empty() && !cfg.esp_enabled) {
            startup_report::report("--esp-ip-address-after requires the ESP to be enabled (--esp).\n");
            return 1;
        }
        // GH #247. With no re-association there is no "after", so the option
        // would run to completion changing nothing — the silent no-op this
        // whole family of refusals exists to prevent.
        if (!esp_ip_address_after.empty() && esp_associate_frame < 0) {
            startup_report::report("--esp-ip-address-after needs an outage that ENDS: give "
                    "--esp-delayed-associate-frames too.\n");
            return 1;
        }
        if ((esp_disassociate_frame >= 0 || esp_associate_frame >= 0) && !cfg.esp_enabled) {
            startup_report::report("--esp-delayed-disassociate-frames / --esp-delayed-associate-frames "
                    "require the ESP to be enabled (--esp).\n");
            return 1;
        }
        // The module STARTS associated, so an association with nothing to undo
        // changes nothing, and a re-association at or before the outage means
        // there is no outage. Both spell a bench that reports a pass for a
        // path it never took, which is the one outcome this feature must not
        // produce — so both are refused rather than run.
        if (esp_associate_frame >= 0 && esp_disassociate_frame < 0) {
            startup_report::report("--esp-delayed-associate-frames needs an outage to end: give "
                    "--esp-delayed-disassociate-frames too (the module starts associated).\n");
            return 1;
        }
        if (esp_associate_frame >= 0 && esp_associate_frame <= esp_disassociate_frame) {
            startup_report::report("--esp-delayed-associate-frames N must be GREATER than "
                    "--esp-delayed-disassociate-frames M (%d <= %d leaves no outage).\n",
                    esp_associate_frame, esp_disassociate_frame);
            return 1;
        }
        // GH #251, and the ESP family's reasoning once more: a schedule or a
        // socket number given for a cable that was never attached reads as "I
        // have configured my serial source" when there is no source at all.
        const bool joy_uart_live = !joy_uart_fifo.empty() || joy_uart_pty;
        if (joy_uart_connector_set && joy_uart_rx_file.empty() && !joy_uart_live) {
            startup_report::report("--joy-uart-connector and --joy-uart-rx-delay-frames require a serial "
                    "source to configure: give --joy-uart-rx FILE, --joy-uart-fifo PATH or "
                    "--joy-uart-pty too.\n");
            return 1;
        }
        // The delay belongs to the RECORDING only. A live cable has no stream to
        // hold back — its bytes arrive when the host sends them — so accepting the
        // flag there would silently do nothing, which is the class of quiet
        // no-op every refusal in this block exists to prevent.
        if (joy_uart_rx_delay_frames_set && joy_uart_rx_file.empty()) {
            startup_report::report("--joy-uart-rx-delay-frames schedules a recorded stream: delays require "
                    "a serial source given with --joy-uart-rx FILE. A live cable "
                    "(--joy-uart-fifo / --joy-uart-pty) delivers bytes when the host sends "
                    "them.\n");
            return 1;
        }
        // GH #252 — one cable, one socket. Two sources feeding the same pin would
        // interleave into one byte stream that neither end could parse, and the
        // user would have no way to tell which half they were looking at.
        if (joy_uart_live && !joy_uart_rx_file.empty()) {
            startup_report::report("--joy-uart-rx (a recorded stream) and --joy-uart-fifo / "
                    "--joy-uart-pty (a live cable) both attach to the same joystick "
                    "socket; give one.\n");
            return 1;
        }
        if (!joy_uart_fifo.empty() && joy_uart_pty) {
            startup_report::report("--joy-uart-fifo and --joy-uart-pty both attach a live cable to the "
                    "same joystick socket; give one.\n");
            return 1;
        }
        // Read the file HERE, not at Emulator::init(): an unreadable or empty
        // source is a usage error the user must see before the machine boots,
        // not a run that completes having transmitted nothing. The bytes are
        // discarded — init() re-reads them, which is what makes a cold boot
        // restart the stream — so this is purely the refusal.
        if (!joy_uart_rx_file.empty()) {
            std::vector<uint8_t> probe;
            std::string          error;
            if (!read_joy_uart_source_file(joy_uart_rx_file, probe, error)) {
                startup_report::report("--joy-uart-rx: %s\n", error.c_str());
                return 1;
            }
        }
        // And the same refusal for the live cable: an endpoint that cannot be
        // created (a PATH that exists and is not a FIFO, a directory that is not
        // writable, a platform with no ptys) must be a usage error before the
        // machine boots, not a run that looks alive and talks to nobody. The
        // endpoint built here is CLOSED again immediately — Emulator::init()
        // opens the one the run uses, which is what makes a cold boot re-open
        // the cable — so this is purely the refusal.
        if (joy_uart_live) {
            std::string error;
            std::unique_ptr<JoyUartEndpoint> probe =
                joy_uart_pty ? JoyUartEndpoint::open_pty(error)
                             : JoyUartEndpoint::open_fifo(joy_uart_fifo, error);
            if (!probe) {
                startup_report::report("%s: %s\n",
                        joy_uart_pty ? "--joy-uart-pty" : "--joy-uart-fifo", error.c_str());
                return 1;
            }
        }
        if (cfg.silent && !wav_record_file.empty()) {
            startup_report::report("--wav-record cannot be used while audio is disabled in preferences.\n");
            return 1;
        }
        if (cfg.silent && !wav_record_stems_dir.empty()) {
            startup_report::report(
                    "--wav-record-stems cannot be used while audio is disabled in preferences.\n");
            return 1;
        }
        // Refused HERE, before the machine boots, for the same reason as a
        // --record that cannot start (GH #86): discovering at exit that the
        // recording could never have been written wastes the whole run. A
        // failure that only shows when the file is written (a full disk) is
        // still caught then, by emulator_finish_rzx(), and exits non-zero too.
        if (!rzx_record_file.empty()) {
            std::string why;
            if (!RzxRecorder::can_write(rzx_record_file, why)) {
                startup_report::report("--rzx-record: cannot write '%s': %s\n",
                        rzx_record_file.c_str(), why.c_str());
                return 1;
            }
        }
        if (!wav_record_file.empty()) {
            if (!audio_recorder.start(wav_record_file)) {
                Log::audio()->error("Failed to start WAV recording: {}",
                                    audio_recorder.last_error());
                return 1;
            }
            cfg.audio_capture_callback = [&](const int16_t* samples,
                                                           int count) {
                audio_recorder.capture(samples, count);
            };
        }
        if (!dac_trace_file.empty()) {
            if (!dac_trace_recorder.start(dac_trace_file)) {
                Log::audio()->error("Failed to start DAC trace: {}",
                                    dac_trace_recorder.last_error());
                audio_recorder.stop();
                return 1;
            }
            cfg.dac_write_callback = [&]
                                     (uint64_t tstate, int channel, uint8_t value) {
                dac_trace_recorder.capture(tstate, channel, value);
            };
        }
        // GH #531: the write log's file is created BEFORE the machine starts, so an unwritable
        // FILE is refused here, like the two recorders above.
        if (!audio_log_file.empty()) {
            std::string why;
            if (!audio_log.open(audio_log_file, why)) {
                startup_report::report("--audio-log: %s\n", why.c_str());
                audio_recorder.stop();
                dac_trace_recorder.stop();
                return 1;
            }
        }
        app.set_config(cfg);

        if (!app.init(argc, argv)) {
            audio_recorder.stop();
            dac_trace_recorder.stop();
            return 1;
        }
        // GH #539: the per-source WAV stems are a Debugger recording (INS-24), started before the first frame so they
        // begin with the first sample, like --wav-record. A refused DIR leaves nothing behind (the verb's contract).
        if (!wav_record_stems_dir.empty() &&
            app.debugger().stems_record_start(jnext::dbg::CLIENT_NONE, wav_record_stems_dir) != jnext::dbg::Result::Ok) {
            startup_report::report("--wav-record-stems: cannot write the stem files in '%s'\n", wav_record_stems_dir.c_str());
            audio_recorder.stop();
            dac_trace_recorder.stop();
            return 1;
        }
        // The stream asks the backend for the log and drains it at every pump; no frame has run yet.
        if (!audio_log_file.empty() && !audio_log.attach(app.debugger())) {
            Log::audio()->error("--audio-log: could not attach to the debugger");
            audio_recorder.stop();
            dac_trace_recorder.stop();
            return 1;
        }
        // Every return below leaves this scope BEFORE the caller destroys the app and its Debugger,
        // so the stream is torn down (detached) while the Debugger is alive, on any exit path now or
        // added later. A second finish() (the normal exit already ran one) does nothing. The browser
        // build dismisses it just before handing finish to the page's loop, which runs after this scope.
        struct AudioLogGuard {
            jnext::dbg::AudioLogStream* stream = nullptr;
            ~AudioLogGuard() { if (stream) { std::string why; stream->finish(why); } }
        } audio_log_guard;
        if (!audio_log_file.empty()) audio_log_guard.stream = &audio_log;

        // GH #538: the .psg recording starts here too, before any frame runs. A FILE that cannot
        // be created is refused like the other capture files (the machine is not left running).
        if (!psg_record_file.empty() &&
            app.debugger().psg_record_start(jnext::dbg::CLIENT_NONE, psg_record_file) != jnext::dbg::Result::Ok) {
            startup_report::report("--psg-record: cannot write '%s'\n", psg_record_file.c_str());
            audio_recorder.stop();
            dac_trace_recorder.stop();
            return 1;
        }

        // Task 66 — apply the saved GUI preferences that have no CLI
        // competitor (CPU speed, window scale, CRT filter, tape fast-load)
        // now that the main window exists. Machine type/silent were already
        // merged into cfg above (or overridden by the CLI) before init().
        // Emulator speed DOES have a CLI competitor (--speed): resolve it
        // here too (CLI wins when speed_percent_set) so apply_startup_config
        // gets one already-merged value instead of applying the saved one
        // and then having the later --speed handling silently re-override it
        // (or fail to, when --speed happened to repeat the default 100).
#ifdef ENABLE_QT_UI
        if constexpr (std::is_same_v<std::decay_t<decltype(app)>, QtApp>) {
            gui_app_config.data().emulator_speed_percent = merge_cli_precedence(
                speed_percent_set, speed_percent, gui_app_config.data().emulator_speed_percent);
            // Preserve CLI precedence when the common live-apply path below
            // configures the mixer from AppConfigData.
            gui_app_config.data().audio_gain_db = cfg.audio_gain_db;
            gui_app_config.data().audio_gain_beeper_db = cfg.audio_gain_beeper_db;
            for (int chip = 0; chip < 3; ++chip)
                gui_app_config.data().audio_gain_ay_db[chip] =
                    cfg.audio_gain_ay_db[chip];
            gui_app_config.data().audio_gain_dac_db = cfg.audio_gain_dac_db;
            // GH #594 - the merged full-border setting, so the window shows what the machine runs.
            gui_app_config.data().full_border = cfg.full_border;
            // Issue #35 — the degradation policy has a CLI competitor too, and
            // is resolved the same way. It is NOT carried in EmulatorConfig:
            // the emulated machine has no opinion about which of picture and
            // sound the host sacrifices, so it is a frontend knob like --speed
            // and --tape-realtime. apply_startup_config() pushes the merged
            // value into the frame sequencer.
            gui_app_config.data().when_slow_prefer = merge_cli_precedence(
                when_slow_prefer_set, when_slow_prefer,
                gui_app_config.data().when_slow_prefer);
            // GH #365 — the same CLI-over-saved resolution.
            gui_app_config.data().mouse_release = merge_cli_precedence(
                mouse_release_set, mouse_release,
                gui_app_config.data().mouse_release);
            if (auto* mw = app.main_window()) {
                mw->apply_startup_config(gui_app_config.data());
                // GH #593 - the new-version check: once per start of the window, on a
                // worker thread, never in --headless (it has no window) or the SDL build.
                if (gui_app_config.data().check_for_updates) mw->start_update_check();
                // GH #417 - the --set debugger entries: this session's keys and attach
                // state, not the file's.
                if (session_debug_keys_given) mw->set_session_debug_keys(session_debug_keys);
#ifdef ENABLE_DEBUGGER
                if (debugger_attached_opt) mw->set_debugger_attach_override(*debugger_attached_opt);
                if (debugger_physical_opt) mw->set_debugger_physical_override(*debugger_physical_opt);
                // GH #517 - --remote-target: the debugger window opens on the other jnext, connected
                // and paused; a failure opens the Remote Target dialog with the reason.
                if (remote_target_start && mw->debugger_manager()) mw->debugger_manager()->connect_at_start();
#endif
            }
        }
#else
        // The SDL frontend has no Preferences dialog and no saved config, so
        // the CLI value is the whole story. --speed used to reach only the Qt
        // path above, so on this frontend it was accepted and ignored (#138).
        if constexpr (std::is_same_v<std::decay_t<decltype(app)>, SdlApp>) {
            app.set_when_slow_prefer(when_slow_prefer);
            app.set_mouse_release_method(mouse_release);   // GH #365
            if (speed_percent_set) app.set_speed_percent(speed_percent);
#ifdef JNEXT_BROWSER
            // The CRT effect (--crt, startup.crt_*): the three values in the order given, the
            // later one winning; off unless asked. One line when the shader cannot run.
            bool crt_filter = false, crt_shader_on = false;
            int crt_style = static_cast<int>(crt_shader::STYLE_DEFAULT);
            for (const config_keys::Assignment& a : qt_assignments) {
                if (a.id == config_keys::KeyId::StartupCrtFilter) crt_filter = a.text == "true";
                else if (a.id == config_keys::KeyId::StartupCrtShader) crt_shader_on = a.text == "true";
                else if (a.id == config_keys::KeyId::StartupCrtShaderStyle) crt_style = std::atoi(a.text.c_str());
            }
            if (crt_filter || crt_shader_on) {
                std::string why;
                const crt_shader::Style style = crt_shader::style_from_int(crt_style);
                const crt_shader::Effect e = app.display().set_crt(crt_filter, crt_shader_on, style, why);
                if (!why.empty())
                    Log::platform()->warn("CRT effect: {}; the display continues {}.", why,
                                          e == crt_shader::Effect::Scanlines ? "with the scanlines" : "without it");
            }
#endif
        }
#endif

        // GH #417 - the CPU speed on the frontends that have no Preferences: the same
        // NR 0x07 write apply_startup_config() does for the Qt window, as a STARTING
        // value (NextZXOS writes its own while it boots).
#ifdef ENABLE_QT_UI
        if constexpr (!std::is_same_v<std::decay_t<decltype(app)>, QtApp>)
#endif
        {
            if (cpu_speed_opt)
                app.emulator().nextreg().write(0x07, static_cast<uint8_t>(*cpu_speed_opt));
        }

        // GH #643 - instant boot: a plain Next start is replaced, up to the firmware's handover to
        // NextZXOS, by a recording of that boot. Decided and done here, once, before anything that
        // snapshots or logs the machine (the recorders below, fast boot): it replaces the starting
        // CPU speed written above by the recording's own (NextZXOS has set its own by then). Launch
        // only: a hard reset and F1 still boot the firmware. The CLI over the saved Preference.
        uint32_t instant_boot_frame = 0;   // machine frame the restore left, 0 = none
        {
            bool want = instant_boot;
#ifdef ENABLE_QT_UI
            if constexpr (std::is_same_v<std::decay_t<decltype(app)>, QtApp>)
                want = merge_cli_precedence(instant_boot_set, instant_boot,
                                            gui_app_config.data().instant_boot);
#endif
            instant_boot::Launch il;
            il.enabled      = want;
#ifdef __EMSCRIPTEN__
            il.browser      = true;
#endif
            il.next_machine = fast_boot::is_next(app.emulator().config().type);
            il.no_card      = app.emulator().config().no_sdcard || app.emulator().config().sd_card_image.empty();
            il.program      = !load_file.empty() || !inject_file.empty() || !rzx_play_file.empty();
            const instant_boot::Why iw = instant_boot::decide(il);
            if (iw == instant_boot::Why::Armed) {
                if (app.emulator().instant_boot()) instant_boot_frame = app.emulator().frame_num();
            } else if (instant_boot_set && iw != instant_boot::Why::Off) {
                Log::emulator()->warn("instant boot: off ({})", instant_boot::why_text(iw));
            } else {
                Log::emulator()->info("instant boot: off ({})", instant_boot::why_text(iw));
            }
        }

        // The -frames form overrides the seconds form when both are given. The
        // seconds form is EMULATED seconds, counted by the frontends per frame
        // at the refresh the machine runs at (cli::Delay, GH #320).
        if (!screenshot_file.empty()) {
            if (screenshot_delay_frames >= 0)
                app.set_delayed_screenshot(screenshot_file, screenshot_delay_frames,
                                           screenshot_layers);
            else
                app.set_delayed_screenshot_seconds(screenshot_file, screenshot_delay,
                                                   screenshot_layers);
        }
        if (auto_exit_delay_frames >= 0)
            app.set_delayed_exit(auto_exit_delay_frames);
        else if (auto_exit_delay >= 0)
            app.set_delayed_exit_seconds(auto_exit_delay);
        // --delayed-snapshot is headless-only (Task 13b) — HeadlessApp is
        // the only frontend that implements it.
        if constexpr (std::is_same_v<std::decay_t<decltype(app)>, HeadlessApp>) {
            if (!snapshot_file.empty())
                app.set_delayed_snapshot(snapshot_file, snapshot_delay_frames);
        }
        if (!inject_file.empty())
            app.set_pending_inject(inject_file, inject_org, inject_pc, inject_delay);

        // GH #381 - --delayed-pok-frames: the headless and SDL-only loops apply it;
        // the Qt window refused it above.
#ifdef ENABLE_QT_UI
        if constexpr (std::is_same_v<std::decay_t<decltype(app)>, HeadlessApp>)
#endif
        {
            if (pok_request) app.set_delayed_pok(*pok_request, pok_frames);
        }

        // GH #402 - the session's fast/real-time setting. Qt reads the Tape >
        // Fast Load toggle (merged with --tape-realtime above); the SDL and
        // headless frontends have no toggle and no saved preference, so the
        // CLI flag is the whole setting.
        auto note_tape_mode = [&](auto& a, bool realtime) {
#ifdef ENABLE_QT_UI
            if constexpr (!std::is_same_v<std::decay_t<decltype(a)>, QtApp>) a.set_tape_realtime(realtime);
#else
            a.set_tape_realtime(realtime);
#endif
        };
        // Set up pending load (auto-detect format by extension).
        if (!load_file.empty()) {
            // GH #406 - a --load that works joins File > Recent Files.
#ifdef ENABLE_QT_UI
            if constexpr (std::is_same_v<std::decay_t<decltype(app)>, QtApp>)
                if (auto* mw = app.main_window()) mw->set_startup_load(load_file, load_file_given);
#endif
            std::string ext;
            auto dot = load_file.rfind('.');
            if (dot != std::string::npos) {
                ext = load_file.substr(dot);
                for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            if (ext == ".rzx") {
                // RZX files are handled via --rzx-play, not --load.
                // But support it here for convenience.
                rzx_play_file = load_file;
            } else if (ext == ".nex") {
                // GH #228 — NEX V1.3 is an experimental format jnext does not
                // officially support: refuse it up front, with exit 1, unless
                // --experimental-nex-v1.3 was given. The probe reads only the
                // version prologue of a complete header; a file it cannot read or that
                // is not NEX at all falls through, and the loader's own error
                // reports the real problem when the pending load fires.
                // Emulator::load_nex() enforces the same policy as a backstop.
                if (!experimental_nex_v13) {
                    uint8_t ver_bcd = 0;
                    char    ver[5]  = {0};
                    // GH #556 - the same rule as the GUI's pre-boot check: only a header the
                    // loader would take (a complete 512 bytes, a version up to V1.3) is a V1.3
                    // file; anything else falls through to the loader's own refusal.
                    if (NexLoader::preboot_check(load_file, true, ver_bcd, ver) ==
                            NexLoader::PreBoot::Ok &&
                        nex_version_needs_v13_optin(ver_bcd)) {
                        startup_report::report("--load: '%s' is NEX version %s - NEX V1.3 is an experimental "
                                "format and is not supported in any way.\n"
                                "Pass --experimental-nex-v1.3 to load it anyway (unsupported; "
                                "V1.0-V1.2 files load normally).\n",
                                load_file.c_str(), ver);
                        audio_recorder.stop();
                        dac_trace_recorder.stop();
                        return 1;
                    }
                }
                app.set_pending_load(load_file, 0);
            } else if (ext == ".sna" || ext == ".szx" || ext == ".z80" ||
                       ext == ".jns") {
                // GH #27 S8 — a `.jns` is a whole-machine snapshot like the
                // other three: it restores at once, with no boot delay, and
                // the machine it names wins over `--machine` (design §7.3),
                // which `Emulator::load_jns` handles by reconfiguring.
                app.set_pending_load(load_file, 0);
                // GH #402 — a `.jns` puts its tape back in this session's mode
                // (--tape-realtime or not), as a plain .tap would be attached.
                if (ext == ".jns") note_tape_mode(app, tape_realtime);
            } else if (ext == ".tap") {
                // Task 19: TAP loading uses the phantom typist
                // (src/input/phantom_typist.h) — no boot-delay needed.
                // load_tap() arms the typist, which watches for the
                // first full keyboard scan from the ROM and types
                // LOAD"" the moment BASIC is ready.
                app.set_pending_load(load_file, 0);
                note_tape_mode(app, tape_realtime);
            } else if (ext == ".dsk") {
                // GH #657 - a floppy disk goes into drive A; on the +3 the ROM's "Loader" menu
                // entry starts it (the phantom typist presses ENTER).
                app.set_pending_load(load_file, 0);
            } else if (ext == ".tzx") {
                // TZX still uses the legacy immediate-keystroke path
                // (Task 19 scope is .tap only). Keep the 100-frame
                // delay so BASIC has time to reach its prompt.
                app.set_pending_load(load_file, 100);
                note_tape_mode(app, tape_realtime);
            } else if (ext == ".wav") {
                // WAV is always real-time; needs BASIC delay like tape files
                app.set_pending_load(load_file, 100);
                note_tape_mode(app, true);
            } else {
                Log::emulator()->error("--load: unsupported file extension '{}' (supported: .nex, .jns, .sna, .szx, .z80, .tap, .tzx, .wav, .rzx, .dsk, .zip)", ext);
                audio_recorder.stop();
                dac_trace_recorder.stop();
                return 1;
            }
        }

        // Start video recording if requested (after init, before run).
        // A start failure aborts the run RIGHT HERE (GH #86), exactly like
        // the --wav-record/--dac-trace start blocks above: running the whole
        // requested duration only to report at exit that no recording ever
        // began wastes the full wall-clock of every failed CI/automation run.
        if (!record_file.empty()) {
            if (!app.emulator().start_recording(record_file)) {
                Log::emulator()->error("Failed to start recording to {}", record_file);
                audio_recorder.stop();
                dac_trace_recorder.stop();
                return 1;
            }
        }

        // Emulator speed (--speed / saved default) was already resolved and
        // applied via MainWindow::apply_startup_config() above (Task 66).

        // Set up RZX playback or recording. Every frontend starts them at the
        // top of run(), not in init() — see platform/rzx_startup.h.
        if (!rzx_play_file.empty()) {
#ifdef JNEXT_BROWSER
            // A page has no run() (browser_frontend runs tick() from the page's loop), and its
            // program is the pending load: that is what fires ready, counts as applied, is what
            // reset('program') restarts, and makes a file that fails to load reject ready. Delay
            // 0 = before the first frame, where the desktop's run() pre-step plays it.
            app.set_pending_load(rzx_play_file, 0);
#else
            app.set_rzx_play(rzx_play_file);
#endif
        }
        if (!rzx_record_file.empty()) {
            app.set_rzx_record(rzx_record_file);
        }

        // GH #499 - fast boot: the first emulated seconds of a plain Next start run at maximum
        // speed, sound off, until time is up, a guest key, a debugger stop or a load. Armed once
        // here for every frontend; fast_boot::decide() holds the rules (never with --headless, a
        // program, command-line work on the emulated timeline, or a recording). Resolved like
        // --when-slow-prefer: the command line over the saved Preference (Qt), else the default.
        {
            int seconds = fast_boot_seconds;
            bool hide = fast_boot_hide;
#ifdef ENABLE_QT_UI
            if constexpr (std::is_same_v<std::decay_t<decltype(app)>, QtApp>)
                seconds = merge_cli_precedence(fast_boot_set, fast_boot_seconds,
                                               gui_app_config.data().fast_boot_seconds);
            if constexpr (std::is_same_v<std::decay_t<decltype(app)>, QtApp>)
                hide = merge_cli_precedence(fast_boot_hide_set, fast_boot_hide,
                                            gui_app_config.data().fast_boot_hide_screen);
#endif
            fast_boot::Launch fl;
            fl.seconds      = seconds;
            fl.headless     = headless;
            fl.next_machine = fast_boot::is_next(app.emulator().config().type);
            // A program runs at start: --load (a bare file name, an archive, .rzx included), --inject, --rzx-play.
            fl.program      = !load_file.empty() || !inject_file.empty() || !rzx_play_file.empty();
            // Work scheduled on the emulated timeline. The Qt window counts these delays per
            // tick, not per frame, so a sprint would move every one of them: --delayed-screenshot*,
            // --delayed-automatic-exit*, --delayed-pok-frames, --script (the headless-only
            // --delayed-keypress, --delayed-nmi, --delayed-snapshot and --script-key are refused
            // elsewhere without --headless, and headless never arms).
            fl.scheduled    = !screenshot_file.empty() || auto_exit_delay_frames >= 0 || auto_exit_delay >= 0 ||
                              pok_request.has_value() || !script_files.empty() || !script_keys.empty();
            fl.recording    = !record_file.empty() || !wav_record_file.empty() || !rzx_record_file.empty() ||
                              !dac_trace_file.empty() || !record_script_file.empty() ||
                              !wav_record_stems_dir.empty();
            const fast_boot::Decision fd = fast_boot::decide(fl);
            // After an instant boot the window still ends at the machine frame a real boot's does.
            const uint32_t fb_frames = instant_boot::fast_boot_frames_after(fd.frames, instant_boot_frame);
            if (fd.why == fast_boot::Why::Armed && fb_frames == 0) {
                Log::emulator()->info("fast boot: off (the instant boot already passed the first {} s)", seconds);
            } else if (fd.why == fast_boot::Why::Armed) {
                app.emulator().arm_fast_boot(fb_frames, hide);
                Log::emulator()->info("fast boot: the first {} s ({} frames) run at maximum speed; press any key to stop",
                                      seconds, fb_frames);
                if (hide)
                    Log::emulator()->info("fast boot: the screen stays black until it ends");
            } else if (fast_boot_set && fd.why != fast_boot::Why::Off && fd.why != fast_boot::Why::Headless) {
                // Asked for, and not given: say so (a setting of 0 and --headless have their own wording).
                Log::emulator()->warn("fast boot: off ({})", fast_boot::why_text(fd.why));
            } else {
                Log::emulator()->info("fast boot: off ({})", fast_boot::why_text(fd.why));
            }
        }

        // The run's teardown: recorders, app.shutdown() and the exit status.
        // A function of its own because the browser frontend runs it from the
        // page's loop, after main() has returned.
        // `audio_log_wanted` by value like `record_file`: the browser frontend runs this after main()
        // returned, when main()'s own locals (audio_log_file) are gone.
        auto finish = [&, record_file, audio_log_wanted = !audio_log_file.empty(),
                       stems_wanted = !wav_record_stems_dir.empty(), stems_dir = wav_record_stems_dir,
                       psg_record_wanted = !psg_record_file.empty(), psg_record_file]() -> int {
            // Capture requests are part of the CLI contract: if one cannot start
            // or finalize, an otherwise-clean run must not report success.
            bool capture_ok = true;
#ifdef __EMSCRIPTEN__
            if (!g_extracted_sd_card.empty()) {
                std::error_code rm_ec;
                std::filesystem::remove(g_extracted_sd_card, rm_ec);
                g_extracted_sd_card.clear();
            }
#endif

            // Stop recording before shutdown (encodes the MP4).
            if (app.emulator().video_recorder().is_recording()) {
                capture_ok = app.emulator().stop_recording() && capture_ok;
            }
            // GH #86: a stop whose result was discarded (MainWindow::closeEvent)
            // is latched per output path — see VideoRecorder::output_failed().
            if (!record_file.empty() &&
                app.emulator().video_recorder().output_failed(record_file)) {
                capture_ok = false;
            }

            if (audio_recorder.is_recording()) {
                app.emulator().mixer().set_capture_callback({});
                const bool audio_ok = audio_recorder.stop();
                capture_ok = audio_ok && capture_ok;
                if (!audio_ok) {
                    Log::audio()->error("Failed to finalize WAV recording: {}",
                                        audio_recorder.last_error());
                }
            }
            if (dac_trace_recorder.is_recording()) {
                app.emulator().dac().set_write_callback({});
                const bool trace_ok = dac_trace_recorder.stop();
                capture_ok = capture_ok && trace_ok;
                if (!trace_ok) {
                    Log::audio()->error("Failed to finalize DAC trace: {}",
                                        dac_trace_recorder.last_error());
                }
            }

            // GH #539: finalised before the machine goes away; a recording the GUI started is stopped here too.
            if (app.debugger().stems_recording() &&
                app.debugger().stems_record_stop(jnext::dbg::CLIENT_NONE) != jnext::dbg::Result::Ok) {
                if (stems_wanted)
                    Log::audio()->error("--wav-record-stems: write error in '{}'", stems_dir);
                else
                    Log::audio()->error("Stem recording: write error");
                capture_ok = false;
            }

            if (audio_log_wanted) {
                std::string why;
                if (!audio_log.finish(why)) {
                    Log::audio()->error("--audio-log: {}", why);
                    capture_ok = false;
                }
            }

            // GH #538: a recording the GUI started is finished here too (same call, same verdict).
            if (app.debugger().psg_recording() &&
                app.debugger().psg_record_stop(jnext::dbg::CLIENT_NONE) != jnext::dbg::Result::Ok) {
                if (psg_record_wanted)
                    Log::audio()->error("--psg-record: write error on '{}' or its -ay1/-ay2 files", psg_record_file);
                else
                    Log::audio()->error("PSG recording: write error");
                capture_ok = false;
            }

            app.shutdown();
#ifdef JNEXT_BROWSER
            // No destructor runs in a page and stdio is not flushed at its exit: finish the
            // outputs the destructor would (TZX / WAV tape, compositor trace, profile) and flush
            // the log, then tell the page they are complete (GH #553).
            app.emulator().finish_outputs();
            spdlog::apply_all([](std::shared_ptr<spdlog::logger> l) { l->flush(); });
            output_files::end(g_page_log_file);
#endif
            // shutdown() decides the status: a --delayed-screenshot that was
            // requested and never written exits non-zero, so a CI script cannot
            // mistake a missing PNG for success. A capture-finalize failure makes
            // an otherwise-clean run exit 1, but never replaces the app's own
            // non-zero code with a less specific one.
            if (app.exit_code() != 0) return app.exit_code();
            return capture_ok ? 0 : 1;
        };

#ifdef JNEXT_BROWSER
        if constexpr (std::is_same_v<std::decay_t<decltype(app)>, SdlApp>) {
            startup_report::mark_running();
            audio_log_guard.stream = nullptr;   // the page's loop finalises the stream, after this scope
            browser_frontend::run(app, std::move(finish));
            return 0;
        }
#endif
        startup_report::mark_running();   // GH #555: from here on a failure is the app's, not start-up's
        app.run();
        return finish();
    };

    // GH #364: take SIGINT/SIGTERM over BEFORE any frontend's SDL_Init, so SDL
    // installs no swallowing handler of its own. Each frontend polls it.
    quit_signal::install();

    int result;
    // The frontends hold the 1.17 MB Emulator by value; as automatic variables
    // they were main()'s stack frame, which needed a 16 MB Windows reserve
    // (GH #308). Heap-allocate them.
    if (headless) {
        auto app_ptr = std::make_unique<HeadlessApp>();
        HeadlessApp& app = *app_ptr;
        if (benchmark_frames > 0) {
            // Workload label for the BENCH line: --benchmark-label verbatim
            // when given (bench.sh passes its canonical workload names, so
            // BENCH lines and baseline files agree); otherwise derived — the
            // loaded file's basename, or "boot-<machine>" for a bare boot.
            std::string label = benchmark_label;
            if (label.empty()) {
                if (!load_file.empty()) {
                    auto slash = load_file.find_last_of('/');
                    label = (slash == std::string::npos) ? load_file
                                                         : load_file.substr(slash + 1);
                } else {
                    label = "boot-" + machine_arg;
                }
            }
            app.set_benchmark(benchmark_frames, label);
        }
        for (auto& dk : delayed_keys) {
            const bool ok = dk.in_frames
                ? app.set_delayed_keypress(dk.key, dk.delay)
                : app.set_delayed_keypress_seconds(dk.key, dk.delay);
            if (!ok) {
                startup_report::report("Unknown --delayed-keypress key name: '%s'\n"
                        "Valid: single char (a-z 0-9 . , ; :), ENTER, SPACE, "
                        "UP, DOWN, LEFT, RIGHT, sym+<char>, caps+<char>\n",
                        dk.key.c_str());
                quit_signal::reraise_if_pending();   // a quit signal is not a usage error
                return 1;
            }
        }
        for (auto& dn : delayed_nmis) {
            const bool ok = dn.in_frames
                ? app.set_delayed_nmi(dn.button, dn.delay)
                : app.set_delayed_nmi_seconds(dn.button, dn.delay);
            if (!ok) {
                startup_report::report("Unknown --delayed-nmi button name: '%s'\n"
                        "Valid: nmi (or mf, m1)  = the NMI button   (Multiface)\n"
                        "       drive (or divmmc) = the DRIVE button (DivMMC)\n"
                        "(RESET is not an NMI button)\n",
                        dn.button.c_str());
                quit_signal::reraise_if_pending();
                return 1;
            }
        }
        for (auto& si : delayed_sd_inserts) app.set_delayed_sdcard_insert(si.image, si.delay, si.slot);
        result = configure_and_run(app);
    } else {
#ifdef ENABLE_QT_UI
        auto app = std::make_unique<QtApp>();
        result = configure_and_run(*app);
#else
        auto app = std::make_unique<SdlApp>();
#ifdef JNEXT_BROWSER
        browser_frontend::prepare();
#endif
        result = configure_and_run(*app);
#ifdef JNEXT_BROWSER
        if (browser_frontend::active()) (void)app.release();   // the page's loop owns it now
#endif
#endif
    }

#ifndef __EMSCRIPTEN__
    pi_qemu.reset();   // stop QEMU while logging still works
#endif
#ifdef JNEXT_BROWSER
    // The loop still logs, and spdlog::shutdown() drops every registered logger: one first
    // touched inside the loop would then be built fresh, without its --log-level (and, for the
    // peripheral loggers that fall back to spdlog::stderr_color_mt, without --log-file).
    if (browser_frontend::active()) return result;
#endif
    spdlog::shutdown();
    // GH #364: the signal decides the status (128+N, WIFSIGNALED) even when
    // result is non-zero; the error behind it has been logged already.
    quit_signal::reraise_if_pending();
    return result;
}
