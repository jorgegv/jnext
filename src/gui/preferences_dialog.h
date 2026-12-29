#pragma once

#include <QDialog>

#include <vector>

#include "gui/app_config.h"
#include "gui/host_chords.h"
#include "input/joy_assign.h"

class QButtonGroup;
class QComboBox;
class QSpinBox;
class QSlider;
class QCheckBox;
class QLineEdit;
class QPlainTextEdit;
class QLabel;
class ShortcutCaptureButton;

/// Preferences dialog (Task 66 — Configurability).
///
/// Nine tabs (seven without ENABLE_DEBUGGER): **Startup** (machine type, board, CPU speed, emulator speed, the
/// issue-#35 too-slow degradation policy, window scale, CRT filter, start
/// muted, tape fast-load), **Input** (Task 79 —
/// per-connector Joy 1 / Joy 2 host source: SDL gamepad vs cursor keys),
/// **Audio** (host output gain), **Network** (GH #25 — the emulated ESP-01
/// and its hostname allowlist), and **Paths** (last load directory, default
/// SD card image, screenshot directory, and the GH #19 quick-screenshot
/// directory and format), and — only in a build with the debugger compiled in
/// — **Debugger Keys** (GH #1: the rebindable debugger commands).
///
/// A build WITHOUT the debugger has no Debugger Keys tab but still carries the
/// saved keymap through collect() untouched. That is not tidiness: collect()
/// builds a fresh AppConfigData, so a field it does not read back is wiped the
/// moment the user presses OK — see the paragraph below, and GH #25.
///
/// The dialog only edits an in-memory copy; OK/Apply emit apply_requested()
/// with the edited data so the caller (MainWindow) decides how to persist it
/// (AppConfig::save()) and which fields to live-apply to the running machine.
///
/// EVERY PERSISTED FIELD MUST HAVE A CONTROL HERE. collect() builds a fresh
/// AppConfigData, so a field this dialog does not read back is silently reset
/// to its default the moment the user presses OK. That is exactly what
/// happened to the two ESP fields while they had no page (GH #25): a
/// hand-edited `[esp]` section was wiped by opening Preferences and pressing
/// OK, with nothing said. The Network tab closes that hole for them.
class PreferencesDialog : public QDialog {
    Q_OBJECT
public:
    explicit PreferencesDialog(const AppConfigData& current, QWidget* parent = nullptr,
                               const std::vector<jnext::dbgkeys::LoadIssue>& key_issues = {},
                               const std::vector<HostChord>& host_chords = {},
                               const std::vector<JoyDeviceInfo>& joy_devices = {});

#ifdef ENABLE_DEBUGGER
    /// Debugger > Sticky debugger window: the debugger's saved `[debugger] attached`.
    void set_sticky_debugger(bool on);
    bool sticky_debugger() const;
#endif

signals:
    /// Emitted on OK (then the dialog closes) and on Apply (dialog stays open).
    void apply_requested(const AppConfigData& cfg);

private:
    QWidget* build_startup_tab();
    QWidget* build_input_tab();
    QWidget* build_audio_tab();
    QWidget* build_network_tab();
    QWidget* build_nextpi_tab();
    QWidget* build_paths_tab();
    QWidget* build_user_interface_tab();   // GH #586
#ifdef ENABLE_DEBUGGER
    QWidget* build_debugger_tab();   // GH #422 stage 2
    QWidget* build_debug_keys_tab(const std::vector<jnext::dbgkeys::LoadIssue>& key_issues);
    /// Accept a captured chord for `index`, or refuse it because another
    /// action already holds it. Refusing here is the point: Qt dispatches two
    /// identical sequences ROUND-ROBIN, so a clash breaks BOTH bindings
    /// (GH #124) — it is never allowed to reach the config file.
    void on_key_captured(int index, jnext::dbgkeys::Combo combo);
    void reset_key(int index);
    void refresh_key_row(int index);
#endif
    AppConfigData collect() const;
    bool source_dirs_ok();   // GH #420 - refuses a directory holding the list separator
    bool remote_host_ok();   // refuses a Remote target host the link grammar refuses
    void browse_directory(QLineEdit* target);
    void browse_sd_image(QLineEdit* target);
    void browse_gamepad_mappings(QLineEdit* target);   // GH #626

    QComboBox* machine_combo_    = nullptr;
    QComboBox* board_combo_      = nullptr;   // GH #656
    // GH #657 - the +3 floppy interface (Startup tab).
    QCheckBox* floppy_attached_check_ = nullptr;
    QLineEdit* floppy_disk_edit_[2] = {nullptr, nullptr};
    QCheckBox* floppy_readonly_check_[2] = {nullptr, nullptr};
    QCheckBox* floppy_save_check_ = nullptr;
    QComboBox* cpu_speed_combo_  = nullptr;
    QSpinBox*  emu_speed_spin_   = nullptr;
    QComboBox* when_slow_combo_  = nullptr;   // issue #35
    QSpinBox*  fast_boot_spin_   = nullptr;   // GH #499
    QCheckBox* fast_boot_hide_check_ = nullptr;   // GH #544
    QCheckBox* instant_boot_check_ = nullptr;     // GH #643
    QCheckBox* check_for_updates_check_ = nullptr;   // GH #593
    QCheckBox* full_border_check_ = nullptr;          // GH #594
    QCheckBox* fullscreen_fit_check_ = nullptr;       // GH #594
    QComboBox* scale_combo_      = nullptr;
    // The CRT effect is ONE choice, a pop-up: off, scanlines, or a shader look (Soft scanlines, TV, PC).
    enum { CRT_OFF = 0, CRT_SCANLINES = 1, CRT_TV = 2, CRT_PC = 3, CRT_SOFT = 4 };
    QComboBox* crt_combo_ = nullptr;
    QCheckBox* silent_check_     = nullptr;
    QCheckBox* tape_fast_check_  = nullptr;
    QCheckBox* tape_auto_check_  = nullptr;
    QCheckBox* reload_on_change_check_ = nullptr;   // GH #616

    QComboBox* joy1_source_combo_ = nullptr;   // Task 79
    QComboBox* joy2_source_combo_ = nullptr;
    QComboBox* mouse_release_combo_ = nullptr;   // GH #365
    QLineEdit* gamepad_mappings_edit_ = nullptr; // GH #626
    // GH #311 — the choices come from joy_choices(), the same builder the Input
    // menu uses. The dialog edits copies of these, so a controller that is not
    // plugged in right now keeps its (id, name) through OK.
    std::vector<JoyDeviceInfo> joy_devices_;
    JoySource                  initial_joy_source_[2] = { JoySource::Sdl, JoySource::Sdl };
    JoyDeviceRef               initial_joy_device_[2];

    QSlider* audio_gain_slider_ = nullptr;
    QSlider* audio_beeper_gain_slider_ = nullptr;
    QSlider* audio_ay_gain_slider_[3] = {nullptr, nullptr, nullptr};
    QSlider* audio_dac_gain_slider_ = nullptr;

    QCheckBox*      esp_enabled_check_ = nullptr;   // GH #25
    QPlainTextEdit* esp_hosts_edit_    = nullptr;

    // NextPi tab: one control per AppConfigData::nextpi_* field.
    QCheckBox* nextpi_enabled_check_  = nullptr;
    QLineEdit* nextpi_dir_edit_       = nullptr;
    QComboBox* nextpi_release_combo_  = nullptr;   // editable
    QLineEdit* nextpi_qemu_edit_      = nullptr;
    QComboBox* nextpi_audio_combo_    = nullptr;   // editable
    QLineEdit* nextpi_qemu_args_edit_ = nullptr;   // GH #407

    QLineEdit* last_load_dir_edit_  = nullptr;
    QLineEdit* sd_card_path_edit_   = nullptr;
    QLineEdit* sd_card2_path_edit_  = nullptr;
    QButtonGroup* sd_manager_style_group_ = nullptr;   // GH #586, #595: two radio buttons
    QLineEdit* screenshot_dir_edit_ = nullptr;

    // GH #420 - Paths > Source search path (a debugger build only); one directory per
    // line. source_dirs_saved_ is what collect() hands back when there is no control.
    QPlainTextEdit* source_dirs_edit_ = nullptr;
    QStringList     source_dirs_saved_;

    // GH #422 stage 2 - Debugger > Source tab colours (a debugger build only).
    // source_scheme_ is ALWAYS present, seeded from `current`, because collect() must hand
    // it back: a build with no Debugger tab must not reset a saved scheme.
    QComboBox*   source_scheme_combo_ = nullptr;
    // "Sticky debugger window": the debugger window's own `[debugger] attached` key, NOT an
    // AppConfigData field (AppConfig never writes it); MainWindow reads and applies it.
    QCheckBox*   sticky_debugger_check_ = nullptr;
    SourceScheme source_scheme_ = SourceScheme::Auto;

    // Debugger > Remote target (a debugger build only). remote_saved_ is what collect() hands
    // back when there is no control: a build without the Debugger tab must not reset a saved
    // remote.
    QLineEdit* remote_host_edit_ = nullptr;
    QSpinBox*  remote_port_spin_ = nullptr;
    QSpinBox*  remote_connect_timeout_spin_ = nullptr;
    QSpinBox*  remote_response_timeout_spin_ = nullptr;
    QLineEdit* remote_program_edit_ = nullptr;
    struct RemoteValues {
        std::string host;
        int port = 0, connect_timeout_ms = 0, response_timeout_ms = 0;
        QString program;
    } remote_saved_;

    QLineEdit* quick_screenshot_dir_edit_  = nullptr;   // GH #19
    QComboBox* quick_screenshot_fmt_combo_ = nullptr;
    QSpinBox*  quick_keep_spin_ = nullptr;   // GH #321: 0 = Unlimited

    // GH #1 — the edited copy of the key bindings. ALWAYS present, even in a
    // build with no Debugger Keys tab, because collect() must hand it back.
    jnext::dbgkeys::Keymap debug_keys_;
    /// GH #406 - File > Recent Files, carried through collect() untouched.
    QStringList recent_files_;

    // The saved CRT-shader settings, handed back by collect() when this build
    // has no shader controls (a config shared between two builds must not lose
    // them to a build that cannot show them) — the same rule as debug_keys_.
    bool crt_filter_saved_ = false;
    int  crt_initial_choice_ = 0;   ///< the pop-up's value as opened
    bool crt_shader_saved_ = false;
    crt_shader::Style crt_shader_style_saved_ = crt_shader::STYLE_DEFAULT;
#ifdef ENABLE_DEBUGGER
    ShortcutCaptureButton* key_buttons_[jnext::dbgkeys::ACTION_COUNT] = {};
    QLabel* key_message_ = nullptr;
#endif
    /// Combinations the EMULATOR window already answers to. A binding that
    /// collides with one is ACCEPTED — the two windows resolve it
    /// deterministically, each keeping its own — but the user is told exactly
    /// what will happen, which is the part that was missing. Outside the
    /// ENABLE_DEBUGGER guard so the member exists in every build, like
    /// debug_keys_ above.
    std::vector<HostChord> host_chords_;
};
