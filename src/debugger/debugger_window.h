#pragma once

#include "debug/long_address.h"

#include <QDeadlineTimer>
#include <QMainWindow>
#include <QSettings>
#include <optional>
#include "debug/debug_keymap.h"
#include "debug/mem_space.h"
#include "debugger/capability_gate.h"   // epic #486 R1.3
#include "debugger/dock_layout.h"   // GH #377
#include "debugger/window_attach.h"
#include <QHash>
#include <QRect>
#include <string>
#include <utility>
#include <vector>

class BreakpointModel;
class DebuggerManager;
namespace jnext { namespace dbg { class Debugger; } }
class CpuPanel;
class SymbolsPanel;
class DisasmPanel;
class MemoryPanel;
class VideoPanel;
class SpritePanel;
class GraphicsPanel;
class CopperPanel;
class ScriptPanel;
class NextRegPanel;
class AudioPanel;
class WatchPanel;
class BreakpointPanel;
class MmuPanel;
class StackPanel;
class CallStackPanel;
class VariablesPanel;
class SourcePanel;
class QDockWidget;
class QPushButton;
class QSlider;
class QLabel;
class QMenu;
class QToolBar;

/// Separate window that hosts all debugger panels.
/// Closing this window disables the debugger and resumes emulation.
class DebuggerWindow : public QMainWindow {
    Q_OBJECT
public:
    /// `dbg` — the debugger backend the panels read through (GH #278 WP4a-d,
    /// WP5: every panel).
    /// GH #417: `attach_override` (`--set debugger.attached=`) is the attach state for
    /// THIS run. It governs the window, never the file: jnext.conf keeps what it had
    /// until the Attach menu item is toggled (the toggle writes the key at once).
    ///
    /// GH #360: `physical_override` (`--set debugger.physical_addresses=`) likewise
    /// is the address style for THIS run; the file keeps its value until the
    /// Debug > Physical Addresses item is toggled.
    explicit DebuggerWindow(jnext::dbg::Debugger& dbg, QWidget* parent = nullptr,
                            std::optional<bool> attach_override = std::nullopt,
                            std::optional<bool> physical_override = std::nullopt);

    ~DebuggerWindow() override;

    /// GH #360 - the style every panel prints "which memory" in. Physical differs
    /// from Friendly only on a Next (plan D3). Applies to every panel and refreshes.
    jnext::dbg::AddressStyle address_style() const { return address_style_; }
    void set_address_style(jnext::dbg::AddressStyle style);

    /// GH #312: merge a legacy <config-dir>/Debugger.conf into jnext.conf
    /// [debugger] and remove it. Idempotent; true only if it migrated.
    static bool migrate_legacy_config();

    void refresh_panels();

    /// Show why a rewind (Step Back, Frame Back, the slider) was refused, in
    /// this window's status bar, for kRewindRefusalMs; the rewind status line
    /// update_rewind_ui() keeps there does not overwrite it meanwhile.
    void show_rewind_refusal(const QString& msg);
    static constexpr int kRewindRefusalMs = 10000;
    /// A new rewind verb is running: a refusal still on show describes the
    /// previous one, so it goes, and the rewind status line takes the status
    /// bar back.
    void clear_rewind_refusal();

    /// Wire up the debugger manager and create menus/toolbar.
    void set_debugger_manager(DebuggerManager* mgr);

    /// Save window position to QSettings (called before hide/close).
    void save_position();

    /// GH #1 — install the user's debugger key bindings. Safe to call before
    /// or after set_debugger_manager(), and safe to call again whenever
    /// Preferences changes them: it re-derives every shortcut AND every
    /// toolbar label from scratch, so a rebind can never leave a button
    /// advertising a key that no longer works.
    void set_keymap(const jnext::dbgkeys::Keymap& km);

    /// GH #374 - File > Reload Last File forwards to `host` (the emulator window's action) and
    /// mirrors its enabled state. Null disables the item.
    void set_reload_source(QAction* host);
    QAction* reload_action() const { return reload_action_; }

    const jnext::dbgkeys::Keymap& keymap() const { return keymap_; }

    /// Re-attach this window to the right-hand edge of the given main window.
    /// Honours the Window > "Attach to Emulator Window" toggle, stands down
    /// while the main window is fullscreen, and does nothing at all on a
    /// window system that forbids a client positioning its own toplevels
    /// (Wayland) — see src/debugger/window_attach.h. Safe to call on every
    /// move/resize of the main window.
    void position_next_to(QWidget* main_win);

    /// Is the debugger currently set to follow the emulator window?
    bool attach_enabled() const { return attach_enabled_; }

    /// What jnext.conf says (or the last toggle wrote): the Preferences "Sticky
    /// debugger window" box shows this, never the run's `--set` override.
    /// Take over what jnext.conf says now, after another window (the remote session's) changed it.
    void adopt_saved_settings();
    /// The Attach toggle: saves the key, ticks the item, snaps into place or remembers the
    /// detached position. DebuggerManager::set_saved_attach() (Preferences) drives it.
    void set_attach_enabled(bool on);
    /// The saved value read from the file with no window built (default true, the
    /// ctor's); and the write that goes with it. Both use the key the ctor reads.
    static bool read_saved_attach();
    static void write_saved_attach(bool on);

    /// Activate follow-PC in the disassembly panel and the Source tab (every
    /// stop and step, from DebuggerManager::apply_pause_state()).
    void activate_follow_pc();

    /// Update debug action enabled state based on pause state.
    void update_actions(bool is_paused);

    // Panel accessors for signal wiring
    CpuPanel* cpu_panel() { return cpu_panel_; }
    SymbolsPanel* symbols_panel() { return symbols_panel_; }   // GH #366
    DisasmPanel* disasm_panel() { return disasm_panel_; }
    WatchPanel* watch_panel() { return watch_panel_; }
    BreakpointPanel* breakpoint_panel() { return breakpoint_panel_; }
    StackPanel* stack_panel() { return stack_panel_; }
    CallStackPanel* callstack_panel() { return callstack_panel_; }
    VideoPanel* video_panel() { return video_panel_; }   // GH #498
    /// GH #435 - the Variables tab.
    VariablesPanel* variables_panel() { return variables_panel_; }
    NextRegPanel* nextreg_panel() { return nextreg_panel_; }
    MmuPanel* mmu_panel() { return mmu_panel_; }
    SpritePanel* sprite_panel() { return sprite_panel_; }
    GraphicsPanel* graphics_panel() { return graphics_panel_; }
    CopperPanel* copper_panel() { return copper_panel_; }
    AudioPanel* audio_panel() { return audio_panel_; }
    MemoryPanel* memory_panel() { return memory_panel_; }
    /// GH #26 WP5 — the Script tab.
    ScriptPanel* script_panel() { return script_panel_; }
    /// CAP-SRC — the Source tab.
    SourcePanel* source_panel() { return source_panel_; }
    /// GH #26 WP5 — the eight script host-key actions (Alt+1..Alt+8), index
    /// 0..7 for keys 1..8. Not menu items: window-wide shortcuts, the
    /// `run_to_cursor_action_` pattern. Null before set_debugger_manager().
    QAction* script_key_action(int index) const {
        return index >= 0 && index < 8 ? script_key_actions_[index] : nullptr;
    }

    /// Epic #486 R1.3 - test hooks: replace what the facade says (the facade serves only a few
    /// capabilities over a non-local target, so most bits can only be taken away this way), and read
    /// what the window registered and applied.
    void set_capability_view_for_test(std::optional<jnext::dbggate::CapabilityView> v);
    std::vector<std::pair<jnext::dbggate::Surface, QObject*>> gated_for_test() const;
    int capability_applies_for_test() const { return view_applies_; }
    jnext::dbggate::PanelPlaceholder* placeholder_for_test(const QWidget* panel) const;
    const jnext::dbggate::CapabilityView& capability_view() const { return view_; }

    /// GH #498 - is `panel` on show (its dock open and the shown tab of its group, or floating; the
    /// window open)? NOT QWidget::isVisible(): a tabbed-away dock is still isVisible() (GH #377).
    bool panel_on_show(const QWidget* panel) const;

    /// GH #517 - Debug > Remote Target... : the manager's one QAction, added to this window's Debug menu.
    void add_remote_target_action(QAction* action);
    /// GH #517 - the notice of a lost remote link, in the status bar beside the target label: the text, and
    /// the Reconnect and Disconnect buttons. Everything is plain text. An empty text removes it.
    void set_lost_notice(const QString& text);

signals:
    void window_closed();
    /// GH #517 - the lost-link notice's buttons.
    void reconnect_requested();
    void disconnect_requested();
    /// GH #498 - some panel_on_show() answer may have changed. Emitted once per tab switch of a group
    /// (by the dock that became visible), per close and reopen, and per change of floating.
    void panels_on_show_changed();

protected:
    void closeEvent(QCloseEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void changeEvent(QEvent* event) override;   // GH #363
    void resizeEvent(QResizeEvent* event) override;   // GH #360: resumes the opening fit
    void hideEvent(QHideEvent* event) override;       // GH #377: floating panels follow the window
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    // ---- Epic #486 R1.3: greying by capability ----
    // Every enabled-state writer of a gated widget goes through set_state_(): it records the
    // predicate the caller means (paused, a source map, a host action) and applies
    // `enabled = predicate && capability`, with the target's reason as the tooltip while greyed and
    // the widget's own tooltip otherwise. A panel is gated by a placeholder label laid over it.
    struct Gated {
        QObject* w;
        jnext::dbggate::Surface s;
        bool ok;          ///< the last predicate
        QString tip;      ///< the tooltip the widget has when not greyed
        jnext::dbggate::PanelPlaceholder* ph;   ///< non-null when `w` is a panel: gated by this placeholder
    };
    QObject* gate_(jnext::dbggate::Surface s, QObject* w, bool ok = true);
    void gate_panel_(jnext::dbggate::Surface s, QWidget* panel);
    void set_state_(QObject* w, bool ok);
    void set_normal_tip_(QObject* w, const QString& tip);
    void apply_gate_(Gated& g);
    void refresh_capabilities();
    bool placeholdered_(const QWidget* panel) const;
    void refresh_panels_content_();
    /// Epic #486 R1.4: a window over a remote target names it in its title and a permanent status label (every
    /// field through display_text()); a local window is left as it always was.
    void update_target_banner_();
    QLabel* target_label_ = nullptr;
    QMenu*  debug_menu_ = nullptr;
    QWidget* lost_box_ = nullptr;   ///< GH #517: the lost-link notice (label + two buttons), null until first used
    QLabel*  lost_label_ = nullptr;
    std::vector<Gated> gated_;
    jnext::dbggate::CapabilityView view_;
    bool view_applied_ = false;
    int  view_applies_ = 0;
    std::optional<jnext::dbggate::CapabilityView> view_override_;

    void create_panels();
    void create_menus();
    void save_geometry();
    void restore_geometry();
    /// GH #114 — open a DEFAULT-sized window at the size where nothing has to
    /// scroll, when the screen has room for it. Runs off the first show, since
    /// it measures how much panel area the scroll area is currently hiding.
    void grow_default_size_to_natural();
    /// Stop attaching after the window system repeatedly ignored our moves,
    /// and tell the user — visibly, and recoverably.
    void give_up_on_attachment();
    /// `type` is a BreakpointModel::Type: Read, Write or ReadWrite.
    void show_add_data_bp_dialog(int type);
    /// GH #215 — Execute is the ordinary PC breakpoint, reached first; it has
    /// its own dialog title and menu entry.
    void show_add_exec_bp_dialog();
    /// Modal address prompt shared by both of the above: a number or a symbol,
    /// and with a non-null `space` (the Execute dialog; `source_line` then
    /// too) a source line `file:line` as well. A plain address or symbol comes
    /// back in `addr` with the memory that must supply it in `space` (`cpu()`
    /// for a plain address); a source line comes back as its text in
    /// `source_line`, which the model arms at every place it compiled to as one
    /// group. Text that resolves to nothing keeps the dialog open with a
    /// message (a source line's reason, when it has one). Returns false only
    /// when the user cancels.
    bool prompt_bp_address(const QString& title, uint16_t& addr,
                           jnext::dbg::MemSpace* space = nullptr,
                           QString* source_line = nullptr);
    void show_rewind_buffer_size_dialog();
    void update_trace_indicator();
    void update_rewind_ui();
    /// GH #278 — the rewind UI's frame numbering; see debugger_window.cpp.
    uint32_t rewind_position() const;
    void frame_back();
    /// GH #278 WP3 — the backend the manager adapts: the rewind toolbar and
    /// menu, the trace menu and the action greying read it, not the Emulator.
    /// Null only before set_debugger_manager().
    jnext::dbg::Debugger* backend() const;
    /// GH #278 WP4c — the GUI's breakpoints (the manager's), for the
    /// Breakpoints menu. Null only before set_debugger_manager().
    BreakpointModel* breakpoint_model() const;
    /// Export Trace (button and menu): the file dialog, the backend's INS-13
    /// trace_export(), and "Export Failed" when it refuses.
    void export_trace();
    /// GH #1 — push keymap_ onto the actions and the toolbar text.
    void apply_keymap();

    jnext::dbg::Debugger& dbg_;
    DebuggerManager* debugger_mgr_ = nullptr;

    // GH #114 — false once a size restored from the config file is in use, so
    // grow_default_size_to_natural() leaves a deliberately small window alone.
    bool size_is_default_ = true;
    // GH #114 — the opening fit runs once per window, not on every re-show,
    // and re-measures a bounded number of times (see grow_default_size_to_natural).
    bool initial_fit_done_ = false;
    int  initial_fit_passes_ = 0;
    static constexpr int kMaxInitialFitPasses = 4;
    // GH #360 - the width fit (left column of tabs) has its own bound and its own measured response,
    // so it converges whatever share of a widening the splitter gives that column.
    // The size the last fit pass gave the window: a later pass that finds another size knows the user
    // (or anything else) resized it meanwhile, and leaves it alone.
    QSize  fit_set_size_;        // what the last fit pass ASKED for
    QSize  fit_prev_size_;       // the size before that request
    bool   fit_over_ = false;   // the fit is over (the user resized the window, or its grace window ended)
    // A window manager can answer the fit's requests late and out of order (the map answers the first,
    // pre-map request with the size from before it; openbox applies the first request after later ones).
    // For the fit's own lifetime, every size it asked for, or started a pass from, is its own: a resize
    // to one of them is the manager's answer, not the user's, and the current request is asked again
    // (bounded). Any other size is the user's and ends the fit. The fit has an explicit end: kFitGraceMs
    // after the last pass started (late answers land 150-350 ms after their request under load), the
    // fit is over, these sizes are forgotten and every size is the user's.
    std::vector<QSize> fit_sizes_;
    int    fit_echoes_ = 0;
    static constexpr int kMaxFitEchoes = 6;
    static constexpr int kFitGraceMs = 1000;
    unsigned fit_generation_ = 0;
    int    fit_passes_queued_ = 0;   // fit passes queued and not yet run; the grace timer waits for them
    void queue_fit_pass_();
    void end_fit_();
    bool   fit_known_size_(const QSize& s) const;
    int    initial_fit_width_passes_ = 0;
    // GH #377: the panels whose minimum width the fit raised to their sizeHint (end_fit_() restores it).
    static constexpr int kLeftColumnMinWidth = 380;
    static constexpr int kRightColumnWidth = 250;
    std::vector<std::pair<QWidget*, int>> fit_raised_;   // the panel, and the minimum width it had
    static constexpr int kMaxWidthFitPasses = 8;
    // GH #363 — one queued refresh_panels() per palette change (changeEvent).
    bool palette_refresh_queued_ = false;

    // GH #377 - dockable panels. The panels live in `dock_host_`, an inner QMainWindow (Qt::Widget)
    // that is the widget of the central QScrollArea (GH #114: docks cannot sit inside a scroll area of
    // the window that owns them, and docks on THIS window would make its minimum the sum of theirs).
    // Its central widget is the Disassembly box; every other panel is the widget of a QDockWidget,
    // `docks_`, in src/debugger/dock_layout.h's kPanelIds order.
    QMainWindow* dock_host_ = nullptr;
    std::vector<QDockWidget*> docks_;
    // Floating panels hidden because this window was (a floating dock is a window of its own and
    // Qt leaves it on screen): shown again with it, and saved as floating rather than closed.
    QHash<QDockWidget*, QRect> parked_floats_;
    // The layout text applied last, written back until the window has been shown once (before that
    // the docks hold no real geometry to capture).
    std::string layout_text_;
    bool shown_once_ = false;
    jnext::dock::Layout pending_sizes_;
    bool sizes_pending_ = false;
    /// Raise a panel: reopen it when closed, make it its group's shown tab, and bring a floating one up.
    void raise_panel(QWidget* panel);
    jnext::dock::Layout capture_layout() const;
    /// Arrange the docks as `layout` says (complete()d first), docking every floating panel and
    /// reopening every closed one that it does not name as such.
    void apply_layout(const jnext::dock::Layout& layout);
    /// The sizes a layout carries; only meaningful once the host has been laid out.
    void apply_dock_sizes();
    void reset_layout();
    void place_floating(QDockWidget* d, const QRect& r);
    void tune_tab_bars();
    void size_hidden_tabs();
    bool tab_bars_tune_queued_ = false;
    bool applying_layout_ = false;   // apply_layout() running: the on-show change is announced once, at its end
    /// What the left dock area's panels still lack in width (GH #360); the group's shown dock in `shown`.
    int left_column_lacking(QDockWidget** shown) const;
    QDockWidget* shown_dock_of(QDockWidget* d) const;
    /// Height of the tab bar of `d`'s group (0 when it is alone): the area's size counts it, the dock's does not.
    int tab_bar_height_of(QDockWidget* d) const;

    // Panels
    CpuPanel* cpu_panel_ = nullptr;
    SymbolsPanel* symbols_panel_ = nullptr;
    DisasmPanel* disasm_panel_ = nullptr;
    MemoryPanel* memory_panel_ = nullptr;
    VideoPanel* video_panel_ = nullptr;
    SpritePanel* sprite_panel_ = nullptr;
    GraphicsPanel* graphics_panel_ = nullptr;
    CopperPanel* copper_panel_ = nullptr;
    NextRegPanel* nextreg_panel_ = nullptr;
    AudioPanel* audio_panel_ = nullptr;
    WatchPanel* watch_panel_ = nullptr;
    BreakpointPanel* breakpoint_panel_ = nullptr;
    MmuPanel* mmu_panel_ = nullptr;
    StackPanel* stack_panel_ = nullptr;
    CallStackPanel* callstack_panel_ = nullptr;
    VariablesPanel* variables_panel_ = nullptr;
    SourcePanel* source_panel_ = nullptr;
    ScriptPanel* script_panel_ = nullptr;   // GH #26 WP5
    QAction* script_key_actions_[8] = {};    // GH #26 WP5

    // Issue #39 — window attachment. `attach_enabled_` is the user's toggle,
    // persisted alongside the window size. `attach_supported_` says whether the
    // window system honours a client-issued move: seeded from the platform name
    // at construction (false on Wayland) and then CORRECTED BY MEASUREMENT — a
    // move that is repeatedly ignored latches it false, because the platform
    // name alone proved not to be trustworthy (an XWayland "xcb" session drops
    // moves exactly like native Wayland). When false, no move is attempted,
    // since it would be silently dropped.
    //
    // The two are independent on purpose. A MEASURED give-up clears
    // `attach_supported_` and leaves the menu item ENABLED (re-ticking it
    // retries from a clean slate) and leaves `attach_enabled_` — the persisted
    // preference — untouched. Only a platform that cannot position windows at
    // all disables the item, because there a retry is guaranteed to fail.
    bool     attach_enabled_ = true;
    // GH #417: what jnext.conf says (or the last toggle wrote). attach_enabled_ is what
    // this run does; they differ only while a command-line override is in force.
    bool     attach_saved_ = true;
    bool     attach_supported_ = true;
    // Set when the PLATFORM NAME says positioning is impossible (Wayland).
    // Distinct from attach_supported_: a platform-blocked backend can never
    // work, so its menu item stays permanently disabled, whereas a merely
    // MEASURED give-up is recoverable by re-enabling the toggle.
    bool     attach_platform_blocked_ = false;
    QAction* attach_action_ = nullptr;
    QAction* reload_action_ = nullptr;   // GH #374
    QMetaObject::Connection reload_trigger_conn_, reload_enable_conn_;
    // Sequences the deferred landing checks and counts consecutive misses.
    // Pure logic, unit-tested in test/debugger/window_attach_test.cpp.
    jnext::AttachMoveTracker attach_tracker_;

    // GH #360 - Debug > Physical Addresses. `physical_saved_` is what jnext.conf says (or
    // the last toggle wrote); `address_style_` is what this run does; they differ only
    // while a command-line override is in force.
    void apply_address_style();
    jnext::dbg::AddressStyle address_style_ = jnext::dbg::AddressStyle::Friendly;
    bool     physical_saved_ = false;
    QAction* physical_action_ = nullptr;

    // Trace toolbar state
    QPushButton* trace_toggle_btn_ = nullptr;
    QAction* trace_enable_action_ = nullptr;
    // GH #388 - Debug > Coverage > Enable Coverage; sync_coverage_action() mirrors the backend.
    QAction* coverage_enable_action_ = nullptr;
    void sync_coverage_action();

    // GH #1 — the user's key bindings. Defaults until set_keymap() says
    // otherwise, so a DebuggerWindow built without a config behaves exactly
    // as it did before this existed.
    jnext::dbgkeys::Keymap keymap_;

    // Menu bar actions (owned by this window)
    QAction* run_action_ = nullptr;
    QAction* pause_action_ = nullptr;
    QAction* step_into_action_ = nullptr;
    QAction* step_over_action_ = nullptr;
    QAction* step_out_action_ = nullptr;
    QAction* step_back_action_ = nullptr;
    // GH #337 Debug > Source; enabled by SourcePanel::steps_available().
    QAction* source_into_action_ = nullptr;
    QAction* source_over_action_ = nullptr;
    QAction* source_out_action_ = nullptr;
    QAction* source_back_action_ = nullptr;
    QAction* source_reverse_action_ = nullptr;
    QAction* source_open_action_ = nullptr;   // GH #480
    QAction* frame_back_action_ = nullptr;
    QAction* run_to_eof_action_ = nullptr;
    QAction* run_to_int_action_ = nullptr;
    QAction* run_to_eosl_action_ = nullptr;
    QAction* trace_export_action_ = nullptr;
    /// GH #1 — "Run to Cursor" as a bindable window command. Deliberately NOT
    /// in any menu: the disassembly panel's Enter key and its "Run to Here"
    /// context entry are how it is discovered, and adding a menu item would
    /// change the menu shape that debugger_accel_test pins. Unbound by
    /// default, so it does nothing until the user binds it.
    QAction* run_to_cursor_action_ = nullptr;
    /// GH #366 - Follow, Back and Forward, window commands like Run to Cursor, listed in the Go menu;
    /// the keys come from apply_keymap(). They act on the
    /// Source tab when its text has the focus, else on the Disassembly.
    QAction* follow_action_ = nullptr;
    QAction* back_action_ = nullptr;
    QAction* forward_action_ = nullptr;
    /// Back and Forward are enabled per the focused view's history.
    void update_nav_actions();
    /// Show `addr` in the Memory panel and raise its tab.
    void show_in_memory(uint16_t addr);
    bool source_has_focus() const;
    QAction* rewind_enable_action_ = nullptr;

    // GH #1 — toolbar buttons whose captions or tooltips quote a key. They are
    // members because a rebind has to rewrite them; a button that still says
    // "F5: Continue" after F5 stopped being Continue is a lie the user cannot
    // see through.
    QPushButton* export_trace_btn_ = nullptr;
    QPushButton* continue_btn_     = nullptr;
    QPushButton* frame_back_btn_   = nullptr;
    QPushButton* step_back_btn_    = nullptr;
    QPushButton* step_into_btn_    = nullptr;
    QPushButton* step_over_btn_    = nullptr;
    QPushButton* step_out_btn_     = nullptr;
    QPushButton* run_to_eosl_btn_  = nullptr;
    QPushButton* run_to_eof_btn_   = nullptr;
    QPushButton* break_btn_        = nullptr;

    // Rewind toolbar (second bottom toolbar, shown when rewind buffer has data)
    QToolBar* rewind_toolbar_ = nullptr;
    QSlider*  rewind_slider_ = nullptr;
    QLabel*   rewind_frame_label_ = nullptr;
    QPushButton* rewind_jump_btn_ = nullptr;
    bool      rewind_slider_dragging_ = false;
    /// While a rewind refusal is on show (show_rewind_refusal()), the rewind
    /// status line leaves the status bar alone.
    QDeadlineTimer rewind_refusal_until_{0};

    // Frame count used by the live Enable Rewind toggle (Task 27 A1b).
    // Remembers the last size applied via the Rewind Buffer Size... dialog
    // within this session; defaults to the pre-A1 CLI default of 500.
    int       last_rewind_frames_ = 500;
};
