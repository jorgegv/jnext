#include "debugger/debugger_window.h"
#include <QApplication>
#include "gui/host_shortcuts.h"   // GH #403
#include "qt/menu_bar_alt_nav_qt.h"   // GH #268
#include "qt/debug_keymap_qt.h"
#include "qt/palette_tint_qt.h"     // GH #363
#include "debugger/cpu_panel.h"
#include "debugger/disasm_panel.h"
#include "debugger/memory_panel.h"
#include "debugger/video_panel.h"
#include "debugger/sprite_panel.h"
#include "debugger/graphics_panel.h"
#include "debugger/copper_panel.h"
#include "debugger/script_panel.h"
#include "debugger/nextreg_panel.h"
#include "debugger/audio_panel.h"
#include "debugger/watch_panel.h"
#include "debugger/breakpoint_panel.h"
#include "debugger/mmu_panel.h"
#include "debugger/stack_panel.h"
#include "debugger/callstack_panel.h"
#include "debugger/variables_panel.h"
#include "debugger/source_panel.h"
#include "debugger/symbols_panel.h"

#include "debugger/debugger_manager.h"
#include "debug/debugger.h"
#include "debugger/window_attach.h"
#include "platform/config_keys.h"

#include <algorithm>
#include <cmath>
#include <QCloseEvent>
#include <QGuiApplication>
#include <QScreen>
#include <QTimer>
#include <QToolBar>
#include <QMenuBar>
#include <QPushButton>
#include <QLabel>
#include <QPainter>
#include <QSettings>
#include <QDataStream>
#include <QFile>
#include <QFileInfo>
#include <QSplitter>
#include <QScrollArea>
#include <QStyle>
#include <QTabWidget>
#include <QVBoxLayout>
#include <QGroupBox>
#include <QFileDialog>
#include <QMessageBox>
#include <QDialog>
#include <QDockWidget>
#include <QPointer>
#include <QTabBar>
#include <QFormLayout>
#include <QLineEdit>
#include <QDialogButtonBox>
#include <QSlider>
#include <QStatusBar>
#include <QSpinBox>
#include <QSignalBlocker>
#include <QDir>

using jnext::dbggate::Surface;

namespace {

// GH #417: the [debugger] key names live in platform/config_keys.h.
QString config_key(config_keys::KeyId id) {
    return QString::fromStdString(config_keys::path(id));
}

// Debugger window geometry lives in the [debugger] section of the main GUI
// config, ~/.jnext/jnext.conf (see src/gui/app_config.cpp): a plain INI file
// rather than the platform default (~/.config/JNEXT/...), so all of jnext's
// state sits in ONE file (GH #312). Older versions kept it in a separate
// Debugger.conf; migrate_legacy_config() folds that in.
// JNEXT_CONFIG_DIR overrides the directory (matches AppConfig) for test
// isolation.
QString jnext_config_dir() {
    QString dir = qEnvironmentVariable("JNEXT_CONFIG_DIR");
    if (dir.isEmpty())
        dir = QDir::homePath() + QStringLiteral("/.jnext");
    return dir;
}
QString debugger_config_path() {
    return jnext_config_dir() + QStringLiteral("/jnext.conf");
}
QString legacy_debugger_config_path() {
    return jnext_config_dir() + QStringLiteral("/Debugger.conf");
}

// "W, H" as QSettings writes a two-element QStringList; false unless it is
// exactly two integers. (Older versions stored a QDataStream blob.)
bool read_int_pair(const QVariant& v, int& a, int& b) {
    const QStringList l = v.toStringList();
    if (l.size() != 2) return false;
    bool ok_a = false, ok_b = false;
    a = l[0].trimmed().toInt(&ok_a);
    b = l[1].trimmed().toInt(&ok_b);
    return ok_a && ok_b;
}

// GH #377: the layout is plain text with no comma, but a hand-edited value may contain one, and QSettings
// then hands it back as a QStringList whose toString() is "": join it back (app_config.cpp's ini_text()).
QString layout_text_of(const QVariant& v) {
    if (v.userType() == QMetaType::QStringList) return v.toStringList().join(QLatin1Char(','));
    return v.toString();
}

Qt::DockWidgetArea qt_area(jnext::dock::Area a) {
    switch (a) {
    case jnext::dock::Area::Left:   return Qt::LeftDockWidgetArea;
    case jnext::dock::Area::Right:  return Qt::RightDockWidgetArea;
    case jnext::dock::Area::Top:    return Qt::TopDockWidgetArea;
    case jnext::dock::Area::Bottom: return Qt::BottomDockWidgetArea;
    }
    return Qt::LeftDockWidgetArea;
}

bool dock_area_of(Qt::DockWidgetArea a, jnext::dock::Area& out) {
    switch (a) {
    case Qt::LeftDockWidgetArea:   out = jnext::dock::Area::Left;   return true;
    case Qt::RightDockWidgetArea:  out = jnext::dock::Area::Right;  return true;
    case Qt::TopDockWidgetArea:    out = jnext::dock::Area::Top;    return true;
    case Qt::BottomDockWidgetArea: out = jnext::dock::Area::Bottom; return true;
    default: return false;
    }
}

/// The area a panel has in the default layout: where a closed or floating panel is parked, and where
/// it comes back to in a new session.
jnext::dock::Area default_area_of(const std::string& id) {
    const jnext::dock::Layout d = jnext::dock::default_layout();
    for (const auto& ln : d.lines)
        for (const auto& g : ln.groups)
            for (const auto& t : g.tabs)
                if (t == id) return ln.area;
    return jnext::dock::Area::Left;
}

int clamp_int(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

// GH #114 — the size the debugger opens at when nothing is saved. Unchanged
// from before the issue: a user with room must see exactly what they saw.
constexpr int kDefaultWidth  = 1170;
constexpr int kDefaultHeight = 900;

// Floor for a size read back from the config file. Not a usability minimum
// (the window may legitimately be tiny now — that is the whole point of the
// issue); purely a sanity gate against a corrupt or truncated entry.
constexpr int kSaneMinWidth  = 200;
constexpr int kSaneMinHeight = 150;

jnext::AttachRect to_attach_rect(const QRect& r) {
    return jnext::AttachRect{r.x(), r.y(), r.width(), r.height()};
}

/// Work area of the screen `w` is on (falling back to the primary screen for a
/// window that has not been shown yet). An empty rect when Qt knows of no
/// screen at all — the clamp helpers treat that as "do not clamp".
jnext::AttachRect work_area_of(const QWidget* w) {
    const QScreen* scr = w->screen() ? w->screen() : QGuiApplication::primaryScreen();
    return scr ? to_attach_rect(scr->availableGeometry()) : jnext::AttachRect{};
}

/// Height the window manager will add above the client area for the title bar.
/// resize() sizes the CLIENT area but it is the FRAME that has to fit on the
/// screen, and PM_TitleBarHeight is the only decoration metric available before
/// the window has been mapped.
int title_bar_height(const QWidget* w) {
    return w->style()->pixelMetric(QStyle::PM_TitleBarHeight, nullptr, w);
}
} // namespace

DebuggerWindow::DebuggerWindow(jnext::dbg::Debugger& dbg, QWidget* parent,
                               std::optional<bool> attach_override,
                               std::optional<bool> physical_override)
    : QMainWindow(parent)
    , dbg_(dbg)
{
    setWindowTitle(tr("JNEXT Debugger"));
    create_panels();

    // GH #114: no hard minimum width. The panel area scrolls (see
    // create_panels), so the window may be shrunk to whatever the menu bar and
    // the button bar need, and the panels are panned instead of cut off.
    const jnext::AttachRect work = work_area_of(this);
    const int deco_h = title_bar_height(this);

    // Issue #39: first gate on whether this window may position itself. On
    // Wayland a client cannot place its own toplevel (xdg-shell has no such
    // request) and Qt drops the move silently, so attachment is not merely off
    // there — it is impossible, and the menu says so rather than offering a
    // switch that does nothing. This is only a SEED: position_next_to() also
    // measures whether moves actually land and latches this false if they do
    // not, which is what catches backends that claim to support positioning and
    // then ignore it anyway.
    attach_platform_blocked_ = !jnext::platform_supports_window_positioning(
        QGuiApplication::platformName().toUtf8().constData());
    attach_supported_ = !attach_platform_blocked_;

    migrate_legacy_config();
    QSettings settings(debugger_config_path(), QSettings::IniFormat);

    // Restore saved size. Position is restored only when the window is NOT
    // attached — an attached window's position is derived from the emulator
    // window, so restoring one would just be overwritten on the first move.
    int want_w = kDefaultWidth;
    int want_h = kDefaultHeight;
    int w = 0, h = 0;
    if (read_int_pair(settings.value(config_key(config_keys::KeyId::DebuggerSize)), w, h)) {
        // GH #114: any sane saved size is honoured, not just one at least as
        // wide as the old 1170 minimum — deliberately shrinking the window and
        // having it come back that way is the point of the issue.
        if (w >= kSaneMinWidth && h >= kSaneMinHeight) {
            want_w = w;
            want_h = h;
            size_is_default_ = false;
        }
    }
    // GH #114: and whichever size that is — default or saved — is clamped to
    // the screen. A geometry saved on a large monitor and restored on a small
    // one is the back door through which the unreachable window returns.
    const jnext::WindowSize fit =
        jnext::clamp_window_size_to_screen(want_w, want_h, work, deco_h);
    resize(fit.w, fit.h);

    // GH #377: the panel layout; a missing, corrupt or foreign-version value is the default one.
    {
        const std::string text =
            layout_text_of(settings.value(config_key(config_keys::KeyId::DebuggerLayout))).toStdString();
        const auto parsed = jnext::dock::parse(text);
        apply_layout(parsed ? *parsed : jnext::dock::default_layout());
    }

    attach_saved_   = settings.value(config_key(config_keys::KeyId::DebuggerAttached), true).toBool();
    attach_enabled_ = attach_override.value_or(attach_saved_);


    physical_saved_ = settings.value(config_key(config_keys::KeyId::DebuggerPhysicalAddresses), false).toBool();
    address_style_  = physical_override.value_or(physical_saved_) ? jnext::dbg::AddressStyle::Physical
                                                                  : jnext::dbg::AddressStyle::Friendly;
    apply_address_style();

    if (!attach_enabled_ || !attach_supported_) {
        // Detached (by choice or by platform): honour the saved position so a
        // debugger deliberately parked on a second monitor comes back there.
        int x = 0, y = 0;
        if (read_int_pair(settings.value(config_key(config_keys::KeyId::DebuggerPosition)), x, y)) {
            // Only accept a position that still lands on a screen that exists —
            // a monitor may have been unplugged since it was saved, and an
            // unreachable debugger window is precisely what this issue forbids.
            for (const QScreen* s : QGuiApplication::screens()) {
                const QRect avail = s->availableGeometry();
                if (avail.contains(QPoint(x, y))) {
                    // GH #114: an on-screen top-left is not enough — the window
                    // restored onto a smaller monitor can still hang off the
                    // right or the bottom, taking the button bar with it. Pull
                    // it fully inside that screen's work area.
                    const jnext::AttachPlacement p = jnext::clamp_window_to_work_area(
                        x, y, width(), height(), to_attach_rect(avail), deco_h);
                    if (p.reposition)
                        move(p.x, p.y);
                    break;
                }
            }
        }
    }
}

// GH #498 - see the declaration. GH #377: the panels are docks. A closed dock is not on show, a floating
// one is, a docked one is when it is the shown tab of its group (a tabbed-away dock is still isVisible()
// to Qt, so its tab bar is asked, through shown_dock_of()). The Disassembly, the central widget, is on
// show with the window.
bool DebuggerWindow::panel_on_show(const QWidget* panel) const {
    if (!panel || !isVisible()) return false;
    if (placeholdered_(panel)) return false;   // epic #486 R1.3: a panel showing its reason asks for no data
    for (QDockWidget* d : docks_) {
        if (d->widget() != panel) continue;
        if (d->isHidden()) return false;
        if (d->isFloating()) return true;
        return shown_dock_of(d) == d;
    }
    return true;
}

// GH #377/#498: the docks hide (and say so) while this window's children are deleted, after its own members
// are gone; their visibility signals must not reach a half-destroyed window.
DebuggerWindow::~DebuggerWindow() {
    for (QDockWidget* d : docks_) d->disconnect(this);
}

void DebuggerWindow::closeEvent(QCloseEvent* event) {
    // Task 60e: window_closed() runs DebuggerManager::set_enabled(false)
    // synchronously (direct connection), which auto-resumes the machine. That
    // path is gated — if the user declines to resume a corrupt machine the
    // debugger stays enabled. Detect that via is_enabled() and keep this window
    // OPEN (ignore the close) rather than hiding a still-live debugger.
    emit window_closed();
    if (debugger_mgr_ && debugger_mgr_->is_enabled()) {
        event->ignore();
        return;
    }
    save_geometry();
    event->accept();
}

void DebuggerWindow::set_debugger_manager(DebuggerManager* mgr) {
    debugger_mgr_ = mgr;
    if (script_panel_ && mgr) script_panel_->set_host(mgr->script_host());   // GH #26 WP5
    if (source_panel_ && mgr) {
        connect(source_panel_, &SourcePanel::step_into_requested,
                mgr, &DebuggerManager::on_source_step_into);
        connect(source_panel_, &SourcePanel::step_over_requested,
                mgr, &DebuggerManager::on_source_step_over);
        connect(source_panel_, &SourcePanel::step_out_requested,
                mgr, &DebuggerManager::on_source_step_out);
        connect(source_panel_, &SourcePanel::step_back_requested,
                mgr, &DebuggerManager::on_source_step_back);
        connect(source_panel_, &SourcePanel::reverse_continue_requested,
                mgr, &DebuggerManager::on_source_reverse_continue);
        connect(source_panel_, &SourcePanel::load_sld_requested,
                mgr, &DebuggerManager::on_load_sld);
        connect(source_panel_, &SourcePanel::load_symbols_requested,
                mgr, &DebuggerManager::on_load_nextbuild_memory);
    }

    // GH #360: the GUI's breakpoint model exists from here on.
    apply_address_style();

    // Create the menu bar with debug actions.
    create_menus();

    // Create the debug controls toolbar at the bottom.
    // Layout: F2:Trace(ball) | Export Trace | --> | Continue | Single Step | Step Over | Step Out | Break |
    auto* toolbar = new QToolBar(tr("Debug Controls"), this);
    toolbar->setMovable(false);

    // F2: Trace On/Off toggle with integrated ball icon
    trace_toggle_btn_ = new QPushButton(this);
    update_trace_indicator();
    connect(trace_toggle_btn_, &QPushButton::clicked, this, [this]() {
        jnext::dbg::Debugger* dbg = backend();
        if (!dbg) return;
        const bool new_state = !dbg->trace_enabled();   // INS-13
        dbg->set_trace_enabled(new_state);
        if (trace_enable_action_)
            trace_enable_action_->setChecked(new_state);
        update_trace_indicator();
        // Step Back's enabled-state is gated on the trace (Task 27 A1b) —
        // refresh it now rather than waiting for the next pause/step.
        update_actions(dbg->state().paused);
    });
    toolbar->addWidget(trace_toggle_btn_);
    gate_(Surface::TraceCmd, trace_toggle_btn_);

    // F3: Export Trace. Caption set by apply_keymap() at the end of this
    // function — it quotes a key, so it must follow the binding (GH #1).
    export_trace_btn_ = new QPushButton(this);
    connect(export_trace_btn_, &QPushButton::clicked, this, [this]() {
        export_trace();
    });
    toolbar->addWidget(export_trace_btn_);
    gate_(Surface::TraceCmd, export_trace_btn_);

    // Spacer to push execution controls to the right
    auto* spacer = new QWidget(this);
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    toolbar->addWidget(spacer);

    // Execution controls on the right
    continue_btn_ = new QPushButton(this);
    connect(continue_btn_, &QPushButton::clicked, mgr, &DebuggerManager::on_run);
    toolbar->addWidget(continue_btn_);
    gate_(Surface::Run, continue_btn_);

    frame_back_btn_ = new QPushButton(tr("|\u25C4 Frame Back"), this);
    connect(frame_back_btn_, &QPushButton::clicked, this, &DebuggerWindow::frame_back);
    toolbar->addWidget(frame_back_btn_);
    gate_(Surface::RewindCmd, frame_back_btn_);

    step_back_btn_ = new QPushButton(tr("\u25C4 Step Back"), this);
    connect(step_back_btn_, &QPushButton::clicked, mgr, &DebuggerManager::on_step_back);
    toolbar->addWidget(step_back_btn_);
    gate_(Surface::RewindCmd, step_back_btn_);

    step_into_btn_ = new QPushButton(this);
    connect(step_into_btn_, &QPushButton::clicked, mgr, &DebuggerManager::on_step_into);
    toolbar->addWidget(step_into_btn_);
    gate_(Surface::Step, step_into_btn_);

    step_over_btn_ = new QPushButton(this);
    connect(step_over_btn_, &QPushButton::clicked, mgr, &DebuggerManager::on_step_over);
    toolbar->addWidget(step_over_btn_);
    gate_(Surface::Step, step_over_btn_);

    step_out_btn_ = new QPushButton(this);
    connect(step_out_btn_, &QPushButton::clicked, mgr, &DebuggerManager::on_step_out);
    toolbar->addWidget(step_out_btn_);
    gate_(Surface::Step, step_out_btn_);

    run_to_eosl_btn_ = new QPushButton(tr("Run to EOSL"), this);
    connect(run_to_eosl_btn_, &QPushButton::clicked, mgr, &DebuggerManager::on_run_to_eosl);
    toolbar->addWidget(run_to_eosl_btn_);
    gate_(Surface::CycleExact, run_to_eosl_btn_);

    run_to_eof_btn_ = new QPushButton(tr("Run to EOF"), this);
    connect(run_to_eof_btn_, &QPushButton::clicked, mgr, &DebuggerManager::on_run_to_eof);
    toolbar->addWidget(run_to_eof_btn_);
    gate_(Surface::CycleExact, run_to_eof_btn_);

    break_btn_ = new QPushButton(this);
    connect(break_btn_, &QPushButton::clicked, mgr, &DebuggerManager::on_pause);
    toolbar->addWidget(break_btn_);
    gate_(Surface::Pause, break_btn_);

    addToolBar(Qt::BottomToolBarArea, toolbar);

    // --- Rewind slider toolbar (second bottom toolbar, initially hidden) ---
    rewind_toolbar_ = new QToolBar(tr("Rewind"), this);
    rewind_toolbar_->setMovable(false);

    auto* rewind_label = new QLabel(tr("  \u23EE Rewind - Frame: "), this);
    rewind_toolbar_->addWidget(rewind_label);

    rewind_slider_ = new QSlider(Qt::Horizontal, this);
    rewind_slider_->setMinimumWidth(300);
    rewind_slider_->setToolTip(tr("Drag to select a frame to rewind to"));
    connect(rewind_slider_, &QSlider::sliderPressed, this, [this]() {
        rewind_slider_dragging_ = true;
    });
    connect(rewind_slider_, &QSlider::sliderMoved, this, [this](int value) {
        if (rewind_frame_label_)
            rewind_frame_label_->setText(tr("Frame %1").arg(value));
    });
    connect(rewind_slider_, &QSlider::sliderReleased, this, [this]() {
        rewind_slider_dragging_ = false;
        // Trigger rewind immediately on release (no need to press Jump Here separately).
        if (debugger_mgr_)
            debugger_mgr_->on_rewind_to_frame(
                static_cast<uint32_t>(rewind_slider_->value()));
    });
    rewind_toolbar_->addWidget(rewind_slider_);
    gate_(Surface::RewindCmd, rewind_slider_);

    rewind_frame_label_ = new QLabel(tr("---"), this);
    rewind_frame_label_->setMinimumWidth(120);
    rewind_toolbar_->addWidget(rewind_frame_label_);

    rewind_jump_btn_ = new QPushButton(tr("Jump Here"), this);
    connect(rewind_jump_btn_, &QPushButton::clicked, this, [this]() {
        if (!debugger_mgr_ || !rewind_slider_) return;
        uint32_t frame = static_cast<uint32_t>(rewind_slider_->value());
        debugger_mgr_->on_rewind_to_frame(frame);
    });
    rewind_toolbar_->addWidget(rewind_jump_btn_);
    gate_(Surface::RewindCmd, rewind_jump_btn_);

    rewind_toolbar_->setVisible(false);
    addToolBar(Qt::BottomToolBarArea, rewind_toolbar_);

    // GH #1 — last, because it writes both the actions' shortcuts (created in
    // create_menus() above) and the toolbar captions (created just above).
    apply_keymap();
    refresh_capabilities();
}

void DebuggerWindow::set_reload_source(QAction* host) {
    // GH #374: the emulator window's Reload Last File. Forward the trigger, mirror the enabled state.
    QObject::disconnect(reload_trigger_conn_);
    QObject::disconnect(reload_enable_conn_);
    if (!host) {
        set_state_(reload_action_, false);
        return;
    }
    reload_trigger_conn_ = connect(reload_action_, &QAction::triggered, host, &QAction::trigger);
    reload_enable_conn_  = connect(host, &QAction::changed, reload_action_,
                                   [this, host]() { set_state_(reload_action_, host->isEnabled()); });
    set_state_(reload_action_, host->isEnabled());
}

void DebuggerWindow::set_keymap(const jnext::dbgkeys::Keymap& km) {
    keymap_ = km;
    apply_keymap();
}

void DebuggerWindow::apply_keymap() {
    using namespace jnext::dbgkeys;

    // Safe before set_debugger_manager(): every pointer below may still be
    // null, which is the state a DebuggerWindow is in between construction and
    // wiring — and MainWindow applies the saved keymap in that window.
    auto bind = [this](QAction* a, Action id) {
        if (a) a->setShortcut(to_key_sequence(keymap_.combo(id)));
    };
    bind(run_action_,           Action::Run);
    bind(pause_action_,         Action::Pause);
    bind(step_into_action_,     Action::StepInto);
    bind(step_over_action_,     Action::StepOver);
    bind(step_out_action_,      Action::StepOut);
    bind(step_back_action_,     Action::StepBack);
    bind(frame_back_action_,    Action::FrameBack);
    bind(run_to_cursor_action_, Action::RunToCursor);
    bind(run_to_eof_action_,    Action::RunToEof);
    bind(run_to_eosl_action_,   Action::RunToEosl);
    bind(run_to_int_action_,    Action::RunToInterrupt);
    bind(trace_enable_action_,  Action::TraceToggle);
    bind(trace_export_action_,  Action::TraceExport);
    bind(source_into_action_,    Action::SourceStepInto);
    bind(source_over_action_,    Action::SourceStepOver);
    bind(source_out_action_,     Action::SourceStepOut);
    bind(source_back_action_,    Action::SourceStepBack);
    bind(source_reverse_action_, Action::SourceReverseContinue);
    bind(follow_action_,         Action::Follow);       // GH #366
    bind(back_action_,           Action::GoBack);
    bind(forward_action_,        Action::GoForward);

    // The captions. "F5: Continue" is "<key>: <name>" with the key dropped
    // when the action is unbound — so the default keymap reproduces exactly
    // the strings this toolbar has always shown.
    auto caption = [this](QPushButton* b, Action id, const QString& name) {
        if (!b) return;
        const Combo& c = keymap_.combo(id);
        b->setText(c.bound()
                       ? QStringLiteral("%1: %2")
                             .arg(QString::fromStdString(render_combo(c)), name)
                       : name);
    };
    caption(trace_toggle_btn_, Action::TraceToggle, tr("Trace"));
    caption(export_trace_btn_, Action::TraceExport, tr("Export Trace"));
    caption(continue_btn_,     Action::Run,         tr("Continue"));
    caption(step_into_btn_,    Action::StepInto,    tr("Single Step"));
    caption(step_over_btn_,    Action::StepOver,    tr("Step Over"));
    caption(step_out_btn_,     Action::StepOut,     tr("Step Out"));
    caption(break_btn_,        Action::Pause,       tr("Break"));

    // The four buttons that name their key in the TOOLTIP instead, because
    // their captions are icons or abbreviations.
    auto tip = [this](QPushButton* b, Action id, const QString& text) {
        if (!b) return;
        const Combo& c = keymap_.combo(id);
        set_normal_tip_(b, c.bound()
                               ? QStringLiteral("%1 (%2)")
                                     .arg(text, QString::fromStdString(render_combo(c)))
                               : text);
    };
    tip(frame_back_btn_,  Action::FrameBack, tr("Rewind to previous frame"));
    tip(step_back_btn_,   Action::StepBack,  tr("Step back one instruction"));
    tip(run_to_eosl_btn_, Action::RunToEosl, tr("Run to End of Scan Line"));
    tip(run_to_eof_btn_,  Action::RunToEof,  tr("Run to End of Frame"));

    // The rewind status line quotes the resume key too (update_rewind_ui()).
    update_rewind_ui();
}

void DebuggerWindow::showEvent(QShowEvent* event) {
    QMainWindow::showEvent(event);
    shown_once_ = true;
    // GH #377: the floating panels that went away with the window come back with it.
    const QHash<QDockWidget*, QRect> parked = parked_floats_;
    parked_floats_.clear();
    for (auto it = parked.begin(); it != parked.end(); ++it)
        place_floating(it.key(), it.value());
    if (initial_fit_done_)
        return;
    initial_fit_done_ = true;
    // The sizes a saved layout carries only apply to a laid-out host; queued before the fit pass so the
    // fit measures them.
    QTimer::singleShot(0, this, [this]() { if (sizes_pending_) apply_dock_sizes(); size_hidden_tabs(); });
    // Queued, not immediate: the scroll range this reads is only correct once
    // the shown window has been laid out.
    queue_fit_pass_();
}

// GH #377: a floating panel is a window of its own and Qt leaves it on screen when this one goes
// away (measured), so it goes with it and is remembered in parked_floats_.
void DebuggerWindow::hideEvent(QHideEvent* event) {
    QMainWindow::hideEvent(event);
    for (QDockWidget* d : docks_) {
        if (d->isFloating() && !d->isHidden()) {
            parked_floats_.insert(d, d->geometry());
            d->hide();
        }
    }
}

// GH #363 — a light/dark switch while the window is open. Painted panels pick
// the new palette up on their next paint; table cell backgrounds and the flag
// labels' colours are set when a panel refreshes, so refresh them now rather
// than leave them in the old scheme until the next step. Queued: the window
// hears of the change before its children have their new palettes.
void DebuggerWindow::changeEvent(QEvent* event) {
    QMainWindow::changeEvent(event);
    if (event->type() == QEvent::PaletteChange && !palette_refresh_queued_) {
        palette_refresh_queued_ = true;
        QTimer::singleShot(0, this, [this]() {
            palette_refresh_queued_ = false;
            if (isVisible()) refresh_panels();
        });
    }
}

bool DebuggerWindow::fit_known_size_(const QSize& s) const {
    return s == fit_prev_size_ || std::find(fit_sizes_.begin(), fit_sizes_.end(), s) != fit_sizes_.end();
}

// The fit's explicit end: from now on every size is the user's.
void DebuggerWindow::end_fit_() {
    for (auto it = fit_raised_.rbegin(); it != fit_raised_.rend(); ++it)   // GH #377: the first value saved wins
        it->first->setMinimumWidth(it->second);
    fit_raised_.clear();
    fit_over_ = true;
    fit_sizes_.clear();
    fit_prev_size_ = QSize();
    fit_set_size_ = QSize();
}

// Every fit pass is queued here, so the grace timer can tell whether one is still to run.
void DebuggerWindow::queue_fit_pass_() {
    ++fit_passes_queued_;
    QTimer::singleShot(0, this, [this]() {
        --fit_passes_queued_;
        grow_default_size_to_natural();
    });
}

void DebuggerWindow::resizeEvent(QResizeEvent* event) {
    QMainWindow::resizeEvent(event);
    // While the opening fit runs (see fit_sizes_), a resize to a size the fit knows but did not just ask
    // for is the window manager's late answer: a pass is queued, which asks the current request again
    // and measures again. The pass counts the answer (fit_echoes_), once, so the bound is the documented
    // kMaxFitEchoes. Any other size is the user's; the pass ends the fit on it.
    if (fit_over_ || !size_is_default_ || !fit_set_size_.isValid())
        return;
    if (size() != fit_set_size_ && fit_known_size_(size()) && fit_echoes_ < kMaxFitEchoes) {
        queue_fit_pass_();
    }
}

void DebuggerWindow::grow_default_size_to_natural() {
    // GH #114: a window opening at its DEFAULT size still opens at the size
    // where nothing has to scroll, whenever the screen has room for it. That
    // size used to be enforced by Qt as the window's minimum (1170x1069 with
    // this panel set), which is exactly what made the window unshrinkable — so
    // reproducing it here is what keeps the promise that a user with a big
    // enough monitor sees precisely what they saw before.
    //
    // MEASURED, not estimated: the scroll range IS the amount of panel area
    // currently out of view, so adding it to the window size is the size at
    // which the scrollbars disappear. Summing the panels' minimums and the
    // chrome around them was tried first and got the right answer only on the
    // machine it was written on — the panels' minimums are not final until the
    // widgets have been polished and laid out, which is why this runs off the
    // first show rather than at construction.
    //
    // A size restored from the config file is left alone: a window the user
    // deliberately made small must come back small.
    auto* scroll = qobject_cast<QScrollArea*>(centralWidget());
    if (!size_is_default_ || !scroll)
        return;

    if (fit_over_)
        return;
    // The fit ends kFitGraceMs after its last pass started (every pass restarts the wait).
    const unsigned generation = ++fit_generation_;
    QTimer::singleShot(kFitGraceMs, this, [this, generation]() {
        // A stalled event loop must not end the fit between a pass and the one it queued.
        if (generation == fit_generation_ && fit_passes_queued_ == 0) end_fit_();
    });
    if (fit_set_size_.isValid() && size() != fit_set_size_) {
        if (fit_known_size_(size()) && fit_echoes_ < kMaxFitEchoes) {
            // The manager's late answer to an earlier request: ask again, then measure again.
            ++fit_echoes_;
            resize(fit_set_size_);
            queue_fit_pass_();
            return;
        }
        // Not a size of the fit's own: the user's. The fit is over, their size stands.
        end_fit_();
        return;
    }

    const int scroll_w = scroll->horizontalScrollBar()->maximum();
    const int hidden_h = scroll->verticalScrollBar()->maximum();

    // GH #360: nothing scrolling sideways does not mean the left column of tabs is wide enough: it
    // only has to fit its panels' MINIMUMS to avoid a scrollbar, yet the Video panel asks for more
    // (its sizeHint) and is clipped at 1170 px. Measure what its pages lack and widen the window.
    // The share of a widening the splitter gives that column is MEASURED, from what the previous
    // width pass gained (the stretch factors, set in create_panels(), are only the first guess), so
    // this converges on its own bound whatever the style, font or DPI.
    // GH #377: under docks a dock area keeps its width when the window widens (the central widget takes
    // the rest), so the share of a widening the left column gets is no longer a thing to measure. Instead the
    // panels docked left and right are asked for the width their sizeHint wants, as a minimum for the length of
    // the fit (end_fit_() gives the 380 back): the host's minimum then grows, the scroll range shows how much
    // wider the window must be, and a queued pass adds it. The result is a function of the layout, not of
    // the order of the passes, which is what keeps a window manager's late answers harmless.
    int add_w = scroll_w;
    bool dock_pass = false;
    if (initial_fit_width_passes_ < kMaxWidthFitPasses) {
        for (QDockWidget* d : docks_) {
            const Qt::DockWidgetArea area = dock_host_->dockWidgetArea(d);
            if (d->isFloating() || d->isHidden() ||
                (area != Qt::LeftDockWidgetArea && area != Qt::RightDockWidgetArea)) continue;
            QWidget* page = d->widget();
            // The right column opened ~250 px wide as a splitter child; its panels' sizeHint alone is a
            // little short for their longest lines (the CPU panel's State / Screen row clips).
            const int want = area == Qt::RightDockWidgetArea
                                 ? std::max(page->sizeHint().width(), kRightColumnWidth)
                                 : page->sizeHint().width();
            if (want > page->minimumWidth()) {
                fit_raised_.push_back({page, page->minimumWidth()});
                page->setMinimumWidth(want);
                dock_pass = true;
            }
        }
        if (dock_pass) ++initial_fit_width_passes_;
        // The window grew by the scroll range, which is exact only up to the layout's rounding: a left
        // column found wider than its widest page wants is given the excess back (the central widget
        // takes it), so the column ends at its sizeHint, as the share-measuring fit it replaces did.
        if (!dock_pass) {
            QDockWidget* worst = nullptr;
            int want = 0, have = 0;
            for (QDockWidget* d : docks_) {
                if (d->isFloating() || d->isHidden() ||
                    dock_host_->dockWidgetArea(d) != Qt::LeftDockWidgetArea) continue;
                want = std::max(want, d->widget()->sizeHint().width());
                QDockWidget* s = shown_dock_of(d);
                if (!worst) { worst = s; have = s->widget()->width(); }
            }
            if (worst && want > 0 && have > want + 2) {
                dock_host_->resizeDocks({worst}, {worst->width() - (have - want)}, Qt::Horizontal);
                ++initial_fit_width_passes_;
                dock_pass = true;
            }
        }
    }

    if (add_w <= 0 && hidden_h <= 0) {
        if (dock_pass) queue_fit_pass_();
        return;   // nothing is out of view and the left column has its width: leave the window alone
    }

    // The FRAME must fit the screen: the side borders come off the width as the title bar comes off the height.
    const int deco_w = std::max(0, frameGeometry().width() - width());
    // The height decoration is what the window manager really added now that the window is mapped; the
    // style's title bar height is only the estimate for before that (it is smaller than some managers').
    const int real_deco_h = frameGeometry().height() - height();
    const int deco_h = real_deco_h > 0 ? real_deco_h : title_bar_height(this);
    const jnext::WindowSize fit = jnext::clamp_window_size_to_screen(
        width() + add_w, height() + hidden_h,
        work_area_of(this), deco_h, deco_w);
    if (fit.w == width() && fit.h == height()) {
        if (dock_pass) queue_fit_pass_();
        return;   // nothing to grow, or the screen has no more room to give
    }
    fit_prev_size_ = size();
    fit_set_size_ = QSize(fit.w, fit.h);
    fit_sizes_.push_back(fit_prev_size_);
    fit_sizes_.push_back(fit_set_size_);
    resize(fit.w, fit.h);

    // A panel's minimum can itself change as the window grows (a wider panel
    // may need more height), so one pass lands close but not always exactly.
    // Repeat while it keeps helping, with a hard bound: each pass either grows
    // the window or returns above, so this terminates on its own — the bound is
    // there so a pathological layout cannot ping-pong forever. The scroll-range
    // passes (GH #114) and the width passes (GH #360) have a bound each.
    const bool scroll_pass = scroll_w > 0 || hidden_h > 0;
    if (scroll_pass) ++initial_fit_passes_;
    if ((scroll_pass && initial_fit_passes_ < kMaxInitialFitPasses) || dock_pass)
        queue_fit_pass_();
}

void DebuggerWindow::create_menus() {
    QMenuBar* bar = menuBar();

    // GH #268 — a bare Alt tap must not take the keyboard from whatever the
    // user is typing into. Found in the emulator window, where it eats guest
    // keystrokes; this window has the identical mechanism and its own harm,
    // because it hosts hex-entry QLineEdits (memory and disassembly address
    // bars, the watch and breakpoint dialogs). A stray Alt mid-address moves
    // focus to this menu bar and the next letter that is a top-level mnemonic
    // is swallowed by it instead of typed.
    //
    // ONLY this one of the three #268 fixes belongs here, deliberately:
    //   * the popup guard in MainWindow::handle_key has nothing to guard —
    //     this window forwards no key to the guest matrix at all;
    //   * the focus-out release has nothing to release, for the same reason,
    //     and the guest keys ARE already released when this window takes the
    //     keyboard, by the emulator window's own focusOutEvent.
    jnext::disable_alt_menu_navigation(bar, this);

    // GH #374 - File > Reload Last File: the emulator window's command, reachable from here. A host
    // shortcut like the script keys (not a keymap action: the keymap refuses Alt+letter); its handler
    // and enabled state are the emulator window's (set_reload_source()). F: free in this menu bar.
    QMenu* file_menu = bar->addMenu(tr("&File"));
    file_menu->setToolTipsVisible(true);   // epic #486 R1.3: a greyed item says why
    reload_action_ = file_menu->addAction(tr("Reload Last File"));
    reload_action_->setShortcut(host_shortcuts::sequence(host_shortcuts::Action::ReloadLast));
    gate_(Surface::LoadCmd, reload_action_, false);   // disabled until a host action says otherwise

    // --- Debug menu ---
    QMenu* debug_menu = bar->addMenu(tr("&Debug"));
    debug_menu_ = debug_menu;
    debug_menu->setToolTipsVisible(true);

    // GH #1: every shortcut in this window is installed by apply_keymap(),
    // from the user's keymap. Nothing here calls setShortcut() — a second
    // place that did would win or lose by construction order.
    run_action_ = debug_menu->addAction(tr("Run / &Continue"));
    connect(run_action_, &QAction::triggered, debugger_mgr_, &DebuggerManager::on_run);
    gate_(Surface::Run, run_action_);

    // Mnemonic on "Pause", not on "Break": Alt+B belongs to "Step &Back"
    // below. Two items in one menu cannot share a mnemonic (issue #124).
    pause_action_ = debug_menu->addAction(tr("&Pause / Break"));
    connect(pause_action_, &QAction::triggered, debugger_mgr_, &DebuggerManager::on_pause);
    gate_(Surface::Pause, pause_action_);

    debug_menu->addSeparator();

    step_into_action_ = debug_menu->addAction(tr("&Single Step"));
    connect(step_into_action_, &QAction::triggered, debugger_mgr_, &DebuggerManager::on_step_into);
    gate_(Surface::Step, step_into_action_);

    step_over_action_ = debug_menu->addAction(tr("Step &Over"));
    connect(step_over_action_, &QAction::triggered, debugger_mgr_, &DebuggerManager::on_step_over);
    gate_(Surface::Step, step_over_action_);

    // Alt+U, not Alt+T: "&Trace" below owns T (issue #124).
    step_out_action_ = debug_menu->addAction(tr("Step O&ut"));
    connect(step_out_action_, &QAction::triggered, debugger_mgr_, &DebuggerManager::on_step_out);
    gate_(Surface::Step, step_out_action_);

    // Alt+K: F is reserved for "Run to End of &Frame", which pairs with
    // "Run to End of Scan &Line" (issue #124).
    frame_back_action_ = debug_menu->addAction(tr("|< Frame Bac&k"));
    connect(frame_back_action_, &QAction::triggered, this, &DebuggerWindow::frame_back);
    gate_(Surface::RewindCmd, frame_back_action_);

    step_back_action_ = debug_menu->addAction(tr("Step &Back"));
    connect(step_back_action_, &QAction::triggered, debugger_mgr_, &DebuggerManager::on_step_back);
    gate_(Surface::RewindCmd, step_back_action_);

    debug_menu->addSeparator();

    run_to_eof_action_ = debug_menu->addAction(tr("Run to End of &Frame"));
    connect(run_to_eof_action_, &QAction::triggered, debugger_mgr_, &DebuggerManager::on_run_to_eof);
    gate_(Surface::CycleExact, run_to_eof_action_);

    run_to_eosl_action_ = debug_menu->addAction(tr("Run to End of Scan &Line"));
    connect(run_to_eosl_action_, &QAction::triggered, debugger_mgr_, &DebuggerManager::on_run_to_eosl);
    gate_(Surface::CycleExact, run_to_eosl_action_);

    // GH #372 - stop at the next maskable interrupt's entry (a transient IntAck + run).
    run_to_int_action_ = debug_menu->addAction(tr("Run to Next &Interrupt"));
    connect(run_to_int_action_, &QAction::triggered, debugger_mgr_, &DebuggerManager::on_run_to_interrupt);
    gate_(Surface::RunToInterrupt, run_to_int_action_);

    // GH #1 — "Run to Cursor", bindable but unbound by default and NOT a menu
    // item (see the header). addAction() on the window is what gives it a
    // window-wide shortcut context without putting it in the menu tree.
    run_to_cursor_action_ = new QAction(tr("Run to Cursor"), this);
    connect(run_to_cursor_action_, &QAction::triggered, this, [this]() {
        // GH #423 - with the focus in the Source tab the cursor is its line.
        if (source_panel_ && source_panel_->has_text_focus()) source_panel_->run_to_cursor();
        else if (disasm_panel_) disasm_panel_->run_to_selected();
    });
    addAction(run_to_cursor_action_);
    gate_(Surface::RunToCursor, run_to_cursor_action_);

    // GH #366 - Follow / Back / Forward: bindable window commands, listed in the Go menu below.
    follow_action_ = new QAction(tr("Follow"), this);
    connect(follow_action_, &QAction::triggered, this, [this]() {
        if (source_has_focus()) source_panel_->follow();
        else if (disasm_panel_) disasm_panel_->follow();
    });
    addAction(follow_action_);
    back_action_ = new QAction(tr("Back"), this);
    connect(back_action_, &QAction::triggered, this, [this]() {
        if (source_has_focus()) source_panel_->go_back();
        else if (disasm_panel_) disasm_panel_->go_back();
    });
    addAction(back_action_);
    forward_action_ = new QAction(tr("Forward"), this);
    connect(forward_action_, &QAction::triggered, this, [this]() {
        if (source_has_focus()) source_panel_->go_forward();
        else if (disasm_panel_) disasm_panel_->go_forward();
    });
    addAction(forward_action_);
    connect(qApp, &QApplication::focusChanged, this, [this]() { update_nav_actions(); });
    update_nav_actions();

    debug_menu->addSeparator();

    // GH #337 - Source submenu. Mnemonic E: S/o/u/r/c of "Source" are all taken
    // in this popup (Single Step, Step Over, Step Out, Rewind, Continue). In the
    // Source popup I/O/U/B/R/M/S are distinct. Each item requests the SAME
    // DebuggerManager slot as its Source-tab button; the enabled state comes
    // from SourcePanel::update_buttons() through steps_available().
    QMenu* source_menu = debug_menu->addMenu(tr("Sourc&e"));
    source_menu->setToolTipsVisible(true);
    auto source_item = [this, source_menu](const QString& text, auto slot) {
        QAction* a = source_menu->addAction(text);
        connect(a, &QAction::triggered, debugger_mgr_, slot);
        return a;
    };
    source_into_action_ = source_item(tr("Step &Into"), &DebuggerManager::on_source_step_into);
    source_over_action_ = source_item(tr("Step &Over"), &DebuggerManager::on_source_step_over);
    source_out_action_  = source_item(tr("Step O&ut"),  &DebuggerManager::on_source_step_out);
    source_back_action_ = source_item(tr("Step &Back"), &DebuggerManager::on_source_step_back);
    source_reverse_action_ = source_item(tr("&Reverse Continue"),
                                         &DebuggerManager::on_source_reverse_continue);
    gate_(Surface::Step, source_into_action_);
    gate_(Surface::Step, source_over_action_);
    gate_(Surface::Step, source_out_action_);
    gate_(Surface::RewindCmd, source_back_action_);
    gate_(Surface::RewindCmd, source_reverse_action_);
    source_menu->addSeparator();
    // GH #480 - the Source tab's File list: raise the tab and open it. Enabled with the forward steps.
    source_open_action_ = source_menu->addAction(tr("Open Source &File..."));
    connect(source_open_action_, &QAction::triggered, this, [this]() {
        if (!source_panel_) return;
        raise_panel(source_panel_);
        source_panel_->choose_file();
    });
    source_open_action_->setEnabled(false);
    source_item(tr("Load Source &Map..."), &DebuggerManager::on_load_sld);
    source_item(tr("Load &Symbols (Memory.txt)..."), &DebuggerManager::on_load_nextbuild_memory);
    if (source_panel_) {
        connect(source_panel_, &SourcePanel::steps_available, this,
                [this](bool forward, bool backward) {
            set_state_(source_into_action_, forward);
            set_state_(source_over_action_, forward);
            set_state_(source_out_action_, forward);
            set_state_(source_back_action_, backward);
            set_state_(source_reverse_action_, backward);
            source_open_action_->setEnabled(forward);
        });
        source_panel_->update_buttons(dbg_.state().paused);
    }

    debug_menu->addSeparator();

    // Trace submenu
    QMenu* trace_menu = debug_menu->addMenu(tr("&Trace"));
    trace_menu->setToolTipsVisible(true);

    trace_enable_action_ = trace_menu->addAction(tr("&Enable Trace"));
    trace_enable_action_->setCheckable(true);
    gate_(Surface::TraceCmd, trace_enable_action_);
    connect(trace_enable_action_, &QAction::triggered, this, [this](bool checked) {
        if (jnext::dbg::Debugger* dbg = backend()) {
            dbg->set_trace_enabled(checked);   // INS-13
            update_trace_indicator();
            // Step Back's enabled-state is gated on the trace (Task 27 A1b).
            update_actions(dbg->state().paused);
        }
    });

    QAction* clear_trace = trace_menu->addAction(tr("&Clear Trace"));
    gate_(Surface::TraceCmd, clear_trace);
    connect(clear_trace, &QAction::triggered, this, [this]() {
        if (jnext::dbg::Debugger* dbg = backend())
            dbg->trace_clear();   // INS-13
    });

    trace_export_action_ = trace_menu->addAction(tr("E&xport Trace..."));
    gate_(Surface::TraceCmd, trace_export_action_);
    connect(trace_export_action_, &QAction::triggered, this, [this]() {
        export_trace();
    });

    // Coverage submenu (GH #388): memory coverage by execute, read and write.
    // "V": C, E, O and the rest of the Debug menu's mnemonics are taken (#124).
    QMenu* coverage_menu = debug_menu->addMenu(tr("Co&verage"));
    coverage_menu->setToolTipsVisible(true);

    coverage_enable_action_ = coverage_menu->addAction(tr("&Enable Coverage"));
    coverage_enable_action_->setCheckable(true);
    gate_(Surface::CoverageCmd, coverage_enable_action_);
    connect(coverage_enable_action_, &QAction::triggered, this, [this](bool checked) {
        dbg_.mem_coverage_enable(checked);   // INS-21: off clears
        refresh_panels();
    });

    QAction* clear_coverage = coverage_menu->addAction(tr("&Clear Coverage"));
    gate_(Surface::CoverageCmd, clear_coverage);
    connect(clear_coverage, &QAction::triggered, this, [this]() {
        dbg_.mem_coverage_clear();           // INS-21
        refresh_panels();
    });
    sync_coverage_action();                  // a backend already recording (--coverage)

    // GH #360: Physical Addresses (A is free in the Debug popup; DACC-05 pins the count).
    physical_action_ = debug_menu->addAction(tr("Physical &Addresses"));
    physical_action_->setCheckable(true);
    physical_action_->setChecked(address_style_ == jnext::dbg::AddressStyle::Physical);
    connect(physical_action_, &QAction::triggered, this, [this](bool checked) {
        // The toggle IS a change of the saved setting, written at once (as Attach is).
        physical_saved_ = checked;
        QDir().mkpath(jnext_config_dir());
        QSettings settings(debugger_config_path(), QSettings::IniFormat);
        settings.setValue(config_key(config_keys::KeyId::DebuggerPhysicalAddresses), checked);
        set_address_style(checked ? jnext::dbg::AddressStyle::Physical : jnext::dbg::AddressStyle::Friendly);
    });

    // Rewind submenu
    debug_menu->addSeparator();
    QMenu* rewind_menu = debug_menu->addMenu(tr("&Rewind"));
    rewind_menu->setToolTipsVisible(true);

    rewind_enable_action_ = rewind_menu->addAction(tr("&Enable Rewind"));
    rewind_enable_action_->setCheckable(true);
    gate_(Surface::RewindCmd, rewind_enable_action_);
    // Its checked state is update_rewind_ui()'s, which set_debugger_manager()
    // reaches through apply_keymap() before it returns — so no caller ever sees
    // this action before that sync. (A construction-time setChecked() here was
    // dead: overwritten within the same call, every path; WP3 review item 2.)
    connect(rewind_enable_action_, &QAction::triggered, this, [this](bool checked) {
        jnext::dbg::Debugger* dbg = backend();
        if (!dbg) return;
        if (checked) {
            if (dbg->rewind_range().capacity == 0) {
                // Live allocation (Task 27 A1b): no restart needed. The
                // buffer is mmap-backed (Task 27 A1), so the memory is
                // faulted lazily as snapshots are taken. This also enables
                // snapshotting and the instruction trace (step_back() needs
                // it) — see Emulator::resize_rewind_buffer(). Snapshots
                // start from the next completed frame.
                dbg->resize_rewind_buffer(static_cast<size_t>(last_rewind_frames_));
            } else {
                // Buffer exists but snapshotting is paused — resume it.
                dbg->set_rewind_enabled(true);
                // Re-assert the instruction trace: step_back() cannot work
                // without it, and it may have been manually disabled via
                // Debug > Trace while rewind was off.
                dbg->set_trace_enabled(true);
            }
            update_trace_indicator();
        } else {
            // Disable = keep-but-pause (the pre-A1b semantics of this
            // toggle): snapshotting stops but the buffer and its recorded
            // history are retained, so the user can still rewind into the
            // past. To free the memory, use Rewind Buffer Size... = 0.
            dbg->set_rewind_enabled(false);
        }
        update_rewind_ui();
        // The toggle can flip the trace on (resume branch), which gates
        // Step Back's enabled-state — refresh it immediately.
        update_actions(dbg->state().paused);
    });

    QAction* rewind_size_action = rewind_menu->addAction(tr("Rewind &Buffer Size..."));
    gate_(Surface::RewindCmd, rewind_size_action);
    connect(rewind_size_action, &QAction::triggered, this, &DebuggerWindow::show_rewind_buffer_size_dialog);

    // --- Go menu (GH #366): the navigation commands and the Symbols tab. G is free among this bar's
    // mnemonics (D, S, M, B, W, N). The three actions are the window commands created above; their keys
    // come from apply_keymap(). Symbols has no key of its own.
    QMenu* go_menu = bar->addMenu(tr("&Go"));
    go_menu->addAction(follow_action_);
    go_menu->addAction(back_action_);
    go_menu->addAction(forward_action_);
    go_menu->addSeparator();
    QAction* symbols_action = go_menu->addAction(tr("&Symbols"));
    connect(symbols_action, &QAction::triggered, this, [this]() {
        if (!symbols_panel_) return;
        raise_panel(symbols_panel_);
        symbols_panel_->focus_filter();
    });

    // --- Script menu (GH #26 WP5, dsl-frontend.md §6.4) ---
    // Alt+S: free among this bar's mnemonics (D, S, M, B, W, N).
    QMenu* script_menu = bar->addMenu(tr("&Script"));
    script_menu->setToolTipsVisible(true);
    QAction* load_script = script_menu->addAction(tr("&Load Script..."));
    gate_(Surface::ScriptsCmd, load_script);
    connect(load_script, &QAction::triggered, this, [this]() {
        if (script_panel_) script_panel_->on_load_clicked();
    });
    QAction* reload_scripts = script_menu->addAction(tr("&Reload Scripts"));
    gate_(Surface::ScriptsCmd, reload_scripts);
    connect(reload_scripts, &QAction::triggered, this, [this]() {
        if (script_panel_) script_panel_->on_reload_clicked();
    });
    QAction* unload_scripts = script_menu->addAction(tr("&Unload Scripts"));
    gate_(Surface::ScriptsCmd, unload_scripts);
    connect(unload_scripts, &QAction::triggered, this, [this]() {
        if (script_panel_) script_panel_->on_unload_clicked();
    });
    // GH #26 WP6 (#20) — the recorder, as the Script tab offers it.
    script_menu->addSeparator();
    QAction* record_script = script_menu->addAction(tr("Re&cord Script..."));
    gate_(Surface::ScriptsCmd, record_script);
    connect(record_script, &QAction::triggered, this, [this]() {
        if (script_panel_) script_panel_->on_record_clicked();
    });
    QAction* capture_screen = script_menu->addAction(tr("Capture &Screen"));
    gate_(Surface::ScriptsCmd, capture_screen);
    connect(capture_screen, &QAction::triggered, this, [this]() {
        if (script_panel_) script_panel_->on_capture_clicked();
    });
    QAction* stop_record = script_menu->addAction(tr("S&top Recording"));
    gate_(Surface::ScriptsCmd, stop_record);
    connect(stop_record, &QAction::triggered, this, [this]() {
        if (script_panel_) script_panel_->on_stop_record_clicked();
    });
    connect(script_menu, &QMenu::aboutToShow, this, [this, record_script, capture_screen, stop_record]() {
        const bool have = script_panel_ && script_panel_->host();
        const bool rec  = script_panel_ && script_panel_->recording();
        set_state_(record_script, have && !rec);
        set_state_(capture_screen, rec);
        set_state_(stop_record, rec);
    });

    // GH #26 WP5 — Alt+1..Alt+8, the script host keys, in THIS window too
    // (qt-frontend.md §5.3): eight window-wide QActions, not menu items. The
    // keymap refuses these chords (debug_keymap.cpp), so no debugger action
    // can be ambiguous with them (GH #124).
    for (int n = 1; n <= 8; ++n) {
        auto* a = new QAction(tr("Script Key %1").arg(n), this);
        a->setShortcut(host_shortcuts::script_sequence(n));   // GH #403: Command on macOS
        a->setShortcutContext(Qt::WindowShortcut);
        a->setAutoRepeat(false);   // a held chord raises once, as the Router's does
        connect(a, &QAction::triggered, this, [this, n]() {
            dbg_.raise_host_event(jnext::dbg::CLIENT_NONE, "script" + std::to_string(n));
        });
        addAction(a);
        gate_(Surface::ScriptsCmd, a);
        script_key_actions_[n - 1] = a;
    }

    // --- Map menu ---
    QMenu* map_menu = bar->addMenu(tr("&Map"));

    QMenu* load_map_menu = map_menu->addMenu(tr("&Load MAP File"));
    QAction* z88dk_action = load_map_menu->addAction(tr("&Z88DK Format..."));
    connect(z88dk_action, &QAction::triggered, debugger_mgr_, &DebuggerManager::on_load_map_z88dk);
    QAction* simple_action = load_map_menu->addAction(tr("&Simple Format (48K ROM)..."));
    connect(simple_action, &QAction::triggered, debugger_mgr_, &DebuggerManager::on_load_map_simple);
    // GH #390 -- J: Z and S are taken in this popup.
    QAction* sjasmplus_action = load_map_menu->addAction(tr("s&jasmplus Format (--sym, --exp)..."));
    connect(sjasmplus_action, &QAction::triggered, debugger_mgr_, &DebuggerManager::on_load_map_sjasmplus);

    // GH #387: the user's labels and comments (the .jdp project file). O, S and A are free in this popup.
    map_menu->addSeparator();
    QAction* open_ann = map_menu->addAction(tr("&Open Annotations..."));
    connect(open_ann, &QAction::triggered, debugger_mgr_, &DebuggerManager::on_open_annotations);
    QAction* save_ann = map_menu->addAction(tr("&Save Annotations"));
    connect(save_ann, &QAction::triggered, debugger_mgr_, &DebuggerManager::on_save_annotations);
    QAction* save_ann_as = map_menu->addAction(tr("Save Annotations &As..."));
    connect(save_ann_as, &QAction::triggered, debugger_mgr_, &DebuggerManager::on_save_annotations_as);

    // GH #389: skoolkit and Ghidra files, in and out. I and E are free in this popup; S and G are unique in each
    // submenu. Import reads into the same store the annotation entries above save; Export writes a directory.
    map_menu->addSeparator();
    QMenu* import_menu = map_menu->addMenu(tr("&Import"));
    QAction* import_sk = import_menu->addAction(tr("&skoolkit Control Files..."));
    connect(import_sk, &QAction::triggered, debugger_mgr_, &DebuggerManager::on_import_skoolkit);
    QAction* import_gh = import_menu->addAction(tr("&Ghidra Symbols..."));
    connect(import_gh, &QAction::triggered, debugger_mgr_, &DebuggerManager::on_import_ghidra);
    QMenu* export_menu = map_menu->addMenu(tr("&Export"));
    QAction* export_sk = export_menu->addAction(tr("&skoolkit Control Files..."));
    connect(export_sk, &QAction::triggered, debugger_mgr_, &DebuggerManager::on_export_skoolkit);
    QAction* export_gh = export_menu->addAction(tr("&Ghidra Symbols..."));
    connect(export_gh, &QAction::triggered, debugger_mgr_, &DebuggerManager::on_export_ghidra);

    // --- Breakpoints menu ---
    QMenu* bp_menu = bar->addMenu(tr("&Breakpoints"));
    bp_menu->setToolTipsVisible(true);

    // GH #215 — Execute (the ordinary PC breakpoint) was reachable only from
    // the Breakpoints PANEL's Add dialog, so the menu offered every type
    // EXCEPT the one users reach for first. Listed first, and lettered E:
    // R/W/B/C are already taken by the four entries below (issue #124).
    QAction* add_exec_bp = bp_menu->addAction(tr("Add &Execute Breakpoint..."));
    gate_(Surface::ExecBp, add_exec_bp);
    connect(add_exec_bp, &QAction::triggered, this, [this]() {
        show_add_exec_bp_dialog();
    });

    QAction* add_read_bp = bp_menu->addAction(tr("Add &Read Breakpoint..."));
    gate_(Surface::WatchBp, add_read_bp);
    connect(add_read_bp, &QAction::triggered, this, [this]() {
        show_add_data_bp_dialog(BreakpointModel::Read);
    });

    QAction* add_write_bp = bp_menu->addAction(tr("Add &Write Breakpoint..."));
    gate_(Surface::WatchBp, add_write_bp);
    connect(add_write_bp, &QAction::triggered, this, [this]() {
        show_add_data_bp_dialog(BreakpointModel::Write);
    });

    // Alt+B: W already belongs to "Add &Write Breakpoint..." (issue #124).
    QAction* add_rw_bp = bp_menu->addAction(tr("Add Read/Write &Breakpoint..."));
    gate_(Surface::WatchBp, add_rw_bp);
    connect(add_rw_bp, &QAction::triggered, this, [this]() {
        show_add_data_bp_dialog(BreakpointModel::ReadWrite);
    });

    bp_menu->addSeparator();

    QAction* clear_all_bp = bp_menu->addAction(tr("&Clear All Breakpoints"));
    connect(clear_all_bp, &QAction::triggered, this, [this]() {
        // This GUI's breakpoints: another client's are not the GUI's to delete
        // (REQ-qt-13d). The model notifies both views.
        if (BreakpointModel* m = breakpoint_model()) m->clear_all();
    });

    bp_menu->addSeparator();
    QAction* save_bp_script = bp_menu->addAction(tr("&Save as Script..."));
    connect(save_bp_script, &QAction::triggered, debugger_mgr_, &DebuggerManager::on_save_breakpoints_script);
    QAction* load_bp_script = bp_menu->addAction(tr("&Load from Script..."));
    gate_(Surface::ExecBp, load_bp_script);
    connect(load_bp_script, &QAction::triggered, debugger_mgr_, &DebuggerManager::on_load_breakpoints_script);

    // --- Watches menu ---
    QMenu* watches_menu = bar->addMenu(tr("&Watches"));
    watches_menu->setToolTipsVisible(true);

    QAction* add_watch = watches_menu->addAction(tr("&Add Watch..."));
    gate_(Surface::MemoryView, add_watch);
    connect(add_watch, &QAction::triggered, this, [this]() {
        if (watch_panel_)
            watch_panel_->on_add_watch();
    });

    // --- Window menu (issue #39) ---
    // Alt+N, not Alt+W: "&Watches" above already claims W. When both did,
    // Qt saw an AMBIGUOUS shortcut and opened them alternately — Watches on
    // odd presses, Window on even — so neither could be opened on purpose
    // (issue #124). Watches keeps W as the incumbent.
    QMenu* window_menu = bar->addMenu(tr("Wi&ndow"));

    attach_action_ = window_menu->addAction(tr("&Attach to Emulator Window"));
    attach_action_->setCheckable(true);
    attach_action_->setChecked(attach_enabled_ && attach_supported_);
    connect(attach_action_, &QAction::toggled, this, &DebuggerWindow::set_attach_enabled);

    // GH #377: the panels. One checkable item per panel (the dock's own view action, titled as the
    // panel), and the way back to the default arrangement. P and R are free in this popup (A is Attach).
    window_menu->addSeparator();
    QMenu* panels_menu = window_menu->addMenu(tr("&Panels"));
    for (QDockWidget* d : docks_)
        panels_menu->addAction(d->toggleViewAction());
    QAction* reset_layout_action = window_menu->addAction(tr("&Reset Layout"));
    connect(reset_layout_action, &QAction::triggered, this, &DebuggerWindow::reset_layout);

    if (attach_platform_blocked_) {
        // Do not offer a switch that cannot do anything. Wayland gives a client
        // no way to position its own toplevel, and a move() there is dropped
        // without error — silently misbehaving is exactly what issue #39
        // reports, so say so instead.
        attach_action_->setEnabled(false);
        attach_action_->setToolTip(
            tr("Unavailable: %1")
                .arg(QString::fromUtf8(
                    jnext::attach_status_reason(jnext::AttachStatus::Unsupported))));
        window_menu->setToolTipsVisible(true);
    }
}

void DebuggerWindow::update_actions(bool is_paused) {
    // What the target can do may change at every stop: read it before the predicates apply.
    refresh_capabilities();
    set_state_(run_action_,       is_paused);
    set_state_(pause_action_,     !is_paused);
    set_state_(step_into_action_, is_paused);
    set_state_(step_over_action_, is_paused);
    set_state_(step_out_action_,  is_paused);

    // Rewinding (frame jump) is only available when paused, the rewind
    // buffer has snapshots, and no RZX recording is playing or being made:
    // exactly the backend's ST-03 rewind_blocked(), the SAME predicate its two
    // rewind verbs refuse on, so what is greyed and what is refused cannot
    // disagree.
    jnext::dbg::Debugger* dbg = backend();
    const bool can_rewind = is_paused && dbg && !dbg->rewind_blocked().has_value();
    // Step Back additionally needs the instruction trace to locate the
    // target instruction's cycle — Emulator::step_back() fails without it
    // (Task 27 A2), so grey the action out instead.
    const bool can_step_back = can_rewind && dbg->trace_enabled();
    set_state_(step_back_action_, can_step_back);
    set_state_(rewind_jump_btn_,  can_rewind);
    // The Source tab's buttons and the Debug > Source actions: its text is refreshed once per pause, by
    // refresh_panels(), which also runs this.
    if (source_panel_)     source_panel_->update_buttons(is_paused);
}

// GH #312 — fold an older <config-dir>/Debugger.conf into jnext.conf [debugger]
// and remove it. Debugger.conf wins over a [debugger] already in jnext.conf
// (only an older jnext can have written it since, so it is the newer state).
// The old QDataStream size/position blobs become "W, H" / "X, Y"; a corrupt
// blob (one too short for two ints) is dropped, as the old reader rejected it
// too; a longer one is read for its first two ints, as the old reader did.
// Debugger.conf is removed only after it was read and jnext.conf was written
// without error, so no value is ever lost.
bool DebuggerWindow::migrate_legacy_config() {
    const QString legacy_path = legacy_debugger_config_path();
    if (!QFileInfo::exists(legacy_path)) return false;

    QDir().mkpath(jnext_config_dir());
    QSettings legacy(legacy_path, QSettings::IniFormat);
    // An unreadable file yields no keys at all: keep it, or its values are lost.
    legacy.allKeys();
    if (legacy.status() == QSettings::AccessError) return false;
    QSettings dest(debugger_config_path(), QSettings::IniFormat);
    for (const QString& key : legacy.allKeys()) {
        const QVariant v = legacy.value(key);
        if ((key == config_key(config_keys::KeyId::DebuggerSize) || key == config_key(config_keys::KeyId::DebuggerPosition))
            && v.userType() == QMetaType::QByteArray) {
            const QByteArray blob = v.toByteArray();
            QDataStream ds(blob);
            int a = 0, b = 0;
            ds >> a >> b;
            if (ds.status() == QDataStream::Ok)
                dest.setValue(key, QStringList{QString::number(a), QString::number(b)});
            continue;
        }
        dest.setValue(key, v);
    }
    dest.sync();
    if (dest.status() != QSettings::NoError) return false;
    return QFile::remove(legacy_path);
}

void DebuggerWindow::save_position() {
    save_geometry();
}

void DebuggerWindow::save_geometry() {
    // Ensure the config dir exists — QSettings will not persist to a missing dir.
    QDir().mkpath(jnext_config_dir());
    QSettings settings(debugger_config_path(), QSettings::IniFormat);
    settings.setValue(config_key(config_keys::KeyId::DebuggerSize),
                      QStringList{QString::number(width()), QString::number(height())});

    // GH #417: the saved value, not this run's: a closed window must not write a
    // command-line override into the file. Only a key the file lacks is seeded: each toggle
    // writes its key at once, and a window's cached copy (the local one is kept hidden while a
    // remote session shows another window) must not overwrite what the other window or
    // Preferences wrote since.
    const QString attached_key = config_key(config_keys::KeyId::DebuggerAttached);
    const QString physical_key = config_key(config_keys::KeyId::DebuggerPhysicalAddresses);   // GH #360
    if (!settings.contains(attached_key)) settings.setValue(attached_key, attach_saved_);
    if (!settings.contains(physical_key)) settings.setValue(physical_key, physical_saved_);

    // GH #377: the panel layout, as plain text (src/debugger/dock_layout.h).
    settings.setValue(config_key(config_keys::KeyId::DebuggerLayout),
                      QString::fromStdString(shown_once_ ? jnext::dock::format(capture_layout())
                                                         : layout_text_));

    // Issue #39: only a DETACHED window owns its position. An attached one
    // derives it from the emulator window, so saving it would pin a stale
    // coordinate that the next attach immediately overrides.
    if (!attach_enabled_ || !attach_supported_) {
        settings.setValue(config_key(config_keys::KeyId::DebuggerPosition),
                          QStringList{QString::number(x()), QString::number(y())});
    }
}

void DebuggerWindow::restore_geometry() {
    // No-op: size is restored in constructor, position is set by MainWindow.
}

jnext::dbg::Debugger* DebuggerWindow::backend() const {
    // The window's own facade (it was built over one): a window that is not the manager's active one
    // must not answer with the manager's.
    return debugger_mgr_ ? &dbg_ : nullptr;
}

BreakpointModel* DebuggerWindow::breakpoint_model() const {
    return debugger_mgr_ ? &debugger_mgr_->breakpoints() : nullptr;
}

/// F3 / Debug ▸ Trace ▸ Export Trace… — INS-13 `trace_export()`; the file
/// dialog and the failure box are the window's.
void DebuggerWindow::export_trace() {
    jnext::dbg::Debugger* dbg = backend();
    if (!dbg) return;
    const QString path = QFileDialog::getSaveFileName(
        this, tr("Export Trace Log"), QString(),
        tr("Text Files (*.txt);;All Files (*)"));
    if (path.isEmpty()) return;
    if (dbg->trace_export(path.toStdString()) != jnext::dbg::Result::Ok) {
        QMessageBox::warning(this, tr("Export Failed"),
            tr("Could not write trace log to:\n%1").arg(path));
    }
}

void DebuggerWindow::update_trace_indicator() {
    if (!trace_toggle_btn_) return;
    const bool active = backend() && backend()->trace_enabled();   // INS-13
    QColor color = active ? QColor(0x00, 0xC0, 0x00) : QColor(0xC0, 0x00, 0x00);

    QPixmap pix(14, 14);
    pix.fill(Qt::transparent);
    QPainter p(&pix);
    p.setRenderHint(QPainter::Antialiasing);
    p.setBrush(color);
    p.setPen(QPen(QColor(0x40, 0x40, 0x40), 1));
    p.drawEllipse(1, 1, 12, 12);
    p.end();

    trace_toggle_btn_->setIcon(QIcon(pix));
    trace_toggle_btn_->setIconSize(QSize(14, 14));

    if (trace_enable_action_)
        trace_enable_action_->setChecked(active);
}

// GH #278 WP0 — ONE numbering for the rewind UI: the snapshot tags the slider
// and rewind_to_frame() speak, where snapshot t holds the machine at the START
// of frame t — the same numbering as the backend's time().frame. Emulator::
// frame_num() counts the frames BEGUN, so it reads t+1 while frame t runs; the
// label and the status line used to show that raw count, one ahead of the
// slider, and Frame Back subtracted one from it wherever the machine was.

/// The frame the machine is in: the one running; at an ordinary frame
/// boundary the one just run; on a restored frame start the frame restored.
uint32_t DebuggerWindow::rewind_position() const {
    // INS-07 — `time().frame` IS this number: the backend reports the frame
    // counter minus one, clamped at 0 (F2), the tag the ring's slots carry.
    return backend() ? backend()->time().frame : 0;
}

/// Frame Back (button and menu): the nearest snapshot BEFORE the current
/// position — the start of the frame in flight or just run, or, when the
/// machine already sits on a restored frame start, the start of the frame
/// before it. The last is what used to repeat: Frame Back restored the frame
/// it was already on, on every press.
void DebuggerWindow::frame_back() {
    if (!debugger_mgr_ || !backend()) return;
    const jnext::dbg::RewindRange rr = backend()->rewind_range();   // ST-03
    if (rr.depth == 0) return;
    const uint32_t here = rewind_position();
    // REQ-qt-09d (owner-approved 2026-09-29): on a restored frame start the
    // frame the machine is in IS the nearest snapshot, so one further back.
    const uint32_t target = rr.at_restored_frame_start && here > 0 ? here - 1 : here;
    debugger_mgr_->on_rewind_to_frame(target);
}

void DebuggerWindow::show_rewind_refusal(const QString& msg) {
    rewind_refusal_until_ = QDeadlineTimer(kRewindRefusalMs);
    statusBar()->showMessage(msg, kRewindRefusalMs);
}

void DebuggerWindow::clear_rewind_refusal() {
    if (rewind_refusal_until_.hasExpired()) return;
    rewind_refusal_until_ = QDeadlineTimer(0);
    statusBar()->clearMessage();
    update_rewind_ui();
}

void DebuggerWindow::update_rewind_ui() {
    jnext::dbg::Debugger* dbg = backend();
    if (!dbg) return;

    // ST-03 — the ring as the backend publishes it: all zero with no ring,
    // depth 0 with an empty one.
    const jnext::dbg::RewindRange rr = dbg->rewind_range();
    const bool has_rewind = rr.depth > 1;

    // Show/hide the rewind toolbar
    if (rewind_toolbar_)
        rewind_toolbar_->setVisible(has_rewind);

    const bool is_paused = dbg->state().paused;
    if (has_rewind && !rewind_slider_dragging_) {
        // Always update the range; only move the thumb when running (not paused).
        // When paused, the user controls the slider position.
        if (rewind_slider_) {
            rewind_slider_->blockSignals(true);
            rewind_slider_->setRange(
                static_cast<int>(rr.oldest_frame),
                static_cast<int>(rr.newest_frame));
            if (!is_paused)
                rewind_slider_->setValue(static_cast<int>(rewind_position()));
            rewind_slider_->blockSignals(false);
        }
        if (rewind_frame_label_) {
            rewind_frame_label_->setText(
                tr("Frame %1 / %2")
                    .arg(rewind_position())
                    .arg(rr.newest_frame));
        }
    }

    // Status bar indicator — not while a rewind refusal is on show.
    if (!rewind_refusal_until_.hasExpired()) {
        // keep the refusal (show_rewind_refusal())
    } else if (rr.depth > 0) {
        // Behind the newest snapshot, or sitting on a restored frame start
        // (the newest's included; REQ-qt-09d): anything else is the live end.
        const bool is_rewound = rewind_position() < rr.newest_frame ||
                                rr.at_restored_frame_start;
        if (is_rewound) {
            statusBar()->showMessage(
                tr("\u23EE Rewound: frame %1 of %2  (%3 / Continue to resume)")
                    .arg(rewind_position())
                    .arg(rr.newest_frame)
                    .arg(QString::fromStdString(jnext::dbgkeys::render_combo(
                        keymap_.combo(jnext::dbgkeys::Action::Run)))));
        } else {
            const size_t mb = (rr.depth * rr.snapshot_bytes + 524288) / 1048576;
            statusBar()->showMessage(
                tr("\u23EE Rewind: %1 frames / %2 MB")
                    .arg(rr.depth)
                    .arg(mb));
        }
    } else {
        statusBar()->clearMessage();
    }

    // Sync menu checkmark
    if (rewind_enable_action_)
        rewind_enable_action_->setChecked(rr.capacity > 0 && dbg->rewind_enabled());
}

void DebuggerWindow::show_rewind_buffer_size_dialog() {
    jnext::dbg::Debugger* dbg = backend();
    if (!dbg) return;
    const jnext::dbg::RewindRange rr = dbg->rewind_range();   // ST-03

    QDialog dlg(this);
    dlg.setWindowTitle(tr("Rewind Buffer Size"));
    dlg.setMinimumWidth(360);

    auto* form = new QFormLayout(&dlg);

    auto* spin = new QSpinBox(&dlg);
    spin->setRange(0, 2000);
    spin->setSuffix(tr(" frames"));
    int current_frames = static_cast<int>(rr.depth);
    // Show the max capacity (depth() is current fill, not capacity)
    // Use snapshot_bytes to estimate from allocated memory
    // Since we don't expose max_frames, use config value as best estimate
    spin->setValue(current_frames > 0 ? current_frames : last_rewind_frames_);

    size_t snap_bytes = rr.snapshot_bytes;
    QString info;
    if (snap_bytes > 0) {
        size_t est_mb = (static_cast<uint64_t>(spin->value()) * snap_bytes + 524288) / 1048576;
        info = tr("~%1 MB at %2 frames").arg(est_mb).arg(spin->value());
    } else {
        info = tr("Rewind is currently disabled. Enter frame count to enable.");
    }
    auto* info_label = new QLabel(info, &dlg);
    info_label->setWordWrap(true);

    connect(spin, QOverload<int>::of(&QSpinBox::valueChanged), this, [&](int v) {
        if (snap_bytes > 0) {
            size_t est_mb = (static_cast<uint64_t>(v) * snap_bytes + 524288) / 1048576;
            info_label->setText(tr("~%1 MB at %2 frames").arg(est_mb).arg(v));
        }
    });

    form->addRow(tr("Buffer size:"), spin);
    form->addRow(info_label);

    auto* note = new QLabel(
        tr("Note: resizing clears all existing snapshots."), &dlg);
    note->setWordWrap(true);
    form->addRow(note);

    auto* buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);

    if (dlg.exec() != QDialog::Accepted) return;

    int new_frames = spin->value();
    if (new_frames > 0)
        last_rewind_frames_ = new_frames;  // Session default for Enable Rewind
    // ST-03 — 0 frees the ring (GH #278 WP3), anything else creates a fresh one.
    dbg->resize_rewind_buffer(static_cast<size_t>(new_frames));
    update_rewind_ui();
}

void DebuggerWindow::position_next_to(QWidget* main_win) {
    if (!main_win) return;

    // Frame geometry, not the client rect: attaching to the client right edge
    // tucks this window under the emulator's decoration by the border width.
    const QRect mf = main_win->frameGeometry();

    // The work area of the screen the emulator window is actually on — not the
    // primary screen, which would fling the debugger to another monitor.
    const QScreen* scr = main_win->screen();
    if (!scr) scr = QGuiApplication::primaryScreen();
    const QRect avail = scr ? scr->availableGeometry() : QRect();

    const jnext::AttachDecision d = jnext::compute_attached_placement(
        jnext::AttachRect{mf.x(), mf.y(), mf.width(), mf.height()},
        frameGeometry().width(), frameGeometry().height(),
        jnext::AttachRect{avail.x(), avail.y(), avail.width(), avail.height()},
        attach_enabled_, main_win->isFullScreen(), attach_supported_);

    if (!d.placement.reposition)
        return;

    move(d.placement.x, d.placement.y);

    // Second gate (see window_attach.h): the platform NAME is not proof the
    // move took effect. On the development machine an xcb (XWayland) session
    // reported "xcb" and dropped the move anyway. So check that the window
    // actually landed where it was told, and if it repeatedly did not, stop
    // pretending — latch attachment as unsupported and say so, rather than
    // issuing moves into the void on every drag.
    //
    // Deferred, not immediate: X11 needs a server round trip before the new
    // geometry is readable, so an immediate compare would report failure for
    // moves that are about to succeed.
    //
    // Sequenced through AttachMoveTracker, NOT with a captured target: a drag
    // delivers Move events every ~30 ms, so several checks are in flight at
    // once and all but the newest are comparing against a target the user has
    // already moved on from. Scoring those as misses turned an ordinary drag
    // into a permanent disable on a perfectly working platform (found in
    // review; see window_attach.h). Only the newest request is ever checked,
    // and it compares against the tracker's live target.
    const unsigned long long token =
        attach_tracker_.issue_move(d.placement.x, d.placement.y);

    QTimer::singleShot(250, this, [this, token]() {
        if (!attach_tracker_.check_is_current(token))
            return;   // superseded by a newer move — this check is meaningless
        if (!attach_supported_ || !attach_enabled_ || !isVisible())
            return;

        const QPoint got = frameGeometry().topLeft();
        const bool landed = jnext::move_landed(
            attach_tracker_.want_x, attach_tracker_.want_y, got.x(), got.y());
        if (!attach_tracker_.record_landing(landed))
            return;

        give_up_on_attachment();
    });
}

void DebuggerWindow::give_up_on_attachment() {
    // `attach_supported_ = false` alone stops every further move:
    // compute_attached_placement()'s FIRST check is positioning_supported, so
    // no placement is issued regardless of the user's toggle.
    //
    // `attach_enabled_` is deliberately NOT touched. It is the user's stored
    // preference - save_geometry() writes it to "debugger/attached" (config_keys::KeyId::DebuggerAttached) on every
    // close — and this is the PLATFORM giving up, not the user turning
    // attachment off. Clearing it here silently downgraded that preference to
    // false for the next session, so a machine where attachment works (or a
    // transiently uncooperative WM) would come back detached and never retry.
    // Review round 2 caught this contradicting the very comment that used to
    // sit above it. The unchecked checkbox below is presentation only.
    attach_supported_ = false;

    if (attach_action_) {
        const QSignalBlocker blocker(attach_action_);
        attach_action_->setChecked(false);
        // Deliberately left ENABLED. A measured give-up is recoverable — the
        // window system may have been transiently uncooperative, or the user
        // may have moved the window to a different screen — so re-ticking this
        // retries from a clean slate. Only a platform that CANNOT position
        // windows at all (Wayland, detected by name) leaves the item disabled,
        // because there retrying is guaranteed to fail.
        attach_action_->setEnabled(!attach_platform_blocked_);
        attach_action_->setToolTip(
            tr("Attachment stopped: the window manager ignored the last %1 move "
               "requests. Re-enable to try again.")
                .arg(jnext::kAttachFailuresBeforeGivingUp));
    }
    if (statusBar()) {
        statusBar()->showMessage(
            tr("Debugger window attachment stopped: the window manager ignored "
               "the move requests. Re-enable it from the Window menu to retry."),
            8000);
    }
}

bool DebuggerWindow::read_saved_attach() {
    migrate_legacy_config();
    QSettings settings(debugger_config_path(), QSettings::IniFormat);
    return settings.value(config_key(config_keys::KeyId::DebuggerAttached), true).toBool();
}

void DebuggerWindow::write_saved_attach(bool on) {
    QDir().mkpath(jnext_config_dir());
    QSettings settings(debugger_config_path(), QSettings::IniFormat);
    settings.setValue(config_key(config_keys::KeyId::DebuggerAttached), on);
}

void DebuggerWindow::adopt_saved_settings() {
    const bool attached = read_saved_attach();
    if (attached != attach_saved_) set_attach_enabled(attached);
    const bool physical = QSettings(debugger_config_path(), QSettings::IniFormat)
        .value(config_key(config_keys::KeyId::DebuggerPhysicalAddresses), false).toBool();
    if (physical != physical_saved_) {
        physical_saved_ = physical;
        if (physical_action_) physical_action_->setChecked(physical);
        set_address_style(physical ? jnext::dbg::AddressStyle::Physical : jnext::dbg::AddressStyle::Friendly);
    }
}

void DebuggerWindow::set_attach_enabled(bool on) {
    attach_enabled_ = on;
    attach_saved_   = on;   // the toggle IS a change of the saved setting (written below)

    if (on && !attach_platform_blocked_) {
        // An explicit re-enable is the recovery path from a measured give-up:
        // clear the failure history and let the platform prove itself again.
        // Without this the latch was permanent for the life of the process —
        // toggling the debugger off and on does not help, because
        // DebuggerManager::ensure_window() reuses the existing window.
        attach_supported_ = true;
        attach_tracker_.reset_failures();
        if (attach_action_) attach_action_->setToolTip(QString());
    }

    // Same form as the ctor: a greyed-out item (Wayland) is never ticked.
    if (attach_action_) attach_action_->setChecked(on && attach_supported_);

    write_saved_attach(on);

    if (on && debugger_mgr_) {
        // Snap back into place immediately rather than waiting for the user to
        // drag the emulator window.
        debugger_mgr_->reposition_debugger_window();
    } else if (!on) {
        // Remember where the user leaves it from here on.
        save_geometry();
    }

    if (statusBar()) {
        const char* reason = on
            ? nullptr
            : jnext::attach_status_reason(jnext::AttachStatus::Disabled);
        statusBar()->showMessage(
            on ? tr("Debugger window attached to the emulator window")
               : tr("Debugger window detached (%1)").arg(QString::fromUtf8(reason)),
            4000);
    }
}

void DebuggerWindow::create_panels() {
    // --- Create panels ---
    cpu_panel_ = new CpuPanel(&dbg_);
    // GH #368: a refused or malformed register edit, held against update_rewind_ui()'s rewrite.
    connect(cpu_panel_, &CpuPanel::message, this, &DebuggerWindow::show_rewind_refusal);
    // GH #366 - a register click or menu entry shows its value (wired where the targets exist, below).
    disasm_panel_ = new DisasmPanel(&dbg_);
    memory_panel_ = new MemoryPanel(&dbg_);
    memory_panel_->setMinimumHeight(320);
    // GH #370: the Memory panel's tool messages, held like a refusal; a match moves the Disassembly.
    connect(memory_panel_, &MemoryPanel::message, this, &DebuggerWindow::show_rewind_refusal);
    connect(memory_panel_, &MemoryPanel::show_in_disassembly_requested, disasm_panel_,
            &DisasmPanel::show_address);
    video_panel_ = new VideoPanel(&dbg_);
    sprite_panel_ = new SpritePanel(&dbg_);
    graphics_panel_ = new GraphicsPanel(&dbg_);   // GH #371
    copper_panel_ = new CopperPanel(&dbg_);
    nextreg_panel_ = new NextRegPanel(&dbg_);
    connect(nextreg_panel_, &NextRegPanel::view_changed, this, [this]() {
        if (panel_on_show(nextreg_panel_)) nextreg_panel_->refresh();   // a row scrolled into view is read then
    });
    audio_panel_ = new AudioPanel(&dbg_);
    watch_panel_ = new WatchPanel();

    // --- Helper: wrap a widget in a titled QGroupBox ---
    auto make_group = [](const QString& title, QWidget* content) -> QGroupBox* {
        auto* box = new QGroupBox(title);
        palette_tint::follow(box, [](const QPalette& p) {
            return "QGroupBox { font-weight: bold; border: 1px solid " +
                   palette_tint::css(palette_tint::surface(p, QColor(0xC0, 0xC0, 0xC0))) + ";"
                   "  margin-top: 18px; padding-top: 8px; }"
                   "QGroupBox::title { subcontrol-origin: margin;"
                   "  subcontrol-position: top left; padding: 3px 8px;"
                   "  background: " + palette_tint::css(palette_tint::surface(p, QColor(0xD8, 0xD8, 0xD8))) + "; }";
        });
        auto* lay = new QVBoxLayout(box);
        lay->setContentsMargins(4, 6, 4, 4);
        lay->addWidget(content);
        return box;
    };

    // GH #26 WP5 — the Script tab (dsl-frontend.md §6.4). Its host is the
    // manager's, handed over in set_debugger_manager().
    script_panel_ = new ScriptPanel();
    // CAP-SRC — the source view and its steps (the manager wires the buttons
    // in set_debugger_manager()).
    source_panel_ = new SourcePanel(&dbg_);
    // GH #366 - every label the backend knows, filterable.
    symbols_panel_ = new SymbolsPanel(&dbg_);

    stack_panel_ = new StackPanel(&dbg_);
    callstack_panel_ = new CallStackPanel(&dbg_);
    variables_panel_ = new VariablesPanel(&dbg_);   // GH #435
    breakpoint_panel_ = new BreakpointPanel();

    // GH #220 — no panel-to-panel wiring here any more. Both panels follow the
    // GUI's BreakpointModel (DebuggerManager::ensure_window() hands it to them),
    // so the list and the gutter track it without either of them (or any
    // mutation route) knowing the other exists. The two hand-wired directions
    // this replaced had each shipped broken once.

    // GH #423 - the Source tab's "Show in Disassembly".
    connect(source_panel_, &SourcePanel::show_address_requested, disasm_panel_,
            &DisasmPanel::show_address);

    // GH #366 - the CPU panel's register shortcuts.
    connect(cpu_panel_, &CpuPanel::show_in_disassembly_requested, disasm_panel_, &DisasmPanel::show_address);
    connect(cpu_panel_, &CpuPanel::show_in_memory_requested, this, &DebuggerWindow::show_in_memory);
    connect(cpu_panel_, &CpuPanel::show_in_source_requested, this, [this](uint16_t addr) {
        source_panel_->show_address(addr);
        raise_panel(source_panel_);
    });

    // GH #530 - a dropped CPU write in the Audio tab names the OUT that was discarded.
    connect(audio_panel_, &AudioPanel::show_in_disassembly_requested, disasm_panel_, &DisasmPanel::show_address);
    // GH #531 - the Log or Tracker sub-tab asks the backend to record the audio write log, and GH #536 - the
    // Scopes sub-tab asks for the source tap, only while it is the shown one, so a sub-tab change re-derives
    // what the Audio panel asks for (GH #498).
    connect(audio_panel_, &AudioPanel::sub_tab_changed, this, &DebuggerWindow::panels_on_show_changed);
    connect(audio_panel_, &AudioPanel::rewind_to_frame_requested, this, [this](uint32_t frame) {
        if (debugger_mgr_) debugger_mgr_->on_rewind_to_frame(frame);
    });

    // GH #366 - the Symbols tab asks for a place to be shown.
    connect(symbols_panel_, &SymbolsPanel::show_in_disassembly_requested, disasm_panel_, &DisasmPanel::show_address);
    connect(symbols_panel_, &SymbolsPanel::show_in_memory_requested, this, &DebuggerWindow::show_in_memory);
    connect(symbols_panel_, &SymbolsPanel::show_in_source_requested, this, [this](uint16_t addr) {
        source_panel_->show_address(addr);
        raise_panel(source_panel_);
    });

    // GH #366 - Follow on a memory operand shows it in the Memory panel; a history change refreshes
    // the Back/Forward enabled state.
    connect(disasm_panel_, &DisasmPanel::show_in_memory_requested, this, &DebuggerWindow::show_in_memory);
    connect(source_panel_, &SourcePanel::show_memory_requested, this, &DebuggerWindow::show_in_memory);
    connect(disasm_panel_, &DisasmPanel::history_changed, this, &DebuggerWindow::update_nav_actions);
    connect(source_panel_, &SourcePanel::history_changed, this, &DebuggerWindow::update_nav_actions);

    // GH #347 - selection sync, both ways, and the Disassembly menu's Show in Source. The
    // Disassembly tells the Source tab only of selections the user made; the Source tab tells it
    // only of cursor moves, and asks it to scroll only for a move the user made there.
    connect(disasm_panel_, &DisasmPanel::selection_changed, source_panel_, &SourcePanel::set_disasm_selection);
    connect(source_panel_, &SourcePanel::source_lines_selected, disasm_panel_,
            [this](const QString& file, int first, int last, bool reveal) {
                disasm_panel_->set_source_lines(file.toStdString(), first, last, reveal);
            });
    connect(disasm_panel_, &DisasmPanel::show_source_requested, this, [this](uint16_t addr) {
        source_panel_->show_address(addr);
        raise_panel(source_panel_);
    });

    // GH #435 - the frame is chosen in either place and the other follows. The mapping (Call Stack row i is C frame i + 1) is
    // written once, in VariablesPanel; select_row() does not emit, so there is no loop.
    connect(callstack_panel_, &CallStackPanel::call_selected, variables_panel_,
            [this](int row) {
                variables_panel_->select_frame(VariablesPanel::frame_of_call_row(row));
                // a choice select_frame() ignored (the machine runs) leaves the Call Stack on the frame the tree shows
                callstack_panel_->select_row(variables_panel_->call_stack_row());
            });
    // GH #435 - Watch on a variable: a row of the Watches tab, which stays where it is
    connect(variables_panel_, &VariablesPanel::watch_requested, watch_panel_, &WatchPanel::add_c_watch);
    connect(variables_panel_, &VariablesPanel::frame_changed, callstack_panel_,
            [this](int) { callstack_panel_->select_row(variables_panel_->call_stack_row()); });

    mmu_panel_ = new MmuPanel(&dbg_);

    auto* disasm_box = make_group(tr("Disassembly"), disasm_panel_);

    // GH #377: the panel table, in src/debugger/dock_layout.h's kPanelIds order. Adding a panel is one
    // row here plus its token in kDefaultLayoutText. The Disassembly is not a row: it is the central
    // widget (Qt does not support a main window without one, and every stop lands in it).
    struct Row { const char* id; QString title; QWidget* panel; };
    const Row table[] = {
        {"video",      tr("Video"),         video_panel_},
        {"sprites",    tr("Sprites"),       sprite_panel_},
        {"graphics",   tr("Graphics"),      graphics_panel_},
        {"copper",     tr("Copper"),        copper_panel_},
        {"nextreg",    tr("NextREG"),       nextreg_panel_},
        {"audio",      tr("Audio"),         audio_panel_},
        {"script",     tr("Script"),        script_panel_},
        {"source",     tr("Source"),        source_panel_},
        {"symbols",    tr("Symbols"),       symbols_panel_},
        {"cpu",        tr("CPU Registers"), cpu_panel_},
        {"mmu",        tr("MMU"),           mmu_panel_},
        {"stack",      tr("Stack"),         stack_panel_},
        {"callstack",  tr("Call Stack"),    callstack_panel_},
        {"memory",     tr("Memory"),        memory_panel_},
        {"watches",    tr("Watches"),       watch_panel_},
        {"variables",  tr("Variables"),     variables_panel_},
        {"breakpoints", tr("Breakpoints"),  breakpoint_panel_},
    };
    static_assert(sizeof(table) / sizeof(table[0]) == jnext::dock::kPanelCount,
                  "the panel table must have one row per kPanelIds entry");

    // GH #114: the panels live inside a scroll area so the window can be made
    // SMALLER than their combined minimum size and panned instead. The panel
    // minimums are real (a hex dump or a disassembly listing below a certain
    // size is useless), so they stay — what changes is that falling below them
    // now produces scrollbars rather than a window that refuses to shrink and
    // hangs off a small screen.
    //
    // GH #377: the scrolled widget is the dock host, an inner QMainWindow with Qt::Widget flags
    // (docks cannot sit in a scroll area of the window that owns them, and docks on THIS window would
    // make its minimum the sum of theirs: the unshrinkable window again).
    //
    // Only the central widget is scrolled. The debug-controls toolbar is a
    // QMainWindow toolbar (addToolBar, see set_debugger_manager) and therefore
    // OUTSIDE this scroll area, which is what keeps the button bar on screen at
    // every window size.
    dock_host_ = new QMainWindow(nullptr, Qt::Widget);
    dock_host_->setCentralWidget(disasm_box);
    dock_host_->setTabPosition(Qt::AllDockWidgetAreas, QTabWidget::North);
    // Both bottom corners to the bottom area: the bottom row spans the width, as it always did.
    dock_host_->setCorner(Qt::BottomLeftCorner, Qt::BottomDockWidgetArea);
    dock_host_->setCorner(Qt::BottomRightCorner, Qt::BottomDockWidgetArea);
    dock_host_->installEventFilter(this);   // eventFilter(): tune the tab bars Qt creates
    for (std::size_t i = 0; i < jnext::dock::kPanelCount; ++i) {
        // The left column of tabs had setMinimumWidth(380), an explicit minimum that overrides a page's own
        // minimumSizeHint (Video's is 700 and its sizeHint 600): the opening fit then widens the column to
        // what the pages WANT. Kept per panel, so the same holds wherever the user docks them.
        if (default_area_of(table[i].id) == jnext::dock::Area::Left)
            table[i].panel->setMinimumWidth(kLeftColumnMinWidth);
        auto* dock = new QDockWidget(table[i].title, dock_host_);
        dock->setObjectName(QString::fromLatin1(table[i].id));
        dock->setWidget(table[i].panel);
        docks_.push_back(dock);
        // GH #498: the panel_on_show() answers change with a dock's visibility (the shown tab of its group
        // changed, closed, reopened) and with floating. A tab switch makes one dock visible and another
        // not-visible-but-not-hidden: it is announced once, by the dock that became visible; a close is
        // announced by the dock that is now hidden (an implicit hide with the window is not a change).
        connect(dock, &QDockWidget::visibilityChanged, this, [this, dock](bool visible) {
            if (!applying_layout_ && (visible || dock->isHidden())) emit panels_on_show_changed();
        });
        connect(dock, &QDockWidget::topLevelChanged, this, [this](bool) {
            if (!applying_layout_) emit panels_on_show_changed();
        });
        // A tabbed-away dock is still visible to Qt, so its panel gets no showEvent when its tab is
        // selected; the Graphics panel draws only while on show and no tick redraws a paused window that
        // did not change, so it is told when its dock becomes the shown one (it re-checks on_show()).
        if (std::string(table[i].id) == "graphics") {
            QPointer<QWidget> gp = table[i].panel;
            connect(dock, &QDockWidget::visibilityChanged, this, [this, gp](bool visible) {
                if (!visible) return;
                QTimer::singleShot(0, this, [gp]() { if (auto* g = qobject_cast<GraphicsPanel*>(gp.data())) g->refresh(); });
            });
        }
    }

    // Epic #486 R1.3: the panels a missing capability replaces with its reason (the others, such as the CPU
    // and MMU panels, grey their own fields).
    gate_panel_(Surface::MemoryView, memory_panel_);
    gate_panel_(Surface::MemoryView, stack_panel_);
    gate_panel_(Surface::MemoryView, disasm_panel_);   // unreadable target: its reason, never 00/NOP rows
    gate_panel_(Surface::MemoryView, watch_panel_);
    gate_panel_(Surface::MemoryView, variables_panel_);
    gate_panel_(Surface::NextRegView, nextreg_panel_);
    gate_panel_(Surface::SpritesView, sprite_panel_);
    gate_panel_(Surface::ScriptsCmd, script_panel_);
    gate_panel_(Surface::VideoView, video_panel_);
    gate_panel_(Surface::VideoView, graphics_panel_);
    gate_panel_(Surface::CopperView, copper_panel_);
    gate_panel_(Surface::AudioView, audio_panel_);

    auto* scroll = new QScrollArea();
    scroll->setWidget(dock_host_);
    scroll->setWidgetResizable(true);   // the host still fills a roomy window
    scroll->setFrameShape(QFrame::NoFrame);
    setCentralWidget(scroll);
}

// Whether a new tab bar has scroll buttons comes from the style (SH_TabBar_PreferNoArrows, which the macOS
// style sets): without them a bar's minimum width is the sum of its tabs, and nine tabs make the left column
// wider than its widest panel. Every group's tab bar gets scroll buttons, whenever Qt makes one (a drag
// creates them on the fly), as the QTabWidget this window used to have scrolled.
void DebuggerWindow::tune_tab_bars() {
    for (QTabBar* bar : dock_host_->findChildren<QTabBar*>(QString(), Qt::FindDirectChildrenOnly))
        bar->setUsesScrollButtons(true);
}

// A tabbed-away dock is not laid out by Qt until it is shown (it keeps whatever size it was created with:
// 187 px wide for the Memory panel), so a panel read while it is not the shown tab would be drawn at that.
// Give each one the size of its group's shown dock.
void DebuggerWindow::size_hidden_tabs() {
    for (QDockWidget* d : docks_) {
        if (d->isFloating() || d->isHidden()) continue;
        QDockWidget* s = shown_dock_of(d);
        if (s == d) continue;
        const QSize want = s->size().expandedTo(d->sizeHint());
        if (d->size() != want) d->resize(want);
    }
}

bool DebuggerWindow::eventFilter(QObject* watched, QEvent* event) {
    if (watched == dock_host_ && event->type() == QEvent::ChildAdded && !tab_bars_tune_queued_) {
        tab_bars_tune_queued_ = true;
        QTimer::singleShot(0, this, [this]() { tab_bars_tune_queued_ = false; tune_tab_bars(); });
    }
    return QMainWindow::eventFilter(watched, event);
}

void DebuggerWindow::raise_panel(QWidget* panel) {
    for (QDockWidget* d : docks_) {
        if (d->widget() != panel) continue;
        if (d->isHidden()) d->show();
        d->raise();
        if (d->isFloating()) d->activateWindow();
        return;
    }
}

int DebuggerWindow::tab_bar_height_of(QDockWidget* d) const {
    if (dock_host_->tabifiedDockWidgets(d).isEmpty()) return 0;
    for (QTabBar* bar : dock_host_->findChildren<QTabBar*>(QString(), Qt::FindDirectChildrenOnly))
        for (int i = 0; i < bar->count(); ++i)
            if (bar->tabText(i) == d->windowTitle()) return bar->isHidden() ? 0 : bar->height();   // not isVisible(): the window closes (hides) before its last save
    return 0;
}

QDockWidget* DebuggerWindow::shown_dock_of(QDockWidget* d) const {
    const QList<QDockWidget*> group = dock_host_->tabifiedDockWidgets(d);
    if (group.isEmpty()) return d;
    // The group's tab bar says which tab is shown, also before the window has been mapped.
    for (QTabBar* bar : dock_host_->findChildren<QTabBar*>(QString(), Qt::FindDirectChildrenOnly)) {
        bool mine = false;
        for (int i = 0; i < bar->count(); ++i) mine = mine || bar->tabText(i) == d->windowTitle();
        if (!mine || bar->currentIndex() < 0) continue;
        const QString shown = bar->tabText(bar->currentIndex());
        if (d->windowTitle() == shown) return d;
        for (QDockWidget* t : group) if (t->windowTitle() == shown) return t;
    }
    if (!d->visibleRegion().isEmpty()) return d;
    for (QDockWidget* t : group)
        if (!t->isHidden() && !t->visibleRegion().isEmpty()) return t;
    return d;
}

int DebuggerWindow::left_column_lacking(QDockWidget** shown) const {
    int lacking = 0;
    QDockWidget* worst = nullptr;
    for (QDockWidget* d : docks_) {
        if (d->isFloating() || d->isHidden() ||
            dock_host_->dockWidgetArea(d) != Qt::LeftDockWidgetArea) continue;
        QDockWidget* s = shown_dock_of(d);
        const int l = d->widget()->sizeHint().width() - s->widget()->width();
        if (l > lacking) { lacking = l; worst = s; }
    }
    if (shown) *shown = worst;
    return lacking;
}

void DebuggerWindow::apply_layout(const jnext::dock::Layout& in) {
    using namespace jnext::dock;
    const Layout l = complete(in);
    auto find = [this](const std::string& id) -> QDockWidget* {
        for (std::size_t i = 0; i < kPanelCount; ++i)
            if (id == kPanelIds[i]) return docks_[i];
        return nullptr;
    };
    applying_layout_ = true;   // the docks hide, show and float ~26 times below: announced once, at the end

    // Start from nothing placed: dock every floating panel and take every dock out of the host.
    parked_floats_.clear();
    for (QDockWidget* d : docks_) {
        if (d->isFloating()) d->setFloating(false);
        dock_host_->removeDockWidget(d);
    }

    std::vector<QDockWidget*> shown;
    for (const AreaLine& ln : l.lines) {
        const Qt::DockWidgetArea area = qt_area(ln.area);
        const Qt::Orientation orient = ln.horizontal ? Qt::Horizontal : Qt::Vertical;
        for (const Group& g : ln.groups) {
            QDockWidget* first = find(g.tabs.front());
            if (!first) continue;
            dock_host_->addDockWidget(area, first, orient);
            first->show();
            for (std::size_t k = 1; k < g.tabs.size(); ++k) {
                if (QDockWidget* d = find(g.tabs[k])) {
                    dock_host_->tabifyDockWidget(first, d);
                    d->show();
                }
            }
            if (QDockWidget* s = find(g.tabs[g.shown < g.tabs.size() ? g.shown : 0])) shown.push_back(s);
        }
    }
    for (QDockWidget* s : shown) s->raise();

    for (const Floating& f : l.floats) {
        QDockWidget* d = find(f.id);
        if (!d) continue;
        dock_host_->addDockWidget(qt_area(default_area_of(f.id)), d);
        d->setFloating(true);
        d->setGeometry(f.x, f.y, f.w, f.h);
        if (isVisible()) place_floating(d, QRect(f.x, f.y, f.w, f.h));
        else parked_floats_.insert(d, QRect(f.x, f.y, f.w, f.h));   // a window of its own: shown with this one
    }
    for (const std::string& id : l.closed) {
        QDockWidget* d = find(id);
        if (!d) continue;
        // Parked where it will come back to: tabbed with its first default group-mate that is docked, else
        // in its default area (Window > Panels then reopens it there).
        QDockWidget* mate_dock = nullptr;
        const Layout def = default_layout();
        for (const AreaLine& dl : def.lines)
            for (const Group& dg : dl.groups) {
                if (std::find(dg.tabs.begin(), dg.tabs.end(), id) == dg.tabs.end()) continue;
                for (const std::string& mate : dg.tabs) {
                    QDockWidget* m = mate == id ? nullptr : find(mate);
                    if (m && !m->isHidden() && !m->isFloating() && !mate_dock) mate_dock = m;
                }
            }
        if (mate_dock) dock_host_->tabifyDockWidget(mate_dock, d);
        else dock_host_->addDockWidget(qt_area(default_area_of(id)), d);
        d->close();
    }

    tune_tab_bars();
    layout_text_ = format(l);
    pending_sizes_ = l;
    sizes_pending_ = true;
    if (isVisible()) apply_dock_sizes();
    applying_layout_ = false;
    emit panels_on_show_changed();   // GH #498
}

// A layout's sizes. resizeDocks() before the host has been laid out is not applied (measured), hence
// this runs off the first show, or at once when the window is already up.
void DebuggerWindow::apply_dock_sizes() {
    using namespace jnext::dock;
    if (!sizes_pending_) return;
    sizes_pending_ = false;
    auto find = [this](const std::string& id) -> QDockWidget* {
        for (std::size_t i = 0; i < kPanelCount; ++i)
            if (id == kPanelIds[i]) return docks_[i];
        return nullptr;
    };
    for (const AreaLine& ln : pending_sizes_.lines) {
        std::vector<QDockWidget*> firsts;
        std::vector<QDockWidget*> shown;
        for (const Group& g : ln.groups) {
            QDockWidget* s = find(g.tabs[g.shown < g.tabs.size() ? g.shown : 0]);
            if (!s) continue;
            shown.push_back(s);
            firsts.push_back(s);
        }
        if (shown.empty()) continue;
        const Qt::Orientation along = ln.horizontal ? Qt::Horizontal : Qt::Vertical;
        const Qt::Orientation across = ln.horizontal ? Qt::Vertical : Qt::Horizontal;
        if (ln.thickness > 0)
            dock_host_->resizeDocks({shown.front()}, {ln.thickness}, across);
        // The groups with an extent get it; the others share what is left of the line's length in
        // proportion to what they have (sizes that add up to more than the line are scaled by Qt,
        // which would put the asked extent off).
        const std::size_t n = std::min(ln.groups.size(), shown.size());
        std::vector<int> cur(n);
        int total = 0, given = 0, free_cur = 0;
        bool any = false;
        for (std::size_t i = 0; i < n; ++i) {
            cur[i] = ln.horizontal ? shown[i]->width() : shown[i]->height() + tab_bar_height_of(shown[i]);
            total += cur[i];
            if (ln.groups[i].extent > 0) { any = true; given += ln.groups[i].extent; }
            else free_cur += cur[i];
        }
        QList<int> sizes;
        const int rest = std::max(total - given, 0);
        for (std::size_t i = 0; i < n; ++i) {
            const int e = ln.groups[i].extent;
            sizes.push_back(e > 0 ? e : (free_cur > 0 ? rest * cur[i] / free_cur : cur[i]));
        }
        if (any)
            dock_host_->resizeDocks(QList<QDockWidget*>(firsts.begin(), firsts.begin() + n), sizes, along);
    }
}

// Show a floating panel with its client area at `r`, pulled fully inside the work area of the screen `r`
// lands on (GH #114's contract: a panel saved on a monitor that is gone comes back reachable). The FRAME
// is what has to fit, so the margins Qt measures around the client area once it is shown are counted.
void DebuggerWindow::place_floating(QDockWidget* d, const QRect& r) {
    jnext::AttachRect screen = work_area_of(this);
    for (const QScreen* sc : QGuiApplication::screens())
        if (sc->availableGeometry().contains(r.topLeft())) screen = to_attach_rect(sc->availableGeometry());
    d->setGeometry(r);
    d->show();
    const QRect g = d->geometry();
    const QRect fg = d->frameGeometry();
    const int ml = g.x() - fg.x(), mt = g.y() - fg.y();
    const int mw = fg.width() - g.width(), mh = fg.height() - g.height();
    const jnext::WindowSize sz = jnext::clamp_window_size_to_screen(r.width() + mw, r.height() + mh, screen);
    const jnext::AttachPlacement p = jnext::clamp_window_to_work_area(r.x() - ml, r.y() - mt, sz.w, sz.h, screen);
    d->setGeometry((p.reposition ? p.x : r.x() - ml) + ml, (p.reposition ? p.y : r.y() - mt) + mt,
                   sz.w - mw, sz.h - mh);
}

void DebuggerWindow::reset_layout() {
    apply_layout(jnext::dock::default_layout());
    // The left column opens at least as wide as its widest page wants, as at the first opening.
    QTimer::singleShot(0, this, [this]() {
        QDockWidget* shown = nullptr;
        const int lacking = left_column_lacking(&shown);
        if (lacking > 0 && shown)
            dock_host_->resizeDocks({shown}, {shown->width() + lacking}, Qt::Horizontal);
    });
}

jnext::dock::Layout DebuggerWindow::capture_layout() const {
    using namespace jnext::dock;
    Layout out;
    constexpr Area kAreas[] = {Area::Left, Area::Right, Area::Top, Area::Bottom};

    std::vector<bool> done(docks_.size(), false);
    struct G { std::vector<std::size_t> idx; std::size_t shown = 0; Area area = Area::Left; QPoint pos; QSize size; };
    std::vector<G> groups;

    auto index_of = [this](QDockWidget* d) -> std::size_t {
        for (std::size_t i = 0; i < docks_.size(); ++i) if (docks_[i] == d) return i;
        return docks_.size();
    };

    for (std::size_t i = 0; i < docks_.size(); ++i) {
        QDockWidget* d = docks_[i];
        const std::string id = kPanelIds[i];
        if (parked_floats_.contains(d)) {
            const QRect r = parked_floats_.value(d);
            Floating f;
            f.id = id;
            f.x = clamp_int(r.x(), -32768, 32767); f.y = clamp_int(r.y(), -32768, 32767);
            f.w = clamp_int(r.width(), 1, 32767);  f.h = clamp_int(r.height(), 1, 32767);
            out.floats.push_back(f);
            done[i] = true;
        } else if (d->isHidden()) {
            out.closed.push_back(id);
            done[i] = true;
        } else if (d->isFloating()) {
            const QRect r = d->geometry();
            Floating f;
            f.id = id;
            f.x = clamp_int(r.x(), -32768, 32767); f.y = clamp_int(r.y(), -32768, 32767);
            f.w = clamp_int(r.width(), 1, 32767);  f.h = clamp_int(r.height(), 1, 32767);
            out.floats.push_back(f);
            done[i] = true;
        }
    }

    // The tab bars of the host, by the set of titles they carry.
    const QList<QTabBar*> bars = dock_host_->findChildren<QTabBar*>(QString(), Qt::FindDirectChildrenOnly);

    for (std::size_t i = 0; i < docks_.size(); ++i) {
        if (done[i]) continue;
        QDockWidget* d = docks_[i];
        G g;
        std::vector<QDockWidget*> members{d};
        for (QDockWidget* t : dock_host_->tabifiedDockWidgets(d)) {
            const std::size_t k = index_of(t);
            if (k < docks_.size() && !done[k] && !t->isHidden() && !t->isFloating()) members.push_back(t);
        }
        for (QDockWidget* m : members) done[index_of(m)] = true;

        Area area = Area::Left;
        if (!dock_area_of(dock_host_->dockWidgetArea(d), area)) area = default_area_of(kPanelIds[i]);
        g.area = area;

        // Tab order and the shown tab from the group's tab bar when it has one.
        std::vector<QDockWidget*> ordered = members;
        QDockWidget* shown = nullptr;
        if (members.size() > 1) {
            for (QTabBar* bar : bars) {
                if (bar->count() != static_cast<int>(members.size())) continue;
                std::vector<QDockWidget*> by_bar;
                for (int t = 0; t < bar->count(); ++t)
                    for (QDockWidget* m : members)
                        if (m->windowTitle() == bar->tabText(t)) by_bar.push_back(m);
                if (by_bar.size() != members.size()) continue;
                ordered = by_bar;
                shown = by_bar[static_cast<std::size_t>(clamp_int(bar->currentIndex(), 0, bar->count() - 1))];
                break;
            }
            if (!shown) shown = shown_dock_of(d);
        } else {
            shown = d;
        }
        for (QDockWidget* m : ordered) g.idx.push_back(index_of(m));
        for (std::size_t k = 0; k < ordered.size(); ++k) if (ordered[k] == shown) g.shown = k;
        g.pos = shown->mapTo(dock_host_, QPoint(0, 0));
        // The area's size counts the group's tab bar (resizeDocks() sets it), the dock's own does not: a
        // size read back without it would shrink by the bar's height at every save.
        g.size = shown->size() + QSize(0, tab_bar_height_of(shown));
        groups.push_back(g);
    }

    for (Area a : kAreas) {
        std::vector<const G*> in_area;
        for (const G& g : groups) if (g.area == a) in_area.push_back(&g);
        if (in_area.empty()) continue;
        AreaLine line;
        line.area = a;
        bool horizontal = (a == Area::Top || a == Area::Bottom);
        if (in_area.size() > 1) {
            int minx = in_area[0]->pos.x(), maxx = minx, miny = in_area[0]->pos.y(), maxy = miny;
            for (const G* g : in_area) {
                minx = std::min(minx, g->pos.x()); maxx = std::max(maxx, g->pos.x());
                miny = std::min(miny, g->pos.y()); maxy = std::max(maxy, g->pos.y());
            }
            horizontal = (maxx - minx) > (maxy - miny);
        }
        line.horizontal = horizontal;
        std::sort(in_area.begin(), in_area.end(), [horizontal](const G* x, const G* y) {
            return horizontal ? x->pos.x() < y->pos.x() : x->pos.y() < y->pos.y();
        });
        const QSize first = in_area.front()->size;
        line.thickness = clamp_int(horizontal ? first.height() : first.width(), 0, 32767);
        for (const G* g : in_area) {
            Group grp;
            grp.extent = clamp_int(horizontal ? g->size.width() : g->size.height(), 0, 32767);
            for (std::size_t k : g->idx) grp.tabs.push_back(kPanelIds[k]);
            grp.shown = g->shown;
            line.groups.push_back(grp);
        }
        out.lines.push_back(line);
    }
    return out;
}

bool DebuggerWindow::source_has_focus() const {
    return source_panel_ && source_panel_->has_text_focus();
}

void DebuggerWindow::update_nav_actions() {
    const bool src = source_has_focus();
    const bool back = src ? source_panel_->can_go_back() : (disasm_panel_ && disasm_panel_->can_go_back());
    const bool fwd = src ? source_panel_->can_go_forward() : (disasm_panel_ && disasm_panel_->can_go_forward());
    if (back_action_) back_action_->setEnabled(back);
    if (forward_action_) forward_action_->setEnabled(fwd);
}

void DebuggerWindow::show_in_memory(uint16_t addr) {
    if (!memory_panel_) return;
    memory_panel_->show_address(addr);
    raise_panel(memory_panel_);
}

void DebuggerWindow::activate_follow_pc() {
    if (disasm_panel_) disasm_panel_->activate_follow_pc();
    if (source_panel_) source_panel_->follow_pc();
}

bool DebuggerWindow::prompt_bp_address(const QString& title, uint16_t& addr,
                                       jnext::dbg::MemSpace* space, QString* source_line) {
    const bool page = space != nullptr;
    QDialog dlg(this);
    dlg.setWindowTitle(title);
    dlg.setMinimumWidth(400);

    auto* form = new QFormLayout(&dlg);
    auto* addr_edit = new QLineEdit(&dlg);
    addr_edit->setPlaceholderText(page ? "e.g. 4000, $4000, a symbol or file.bas:12"
                                       : "e.g. 4000, $4000 or a symbol");
    form->addRow(page ? tr("Address, symbol or file:line:") : tr("Address or symbol:"),
                 addr_edit);

    auto* error = new QLabel(&dlg);
    error->setObjectName(QStringLiteral("bp_dialog_error"));
    error->setWordWrap(true);
    error->setStyleSheet(QStringLiteral("color: #c00000;"));
    error->hide();
    form->addRow(error);

    auto* buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);

    // Text that resolves to nothing shows the dialog again with the reason;
    // only Cancel gives up.
    while (dlg.exec() == QDialog::Accepted) {
        const std::string text = addr_edit->text().trimmed().toStdString();
        // CAP-SYM: hex ($ / 0x prefixes optional), else a loaded symbol name;
        // `@name` forces the symbol (OD-12).
        if (const auto resolved = dbg_.symbols().resolve_key(text)) {
            addr = resolved->addr;
            // A name keeps the memory it was assembled for (see the Breakpoints
            // panel's Add dialog).
            if (space) *space = resolved->space ? *resolved->space : jnext::dbg::MemSpace::cpu();
            return true;
        }
        // CAP-SRC: a source line is one breakpoint armed at every place it
        // compiled to, each tied to the memory that supplies it (one group), as
        // in the Breakpoints panel's Add dialog.
        QString reason;
        if (space) {
            const SourceResolution src = dbg_.source_map().resolve(text);
            if (!src.starts.empty()) {
                *space = jnext::dbg::MemSpace::cpu();
                *source_line = QString::fromStdString(text);
                return true;
            } else if (!src.error.empty()) {
                reason = QString::fromStdString(src.error);
            }
        }
        if (reason.isEmpty())
            reason = (page ? tr("Not an address, symbol or source line: %1")
                           : tr("Not an address or symbol: %1"))
                         .arg(addr_edit->text().trimmed());
        error->setText(reason);
        error->show();
    }
    return false;
}

void DebuggerWindow::show_add_data_bp_dialog(int type) {
    QString type_name;
    switch (type) {
        case BreakpointModel::Read:      type_name = "Read"; break;
        case BreakpointModel::Write:     type_name = "Write"; break;
        case BreakpointModel::ReadWrite: type_name = "Read/Write"; break;
        default:                         type_name = "Data"; break;
    }

    uint16_t addr = 0;
    if (!prompt_bp_address(tr("Add %1 Breakpoint").arg(type_name), addr)) return;

    // GH #220 — no repaint here. The model notifies, the Breakpoints panel
    // redraws, and the disassembly gutter correctly does not: it draws Execute
    // breakpoints only, and this route touches none.
    if (BreakpointModel* m = breakpoint_model()) m->add(type, addr);
}

// GH #215 — an Execute breakpoint, the one a user reaches for first. The
// model's notification carries the Execute kind, so the gutter redraws without
// this site remembering to repaint it.
void DebuggerWindow::show_add_exec_bp_dialog() {
    uint16_t addr = 0;
    jnext::dbg::MemSpace space = jnext::dbg::MemSpace::cpu();
    QString source_line;
    if (!prompt_bp_address(tr("Add Execute Breakpoint"), addr, &space, &source_line)) return;

    if (BreakpointModel* m = breakpoint_model()) {
        if (!source_line.isEmpty()) m->add_source_line(source_line);
        else                        m->add(BreakpointModel::Execute, addr, space);
    }
}

// GH #388 - the Enable Coverage check mirrors the backend, which may have been
// switched on without this window (--coverage, or another client).
void DebuggerWindow::sync_coverage_action() {
    if (coverage_enable_action_)
        coverage_enable_action_->setChecked(dbg_.mem_coverage_enabled());
}

void DebuggerWindow::set_address_style(jnext::dbg::AddressStyle style) {
    address_style_ = style;
    if (physical_action_) physical_action_->setChecked(style == jnext::dbg::AddressStyle::Physical);
    apply_address_style();
    refresh_panels();
}

// GH #360: one style, held here, handed to every panel that names a memory.
void DebuggerWindow::apply_address_style() {
    if (disasm_panel_) disasm_panel_->set_address_style(address_style_);
    if (memory_panel_) memory_panel_->set_address_style(address_style_);
    if (mmu_panel_) mmu_panel_->set_address_style(address_style_);
    if (watch_panel_) watch_panel_->set_address_style(address_style_);
    if (stack_panel_) stack_panel_->set_address_style(address_style_);
    if (callstack_panel_) callstack_panel_->set_address_style(address_style_);
    if (variables_panel_) variables_panel_->set_address_style(address_style_);
    if (source_panel_) source_panel_->set_address_style(address_style_);
    if (symbols_panel_) symbols_panel_->set_address_style(address_style_);
    if (BreakpointModel* m = breakpoint_model()) m->set_address_style(address_style_);
}

void DebuggerWindow::refresh_panels() {
    refresh_capabilities();   // epic #486 R1.3: only on change; it refreshes the panels it just un-greyed
    refresh_panels_content_();
}

void DebuggerWindow::refresh_panels_content_() {
    // GH #342: settle a pending landing first, so the panels that hold the
    // symbol table by pointer read the processed state.
    (void)dbg_.source_map_status();
    sync_coverage_action();
    // A panel whose capability is missing shows its reason and asks the target for nothing. A panel that is not on show (a
    // tabbed-away or closed dock) asks for nothing either: on a remote target each read is a round trip, and the NextREG
    // panel alone is 256 of them at every stop. It refreshes when it comes on show (panels_on_show_changed, which the
    // manager answers with a refresh of a paused window). A window that is not visible keeps every panel current, as
    // nothing is on show there to tell the two apart.
    auto live = [this](QWidget* p) { return p && !placeholdered_(p) && (!isVisible() || panel_on_show(p)); };
    if (cpu_panel_) cpu_panel_->refresh();
    if (symbols_panel_) symbols_panel_->refresh();   // GH #366
    if (disasm_panel_) disasm_panel_->refresh();
    if (live(memory_panel_)) memory_panel_->refresh();
    if (live(video_panel_)) video_panel_->refresh();
    if (live(sprite_panel_)) sprite_panel_->refresh();
    if (live(graphics_panel_)) graphics_panel_->refresh();   // GH #371
    if (live(copper_panel_)) copper_panel_->refresh();
    if (live(nextreg_panel_)) nextreg_panel_->refresh();
    if (live(audio_panel_)) audio_panel_->refresh();
    if (live(watch_panel_)) watch_panel_->refresh();
    if (mmu_panel_) mmu_panel_->refresh();
    if (live(stack_panel_)) stack_panel_->refresh();
    // The Variables panel's frame selection is carried by the Call Stack's rows, so that one refreshes for either.
    const bool vars_on = live(variables_panel_);
    if (callstack_panel_ && (live(callstack_panel_) || vars_on)) callstack_panel_->refresh();
    // GH #435 - after the Call Stack, which a refresh may have rebuilt: its selection then follows the chosen frame
    if (vars_on) {
        variables_panel_->refresh();
        if (callstack_panel_) callstack_panel_->select_row(variables_panel_->call_stack_row());
    }
    if (breakpoint_panel_) breakpoint_panel_->refresh();
    if (script_panel_ && !placeholdered_(script_panel_)) script_panel_->refresh();
    if (source_panel_) source_panel_->refresh();
    update_rewind_ui();
}

// ---- Epic #486 R1.3: greying by capability --------------------------------

QObject* DebuggerWindow::gate_(Surface surface, QObject* w, bool ok) {
    if (!w) return w;
    Gated g{w, surface, ok, QString(), nullptr};
    // A widget's own tooltip is kept to restore; an action's default tooltip (its text) is restored by
    // an empty one.
    if (auto* widget = qobject_cast<QWidget*>(w)) g.tip = widget->toolTip();
    gated_.push_back(g);
    apply_gate_(gated_.back());
    return w;
}

void DebuggerWindow::gate_panel_(Surface surface, QWidget* panel) {
    if (!panel) return;
    Gated g{panel, surface, true, QString(), new jnext::dbggate::PanelPlaceholder(panel)};
    gated_.push_back(g);
}

void DebuggerWindow::set_state_(QObject* w, bool ok) {
    if (!w) return;
    for (Gated& g : gated_) {
        if (g.w != w || g.ph) continue;
        g.ok = ok;
        apply_gate_(g);
        return;
    }
}

void DebuggerWindow::set_normal_tip_(QObject* w, const QString& tip) {
    for (Gated& g : gated_) {
        if (g.w != w || g.ph) continue;
        g.tip = tip;
        apply_gate_(g);
        return;
    }
    if (auto* widget = qobject_cast<QWidget*>(w)) widget->setToolTip(tip);
}

void DebuggerWindow::apply_gate_(Gated& g) {
    const std::optional<jnext::dbg::Capability> miss = jnext::dbggate::first_missing(g.s, view_.caps);
    if (g.ph) {
        if (miss) g.ph->show_reason(jnext::dbggate::unavailable_text(view_, *miss));
        else      g.ph->hide_reason();
        return;
    }
    const bool enable = g.ok && !miss;
    const QString tip = miss ? jnext::dbggate::unavailable_tooltip(view_, *miss) : g.tip;
    if (auto* a = qobject_cast<QAction*>(g.w)) {
        a->setEnabled(enable);
        a->setToolTip(tip);
    } else if (auto* widget = qobject_cast<QWidget*>(g.w)) {
        widget->setEnabled(enable);
        widget->setToolTip(tip);
    }
}

bool DebuggerWindow::placeholdered_(const QWidget* panel) const {
    for (const Gated& g : gated_)
        if (g.ph && g.w == panel) return g.ph->active();
    return false;
}

void DebuggerWindow::set_capability_view_for_test(std::optional<jnext::dbggate::CapabilityView> v) {
    view_override_ = std::move(v);
    refresh_capabilities();
}

std::vector<std::pair<jnext::dbggate::Surface, QObject*>> DebuggerWindow::gated_for_test() const {
    std::vector<std::pair<jnext::dbggate::Surface, QObject*>> out;
    for (const Gated& g : gated_) out.emplace_back(g.s, g.w);
    return out;
}

jnext::dbggate::PanelPlaceholder* DebuggerWindow::placeholder_for_test(const QWidget* panel) const {
    for (const Gated& g : gated_)
        if (g.ph && g.w == panel) return g.ph;
    return nullptr;
}

// The one reader of what the facade says. Applies only when it differs from what was applied last, so
// the per-tick calls (a pause edge, the 4 Hz running refresh) cost one comparison.
void DebuggerWindow::refresh_capabilities() {
    jnext::dbggate::CapabilityView v;
    if (view_override_) v = *view_override_;
    else if (backend()) v = jnext::dbggate::CapabilityView::of(*backend());
    else return;
    if (view_applied_ && v == view_) return;

    std::vector<bool> was_shown;
    for (const Gated& g : gated_) was_shown.push_back(g.ph && g.ph->active());
    view_ = std::move(v);
    view_applied_ = true;
    ++view_applies_;
    for (Gated& g : gated_) apply_gate_(g);
    // a placeholder that went away: its panel was not refreshed while it was up
    bool revealed = false;
    bool changed = false;   // some placeholder went up or came down: what is on show changed
    for (size_t i = 0; i < gated_.size(); ++i) {
        if (was_shown[i] && !gated_[i].ph->active()) revealed = true;
        if (gated_[i].ph && was_shown[i] != gated_[i].ph->active()) changed = true;
    }

    if (cpu_panel_) cpu_panel_->set_capabilities(view_);
    if (mmu_panel_) mmu_panel_->set_capabilities(view_);
    if (disasm_panel_) disasm_panel_->set_capabilities(view_);
    if (stack_panel_) stack_panel_->set_capabilities(view_);
    if (source_panel_) source_panel_->set_capabilities(view_);
    if (memory_panel_) memory_panel_->set_capabilities(view_);
    if (breakpoint_panel_) breakpoint_panel_->set_capabilities(view_);
    if (callstack_panel_) callstack_panel_->set_capabilities(view_);
    update_target_banner_();
    if (revealed) refresh_panels_content_();
    if (changed) emit panels_on_show_changed();   // the manager re-derives the data it asks for
}

void DebuggerWindow::add_remote_target_action(QAction* action) {
    if (debug_menu_ && action) debug_menu_->addAction(action);
}

void DebuggerWindow::set_lost_notice(const QString& text) {
    if (text.isEmpty()) {
        if (lost_box_) lost_box_->hide();
        return;
    }
    if (!lost_box_) {
        lost_box_ = new QWidget(this);
        lost_box_->setObjectName(QStringLiteral("lost_notice"));
        auto* lay = new QHBoxLayout(lost_box_);
        lay->setContentsMargins(0, 0, 0, 0);
        lost_label_ = new QLabel(lost_box_);
        lost_label_->setObjectName(QStringLiteral("lost_label"));
        lost_label_->setTextFormat(Qt::PlainText);
        lay->addWidget(lost_label_);
        auto* re = new QPushButton(QStringLiteral("Reconnect"), lost_box_);   // no "&": no new Alt key
        re->setObjectName(QStringLiteral("lost_reconnect"));
        auto* dis = new QPushButton(QStringLiteral("Disconnect"), lost_box_);
        dis->setObjectName(QStringLiteral("lost_disconnect"));
        lay->addWidget(re);
        lay->addWidget(dis);
        connect(re, &QPushButton::clicked, this, &DebuggerWindow::reconnect_requested);
        connect(dis, &QPushButton::clicked, this, &DebuggerWindow::disconnect_requested);
        statusBar()->addPermanentWidget(lost_box_);
    }
    lost_label_->setText(text);
    lost_box_->show();
    refresh_capabilities();   // the target has just lost its capabilities: the panels show why now, not at the next stop
}

void DebuggerWindow::update_target_banner_() {
    const jnext::dbg::TargetInfo& info = view_.info;
    if (info.kind != jnext::dbg::TargetKind::Remote) return;
    QString name = jnext::dbggate::display_text(info.name, jnext::dbggate::kNameChars);
    if (name.isEmpty()) name = QStringLiteral("remote target");
    const QString version = jnext::dbggate::display_text(info.version, jnext::dbggate::kNameChars);
    const QString link = jnext::dbggate::display_text(info.link, jnext::dbggate::kNameChars);
    const QString at = link.isEmpty() ? QString() : QStringLiteral(" at ") + link;
    setWindowTitle(QStringLiteral("JNEXT Debugger - Remote: ") + name + at);
    if (!target_label_) {
        target_label_ = new QLabel(this);
        target_label_->setObjectName(QStringLiteral("target_label"));
        target_label_->setTextFormat(Qt::PlainText);
        statusBar()->addPermanentWidget(target_label_);
    }
    target_label_->setText(QStringLiteral("Remote: ") + name + (version.isEmpty() ? QString() : QStringLiteral(" ") + version) + at);
}
