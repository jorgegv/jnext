#pragma once

#include <QSettings>
#include <QStringList>
#include <QString>

#include <string>
#include <utility>
#include <vector>

#include "core/emulator_config.h"
#include "debug/debug_keymap.h"
#include "platform/audio_pacing.h"
#include "platform/config_keys.h"
#include "platform/fast_boot.h"
#include "platform/pointer_capture.h"
#include "platform/sdcard_manager.h"
#include "platform/source_scheme.h"
#include "core/screenshot.h"
#include "gui/crt_shader_policy.h"
#include "core/cli_options.h"
#include "remote/dzrp/dzrp_client.h"
#include "remote/tcp_link.h"

/// Persisted GUI preferences (Task 66 — Configurability).
///
/// Every field defaults to today's hardcoded emulator/GUI behaviour, so a
/// machine with no config file behaves exactly as before this task.
struct AppConfigData {
    static constexpr int CONFIG_VERSION = 1;

    // --- Startup defaults (applied when the CLI did not override them) ---
    MachineType machine_type           = MachineType::ZXN_ISSUE2;
    Board       board                  = Board::Issue2;   // GH #656
    CpuSpeed    cpu_speed              = CpuSpeed::MHZ_3_5;
    int         emulator_speed_percent = 100;   // 10..1000, matches --speed's clamp
    int         window_scale           = 1;     // matches MainWindow's default (G104)
    bool        crt_filter             = false;
    // The OpenGL CRT shader (doc/design/CRT-GL-FILTER.md). Off by default: a
    // machine with no config file behaves, and costs, exactly as before.
    bool        crt_shader             = false;
    crt_shader::Style crt_shader_style = crt_shader::STYLE_DEFAULT;
    bool        silent                 = false; // matches --silent's default
    bool        tape_fast_load         = true;  // matches the Tape menu's default
    bool        tape_auto_play         = true;  // GH #395: automatic tape play/stop

    // Issue #35 — what a host that cannot emulate in real time sacrifices.
    // Default Audio is the behaviour that existed before the option, so a
    // machine with no config file is unchanged. Persisted as "audio"/"video".
    audio_pacing::WhenSlowPrefer when_slow_prefer =
        audio_pacing::WhenSlowPrefer::Audio;

    // GH #499 - seconds of a plain Next start run at maximum speed (0 = off). A launch setting.
    int         fast_boot_seconds      = fast_boot::DEFAULT_SECONDS;
    // GH #544 - keep the window black while fast boot runs. A launch setting.
    bool        fast_boot_hide_screen  = false;
    bool        instant_boot           = false;   // GH #643
    bool        check_for_updates      = true;   // GH #593: startup.check_for_updates
    // GH #594 - the HDMI picture's border around the 320x256 area (live), and fullscreen
    // that fills the screen at the picture's aspect instead of a whole-number scale.
    bool        full_border            = false;
    bool        fullscreen_fit         = false;
    bool        reload_on_change       = false;  // GH #616: startup.reload_on_change

    // Host-side gain applied after the emulated hardware mix. Unlike
    // `silent`, this can be changed live from Preferences. The CLI option
    // wins for the current run when explicitly supplied.
    float       audio_gain_db          = 0.0f;  // -24..+24 dB
    float       audio_gain_beeper_db   = 0.0f;
    float       audio_gain_ay_db[3]    = {0.0f, 0.0f, 0.0f};
    float       audio_gain_dac_db      = 0.0f;

    // Task 79 — per-connector host input source (index 0 = Joy 1, 1 = Joy 2).
    // Default Sdl/Sdl reproduces the historical behaviour. Persisted as the
    // "sdl"/"keys" strings via joy_source_str()/parse_joy_source().
    JoySource   joy_source[2]          = { JoySource::Sdl, JoySource::Sdl };

    // GH #365 — how a captured mouse is released. Default Ctrl+Alt reproduces
    // the historical behaviour. Persisted as `[input] mouse_release`
    // (ctrl-alt | middle-click | esc), see pointer_capture::release_method_name().
    pointer_capture::ReleaseMethod mouse_release = pointer_capture::kDefaultReleaseMethod;

    // GH #311 — the physical controller assigned to each connector, by stable
    // id ("<sdl guid>" or "<sdl guid>#N", see input/joy_source.h). Empty =
    // Automatic (first free controller). The name is only what the menu shows
    // for a controller that is not plugged in; it is never used for matching.
    // Edited from the Input menu and Preferences > Input.
    QString     joy_device[2];
    QString     joy_device_name[2];
    // GH #626 - SDL gamecontrollerdb-format file of controller mappings ("" = SDL's own
    // only). Persisted as `[input] gamepad_mappings`.
    QString     gamepad_mappings;

    // GH #25 — the emulated ESP-01 WiFi module. Defaults match the CLI's
    // (off, no host restriction), so a machine with no config file is not on
    // the network. A user who runs NXtel every day should not have to type
    // --esp and seven --esp-allow entries every time, which is what makes this
    // worth persisting at all.
    //
    // Edited under Settings > Preferences > Network, and hand-editable in
    // ~/.jnext/jnext.conf (documented in the man page's FILES section). They
    // had NO control for a while, which was worse than merely uneditable:
    // PreferencesDialog::collect() builds a fresh AppConfigData, so a field
    // with no control is RESET to its default the moment the user presses OK,
    // silently. Any field added here needs a control there — see the header
    // comment on PreferencesDialog.
    //
    // Whichever way they are set, the enabled state is VISIBLE: the status bar
    // grows an ESP cell whenever the module is on, so nothing can put the guest
    // on the network without saying so.
    //
    // `--no-esp` is the escape hatch: the CLI can always force it off for one
    // run, in both directions, which is why that flag exists.
    bool        esp_enabled            = false;
    std::vector<std::string> esp_allowed_hosts;   // empty = any host

    // The Remote Target: the jnext the debugger connects to (`[remote]`; edited under Settings >
    // Preferences > Debugger, set for one run with --remote-target / --set remote.*). The
    // defaults are the ones the code that uses them has: the DZRP default port, the TcpLink
    // connect timeout and the DzrpClient reply timeout. Present in EVERY build: a build without
    // the debugger has no control for them, and collect() carries them through.
    std::string remote_host = "127.0.0.1";
    int         remote_port = cli::kDebuggerDefaultDzrpPort;
    int         remote_connect_timeout_ms =
        static_cast<int>(jnext::remote::TcpLinkOptions{}.connect_timeout.count());
    int         remote_response_timeout_ms =
        static_cast<int>(jnext::remote::dzrp::ClientConfig{}.response_timeout.count());
    QString     remote_program;   // program whose sidecars (source map, symbols) load for the remote; "" = none

    // NextPi under QEMU on UART 1 (`--nextpi`, core/pi_qemu.h).
    // Off by default: enabling it downloads ~6 GB on first use. Persisted in
    // the `[nextpi]` section and edited under Settings > Preferences > NextPi
    // (every field here needs a control there — see the ESP note above).
    // `--nextpi` / `--no-nextpi` override `enabled` for one run; the others
    // have no CLI form, and an empty string means the built-in default.
    bool        nextpi_enabled         = false;
    QString     nextpi_dir;            // "" = <config-dir>/nextpi
    QString     nextpi_release;        // "" = nextpi::kDefaultRelease; or "latest"
    QString     nextpi_qemu_binary;    // "" = qemu-system-arm on PATH
    QString     nextpi_audio;          // "" = the Next's mixer (I2S); "host", a QEMU driver, "none" or "wav:FILE"
    QString     nextpi_qemu_args;      // "" = none; extra QEMU arguments, split at NextPi start (GH #407)

    // --- +3 floppy interface (GH #657) ---
    bool    floppy_attached     = false;
    QString floppy_disk_a;                // DSK image in drive A at start ("" = none)
    QString floppy_disk_b;
    bool    floppy_disk_a_readonly = false;
    bool    floppy_disk_b_readonly = false;
    bool    floppy_save_on_exit    = false;

    // --- Paths (remembered across sessions) ---
    QString last_load_dir;    // seeds "Load Program..." / "Open Tape File..."
    QString sd_card_path;     // default --sdcard when the CLI gives none
    QString sd_card2_path;    // image in the second SD card slot ("" = empty slot; GH #505)
    QString screenshot_dir;   // seeds "Save Screenshot..."
    // GH #558 - what the SD card file manager opens on (remembered state, no Preferences control; settable with
    // --set like last_load_dir). card_dir is the STORED form (sdmanager::encode_card_dir).
    QString sdmanager_card;
    QString sdmanager_card_dir;
    QString sdmanager_host_dir;
    // GH #586 - the file manager's layout (`[sdcard_manager] style`); a Preferences control (User Interface tab).
    sdmanager::Style sdmanager_style = sdmanager::Style::Dual;
    // GH #420 - the debugger's Source tab also looks for source files in these
    // directories. Saved as ONE string joined with source_search::kListSeparator
    // (the spelling `--set paths.source_dirs` takes). Carried through untouched by
    // a build without the debugger, which has no control for it.
    QStringList source_dirs;

    // GH #422 stage 2 - the Source tab's colour scheme (`[source] colour_scheme`).
    // Auto follows the application's light or dark palette.
    SourceScheme source_scheme = SourceScheme::Auto;
    // GH #406 - File > Recent Files, most recent first, at most
    // recent_files::kMax. Kept by MainWindow, not editable in Preferences
    // (which carries it through untouched).
    QStringList recent_files;

    // GH #19 — File > Quick Screenshot, the no-dialog capture.
    //
    // Deliberately NOT the same field as `screenshot_dir` above. That one is
    // a MEMORY of wherever the Save Screenshot dialog was last pointed, and it
    // moves every time the user saves one somewhere else; a quick capture
    // whose destination wanders is exactly the "where did it go" failure the
    // status-bar message exists to prevent. This one is a CHOICE, changed only
    // in Preferences.
    //
    // Empty means the built-in default (~/.jnext/screenshots, from
    // default_quick_screenshot_dir()), rather than baking an absolute path
    // into the struct: a saved config must not pin a home directory that may
    // not be the one jnext is running under.
    QString quick_screenshot_dir;

    // GH #1 — the debugger's redefinable key bindings. Defaults are the
    // compiled-in ones, so a machine with no config file behaves exactly as
    // before; only REDEFINITIONS are written back (see AppConfig::save()).
    //
    // Deliberately present even in a build with ENABLE_DEBUGGER=OFF. This
    // struct is what PreferencesDialog::collect() rebuilds from scratch, so a
    // field that is not carried through is silently RESET the moment the user
    // presses OK — which is exactly what happened to the two ESP fields above.
    // A debugger-less build has no tab to edit these, so it must carry them
    // through untouched instead.
    jnext::dbgkeys::Keymap debug_keys;

    // Which format Quick Screenshot writes — the point at which GH #18 and
    // GH #19 meet, since a no-dialog capture has no filename for an extension
    // to be read from. Persisted as "png"/"scr".
    ScreenshotFormat quick_screenshot_format = ScreenshotFormat::Png;

    // GH #321 — Quick Save keeps the newest N quick snapshots (0 = unlimited).
    // `[snapshot] quick_keep` in jnext.conf: a number, or the word `unlimited`.
    // --quick-snapshot-keep overrides it for a run (EmulatorConfig).
    int quick_snapshot_keep = 20;
};

/// Task 66 — CLI-vs-saved-preference precedence, one definition shared by
/// main.cpp's real merges and its unit test (test/gui/app_config_test.cpp).
/// "CLI always wins": when the command line explicitly provided a value,
/// use it; otherwise fall back to the saved preference.
template <typename T>
inline T merge_cli_precedence(bool cli_provided, const T& cli_value, const T& saved_value) {
    return cli_provided ? cli_value : saved_value;
}

/// GH #417 - lay command-line `--set` / `--scale` / `--crt` values over `data`:
/// the keys only the Qt window has a use for (window_scale, fullscreen_fit, crt_filter,
/// crt_shader, crt_shader_style, last_load_dir, screenshot_dir, quick_dir,
/// quick_format), in order, so a later one of a key wins. Every other field is
/// left alone. The texts are the CANONICAL ones config_keys::parse_assignment()
/// produces. `data` is the caller's own copy; nothing here saves anything.
void merge_cli_assignments(AppConfigData& data, const std::vector<config_keys::Assignment>& list);

/// Loads/saves AppConfigData via QSettings.
///
/// The production constructor stores an INI file at ~/.jnext/jnext.conf —
/// the same ~/.jnext home directory jnext already uses for the SD-card image
/// (~/.jnext/sdcard/...). The debugger window's geometry lives in the same
/// file, in its own [debugger] section (src/debugger/debugger_window.cpp); an
/// older separate ~/.jnext/Debugger.conf is merged in once and removed.
/// Every section name is lowercase and no value is a QSettings "@..." blob
/// (GH #312); load() rewrites older constructs of that kind once.
///
/// A second constructor points at an explicit INI file so unit tests never
/// touch the real user config.
class AppConfig {
public:
    AppConfig();
    explicit AppConfig(const QString& ini_path);

    /// Absolute path of the production config file (~/.jnext/jnext.conf).
    /// Exposed so it can be asserted without touching the real user config.
    static QString default_config_path();

    /// (Re)load from the backing QSettings. Missing or malformed keys fall
    /// back to the AppConfigData default for that field; a value out of its
    /// valid range is rejected the same way. Always resets to full defaults
    /// first, so a partially-corrupt file cannot leave stale data behind.
    void load();

    /// Persist the current data() to the backing QSettings.
    void save() const;

    AppConfigData&       data()       { return data_; }
    const AppConfigData& data() const { return data_; }

    /// GH #492 - the settings file as `section.key` -> text, for the bug report: every row of
    /// `config_keys::KEYS` that the file holds (the `[debugger_keys]` family by whatever keys it has),
    /// as written. Nothing is blanked here; the report writer blanks what could name the host.
    std::vector<std::pair<std::string, std::string>> file_for_report() const;

    /// True once load() has run and found an on-disk settings file (i.e. this
    /// is not the very first run / a fresh temp file). Informational only —
    /// nothing in AppConfig gates behaviour on it.
    bool loaded_from_existing_file() const { return loaded_from_existing_file_; }

    /// GH #1 — everything load() refused inside `[debugger_keys]`: an
    /// unparseable combination, an illegal one, an unknown action id, a
    /// conflict. Never empty-and-silent: MainWindow logs every entry at error
    /// level and Preferences lists them. Diagnostics, NOT settings, which is
    /// why they live here and not in AppConfigData — PreferencesDialog rebuilds
    /// that struct wholesale and would drop them.
    const std::vector<jnext::dbgkeys::LoadIssue>& debug_key_issues() const {
        return debug_key_issues_;
    }

private:
    void normalise_legacy_layout() const;

    // mutable: QSettings::setValue()/sync() are non-const, but writing the
    // backing store is not part of AppConfig's logical (AppConfigData) state,
    // so save() stays const like the rest of this read-mostly value type.
    mutable QSettings settings_;
    AppConfigData      data_;
    bool               loaded_from_existing_file_ = false;
    std::vector<jnext::dbgkeys::LoadIssue> debug_key_issues_;
};
