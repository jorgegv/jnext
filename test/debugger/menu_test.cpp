// ===========================================================================
// GH #215 — the debugger's two menu dead ends.
//
// No VHDL oracle: this is host menu wiring, not emulated hardware. The oracle
// is what the running product offers a user who goes looking through the
// menus, which is how both defects were reported (#207's comments).
//
// THE TWO DEFECTS
//
//   1. The debugger's Breakpoints menu offered Add Read, Add Write, Add
//      Read/Write and Clear All — and no Add EXECUTE. Execute is the ordinary
//      PC breakpoint, the one a user reaches for first, and it existed only
//      inside the Breakpoints PANEL's Add dialog (a combo box entry). It is
//      also not a fourth WatchType: it is BreakpointSet::add_pc(), a different
//      container from the watchpoint list, which is why the menu could not
//      simply pass another enum to the existing handler.
//
//   2. The main window has a top-level "De&bug" menu holding Magic Breakpoint
//      and nothing else, while the Debugger toggle sits under View. A user
//      looking for the debugger opens the menu named Debug, finds one
//      unrelated toggle, and concludes it is not in the menus at all. View
//      placement is what the design plan's Phase 7.5 asked for and does not
//      move; the Debug menu gains the SAME QAction, so the two routes cannot
//      disagree about the checked state.
//
// WHAT THESE ROWS ASSERT — the observable effect, never "an entry exists" on
// its own. GH215-02 types an address into the real modal dialog and reads the
// breakpoint back out of the real BreakpointSet, and it checks the address
// landed in pc_breakpoints() and NOT in watchpoints(): an implementation that
// wired Execute to add_watchpoint() would satisfy "a breakpoint appeared".
//
// DRIVING THE MODAL. show_add_exec_bp_dialog() blocks in QDialog::exec()'s
// nested event loop, so the answer has to be armed BEFORE the trigger. The
// watcher below is the quit_gate_test ModalWatcher idiom, widened from
// QMessageBox to any QDialog and taught to type into the address field.
// It records the dialog before answering it, so a row expecting no dialog
// still fails cleanly instead of hanging the suite.
//
// Discriminative — each row was mutation-tested against the product, one
// mutation at a time (the product reverted from a `cp` backup each time):
//   GH215-01/02/03  the Add Execute menu entry removed  -> all three fail
//                   ("Add Execute Breakpoint... not in the Breakpoints menu")
//   GH215-02        alone: the handler switched to add_watchpoint(READ)
//                   -> fails on the pc_breakpoints() half while the
//                   "something was added" half still passes
//   GH215-04/05/06  the debug_menu->addAction(debugger_action_) line removed
//                   -> all three fail
//   GH215-05        a SEPARATE QAction added to the Debug menu instead of the
//                   shared one -> GH215-04 still passes, GH215-05 fails, and
//                   GH215-06 fails on the View entry's checkmark. That is the
//                   pair's reason for existing: "an entry is there" is not
//                   "one shared checked state".
//   GH215-07        is NOT a regression row for this issue and is labelled as
//                   one rather than quietly counted: the toolbar button worked
//                   before the change. It pins the constraint the change had to
//                   preserve — that adding a second menu route did not disturb
//                   the toolbar's own sync path (DebuggerManager::
//                   enabled_changed -> QAction::setChecked).
//
// MainWindow and DebuggerWindow own QWidgets, so a QApplication is required —
// but not a display: main() forces the offscreen QPA platform, the same idiom
// as the other debugger and gui suites.
//
// ---------------------------------------------------------------------------
// GH #218 (groups BPR and BPC) — the same menu, the panel behind it.
//
// #215's Add Execute route refreshed the Breakpoints panel; the three data
// routes next to it in the SAME menu did not, so a Read/Write breakpoint added
// from the menu was invisible until the next pause or step. An audit of every
// site that mutates the BreakpointSet found two more of the same class (Clear
// All, and the disassembly's Break-on-Read/Write context items) and two that
// were already right (the panel's own Add/Edit/Remove, and the gutter's PC
// toggles, which ride DisasmPanel::breakpoint_toggled).
//
// The disassembly gutter is deliberately NOT refreshed on a watchpoint change
// anywhere: it paints bps.has_pc() only, so a watchpoint changes nothing in
// it. That asymmetry with the Execute route is intended, not an omission.
//
// See the group banners below for what each row pins and why it is not
// allowed to touch pause/step/refresh_panels.
// ---------------------------------------------------------------------------
//
// GH #220 (groups BPO and BPX) — the same defect class, closed at the source.
//
// #218 fixed three forgetful call sites by hand. #220 removed the requirement
// to remember: BreakpointSet notifies, and the two panels that draw it
// subscribe. The rows above still pass unchanged — they must, since the refactor
// is not allowed to move any panel update to a different moment — but they all
// drive GUI ROUTES, and every GUI route was already fixed. None of them can tell
// a set that notifies from twelve call sites that were each patched.
//
// So the rows below mutate the BreakpointSet DIRECTLY, with no repaint call
// anywhere near them. That is the future call site the issue is about, in its
// purest form: code that changes the set and tells nobody. On main every one of
// them fails; the panels only catch up on the next refresh_panels() tick.
// ---------------------------------------------------------------------------
//
// Run: ./build/test/debugger_menu_test
// ===========================================================================

#include "core/emulator.h"
#include "core/emulator_config.h"
#include "debug/breakpoints.h"
#include "debug/debug_state.h"
#include "debugger/breakpoint_model.h"
#include "debugger/breakpoint_panel.h"
#include "debugger/debugger_manager.h"
#include "debugger/debugger_window.h"
#include "debugger/disasm_panel.h"
#include "debugger/mmu_panel.h"
#include "debugger/memory_panel.h"
#include "gui/main_window.h"
#include "gui/preferences_dialog.h"
#include "debug/source_search.h"
#include "debugger/source_highlighter.h"
#include "debugger/source_panel.h"
#include "input/emu_fnkeys.h"
#include "memory/mmu.h"
#include "platform/emulator_boot.h"

#include <stdexcept>
#include <array>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QContextMenuEvent>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QSettings>
#include <QImage>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMainWindow>
#include <QMenu>
#include <QMouseEvent>
#include <QComboBox>
#include <QMenuBar>
#include <QPushButton>
#include <QScrollBar>
#include <QTableWidget>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QStatusBar>
#include <QTest>
#include <QWindow>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include "gui/host_shortcuts.h"
#include "menu_accel.h"
#include <QTimer>
#include <QToolBar>

#include <algorithm>
#include <cstdarg>
#include <map>
#include <cstdio>
#include <string>
#include <vector>
#include "../row_id.h"

// ── Test infrastructure (mirrors the other debugger suites) ───────────

namespace {

int g_pass  = 0;
int g_fail  = 0;
int g_total = 0;

struct Result {
    std::string group;
    std::string id;
    bool        passed;
};

std::vector<Result> g_results;
std::string         g_group;

void set_group(const char* name) { g_group = name; }

void check(const char* id, const char* desc, bool cond,
           const std::string& detail = {}) {
    report_row_id(id);
    ++g_total;
    g_results.push_back(Result{g_group, id, cond});
    if (cond) {
        ++g_pass;
        std::printf("  PASS %s: %s\n", id, desc);
    } else {
        ++g_fail;
        std::printf("  FAIL %s: %s", id, desc);
        if (!detail.empty()) std::printf(" [%s]", detail.c_str());
        std::printf("\n");
    }
}

std::string fmt(const char* fmt_str, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt_str);
    std::vsnprintf(buf, sizeof(buf), fmt_str, ap);
    va_end(ap);
    return std::string(buf);
}

/// The visible text: Qt eats the mnemonic '&' and renders "&&" as one '&'.
QString visible(const QString& text) {
    QString out;
    for (int i = 0; i < text.size(); ++i) {
        if (text[i] == u'&') {
            if (i + 1 < text.size() && text[i + 1] == u'&') { out += u'&'; ++i; }
            continue;
        }
        out += text[i];
    }
    return out;
}

/// The menu-bar entry whose VISIBLE title is `title`, or nullptr.
QMenu* menu_named(QMenuBar* bar, const QString& title) {
    for (QAction* a : bar->actions())
        if (a->menu() && visible(a->text()) == title) return a->menu();
    return nullptr;
}

/// The item of `menu` whose VISIBLE text is `text`, or nullptr. Visible text,
/// not raw: which letter carries the mnemonic is accel_test's subject, not
/// this suite's, and a re-lettering there must not break these rows.
QAction* item_named(QMenu* menu, const QString& text) {
    if (!menu) return nullptr;
    for (QAction* a : menu->actions())
        if (visible(a->text()) == text) return a;
    return nullptr;
}

/// Answers the modal dialog a trigger opens: records it, types `typed` into
/// its first QLineEdit, then accepts or rejects. Armed before the trigger,
/// because QDialog::exec() does not return until it is answered.
struct ModalAnswer {
    QString typed;
    bool    accept   = true;
    bool    seen     = false;
    QString title;
};

/// Trigger `action` and answer whatever modal it opens. Both objects live on
/// this frame, which outlives the nested event loop the trigger enters.
void trigger_and_answer(QAction* action, ModalAnswer& ans) {
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, [&ans]() {
        QWidget* w = QApplication::activeModalWidget();
        auto* dlg = qobject_cast<QDialog*>(w);
        if (!dlg) return;
        ans.seen  = true;
        ans.title = dlg->windowTitle();
        if (QLineEdit* edit = dlg->findChild<QLineEdit*>())
            edit->setText(ans.typed);
        if (ans.accept) dlg->accept(); else dlg->reject();
    });
    timer.start(1);
    action->trigger();
    timer.stop();
    QApplication::processEvents();
}

// ── GH #218 helpers: reading the Breakpoints PANEL, driving a popup ───

/// The Breakpoints panel exactly as a user reads it: one "Type $ADDR" string
/// per visible table row, in table order. This — not the BreakpointSet — is
/// what the #218 rows assert against, because the whole defect is that the
/// two disagreed until the next pause or step.
QStringList panel_rows(DebuggerWindow* dbg) {
    QStringList out;
    BreakpointPanel* panel = dbg ? dbg->breakpoint_panel() : nullptr;
    if (!panel) return out;
    auto* table = panel->findChild<QTableWidget*>();
    if (!table) return out;
    // Columns 1 and 2. GH #225 inserted an "On" checkbox column at 0, so the
    // Type and Address the rows below read moved one to the right; nothing
    // about what they assert changed.
    for (int r = 0; r < table->rowCount(); ++r) {
        QTableWidgetItem* type = table->item(r, 1);
        QTableWidgetItem* addr = table->item(r, 2);
        out << QStringLiteral("%1 %2")
                   .arg(type ? type->text() : QStringLiteral("?"),
                        addr ? addr->text() : QStringLiteral("?"));
    }
    return out;
}

// ── GH #222 helper: driving the Breakpoints PANEL's own Add dialog ────
//
// trigger_and_answer() above cannot do this. The panel's Add/Edit/Remove are
// QPushButtons, not QActions, and the dialog they open carries a TYPE COMBO
// that an address-only answer has nothing to say about — which is exactly what
// the two new I/O entries live in. Same armed-beforehand idiom, for the same
// reason: QDialog::exec() does not return until the dialog is answered.

struct PanelAnswer {
    QString typed;                 // into the address field
    int     combo_index = 0;       // into the type combo
    bool    seen        = false;   // a dialog appeared at all
    int     combo_count = 0;       // how many types it offered
};

/// Click `button` and answer whatever modal it opens.
void click_and_answer(QPushButton* button, PanelAnswer& ans) {
    if (!button) return;
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, [&ans]() {
        auto* dlg = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!dlg) return;
        ans.seen = true;
        if (QComboBox* combo = dlg->findChild<QComboBox*>()) {
            ans.combo_count = combo->count();
            combo->setCurrentIndex(ans.combo_index);
        }
        if (QLineEdit* edit = dlg->findChild<QLineEdit*>())
            edit->setText(ans.typed);
        dlg->accept();
    });
    timer.start(1);
    button->click();
    timer.stop();
    QApplication::processEvents();
}

/// The Breakpoints panel's button whose VISIBLE text is `text`, or nullptr.
QPushButton* panel_button(DebuggerWindow* dbg, const QString& text) {
    BreakpointPanel* panel = dbg ? dbg->breakpoint_panel() : nullptr;
    if (!panel) return nullptr;
    for (QPushButton* b : panel->findChildren<QPushButton*>())
        if (visible(b->text()) == text) return b;
    return nullptr;
}

/// Select row `row` of the Breakpoints panel's table (what Edit/Remove act on).
void select_panel_row(DebuggerWindow* dbg, int row) {
    BreakpointPanel* panel = dbg ? dbg->breakpoint_panel() : nullptr;
    if (!panel) return;
    if (auto* table = panel->findChild<QTableWidget*>())
        table->setCurrentCell(row, 0);
}

/// Answers the POPUP a context-menu event opens. A QMenu is a popup widget,
/// not a modal one, so this is activePopupWidget() where ModalAnswer above is
/// activeModalWidget() — otherwise the same armed-beforehand idiom, because
/// QMenu::exec() likewise blocks in a nested event loop.
struct PopupAnswer {
    QString     wanted;          // visible text of the item to trigger
    bool        seen  = false;   // a popup appeared at all
    bool        found = false;   // ... and it held `wanted`
    QStringList items;           // what it held, for the failure detail
};

/// Send `w` a context-menu event at `pos` and trigger `ans.wanted` in whatever
/// popup it opens. Returns with the popup closed either way.
void context_menu_and_pick(QWidget* w, const QPoint& pos, PopupAnswer& ans) {
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, [&ans]() {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (!menu || ans.seen) return;
        ans.seen = true;
        for (QAction* a : menu->actions()) {
            if (a->isSeparator()) continue;
            const QString text = visible(a->text());
            ans.items << text;
            if (text == ans.wanted) {
                ans.found = true;
                a->trigger();
            }
        }
        menu->close();
    });
    timer.start(1);

    QContextMenuEvent ev(QContextMenuEvent::Mouse, pos, w->mapToGlobal(pos));
    QApplication::sendEvent(w, &ev);

    timer.stop();
    QApplication::processEvents();
}

/// Right-click the disassembly and pick `wanted`. The y of a disassembly line
/// is a private layout constant, so walk the plausible ones and stop at the
/// first that produces a popup holding the item — every line carries the same
/// item here (see fill_disasm_window), so which one is hit does not matter.
PopupAnswer pick_from_disasm(DisasmPanel* panel, const QString& wanted) {
    PopupAnswer last;
    if (!panel) return last;
    const int max_y = std::min(panel->height(), 400);
    for (int y = 55; y < max_y; y += 18) {
        PopupAnswer ans;
        ans.wanted = wanted;
        context_menu_and_pick(panel, QPoint(120, y), ans);
        if (ans.found) return ans;
        if (ans.seen) last = ans;   // keep the most informative failure
    }
    return last;
}

/// Fill `base`.. with `LD HL,$4000` (21 00 40) and point the disassembly at
/// it, so every visible line offers "Break on Read/Write $4000" — the context
/// menu's immediate-operand route, which is what GH218-05/06 drive. Returns
/// false if the writes did not stick (`base` must land in RAM, not ROM).
bool fill_disasm_window(Emulator& emu, DisasmPanel* panel, uint16_t base) {
    for (int i = 0; i < 256; i += 3) {
        emu.mmu().write(static_cast<uint16_t>(base + i + 0), 0x21);
        emu.mmu().write(static_cast<uint16_t>(base + i + 1), 0x00);
        emu.mmu().write(static_cast<uint16_t>(base + i + 2), 0x40);
    }
    if (emu.mmu().read(base) != 0x21 || emu.mmu().read(base + 2) != 0x40)
        return false;

    if (!panel) return false;
    if (auto* sb = panel->findChild<QScrollBar*>())
        sb->setValue(base);
    QApplication::processEvents();
    return true;
}

// ── GH #225 helpers: the Enabled column, the master switch, the gutter ──

/// The panel's table, or nullptr.
QTableWidget* panel_table(DebuggerWindow* dbg) {
    BreakpointPanel* panel = dbg ? dbg->breakpoint_panel() : nullptr;
    return panel ? panel->findChild<QTableWidget*>() : nullptr;
}

/// The check state of every row's Enabled cell, top to bottom, as "1"/"0".
/// A missing item reads "?" so a row that lost its checkbox fails loudly
/// rather than silently comparing as unchecked.
QString panel_checks(DebuggerWindow* dbg) {
    QString out;
    QTableWidget* table = panel_table(dbg);
    if (!table) return out;
    for (int r = 0; r < table->rowCount(); ++r) {
        QTableWidgetItem* it = table->item(r, 0);
        if (!it) { out += u'?'; continue; }
        if (!(it->flags() & Qt::ItemIsUserCheckable)) { out += u'x'; continue; }
        out += (it->checkState() == Qt::Checked) ? u'1' : u'0';
    }
    return out;
}

/// Tick or untick row `row`'s Enabled cell, the way a click on the indicator
/// does: setCheckState emits itemChanged, which is the panel's own handler.
///
/// Deliberately NOT named with a trailing "check": test/lint-assertions.sh
/// bans a literal true as a check()'s condition by regex, and any helper whose
/// name ends that way is swept up with it.
void set_panel_enabled(DebuggerWindow* dbg, int row, bool on) {
    QTableWidget* table = panel_table(dbg);
    if (!table) return;
    QTableWidgetItem* it = table->item(row, 0);
    if (!it) return;
    it->setCheckState(on ? Qt::Checked : Qt::Unchecked);
    QApplication::processEvents();
}

/// The panel's master switch, or nullptr.
QCheckBox* master_switch(DebuggerWindow* dbg) {
    BreakpointPanel* panel = dbg ? dbg->breakpoint_panel() : nullptr;
    return panel ? panel->findChild<QCheckBox*>() : nullptr;
}

/// The row index of `addr` in the panel table, or -1. The table is sorted by
/// address, but a row asserts the index it found rather than one it assumed.
int panel_row_of(DebuggerWindow* dbg, uint16_t addr) {
    QTableWidget* table = panel_table(dbg);
    if (!table) return -1;
    const QString want = QString::asprintf("$%04X", addr);
    for (int r = 0; r < table->rowCount(); ++r) {
        QTableWidgetItem* it = table->item(r, 2);
        if (it && it->text() == want) return r;
    }
    return -1;
}

// The disassembly panel's private layout constants, restated (the same
// coupling disasm_copy_test accepts and documents).
constexpr int D_PAINT_Y  = 52;   // DisasmPanel::paint_y_offset_
constexpr int D_LINE_H   = 18;   // DisasmPanel::LINE_HEIGHT
constexpr int D_GUTTER_W = 20;   // DisasmPanel::GUTTER_WIDTH
// GH #448 - the BP column is where the panel says (breakpoint_x()), not at the left edge: the panel
// the helpers below last drove or rendered.
const DisasmPanel* g_dis_geometry = nullptr;

/// Click IN THE GUTTER of disassembly line `line` — x inside GUTTER_WIDTH,
/// which is what makes mousePressEvent take the toggle-breakpoint branch
/// rather than the selection one.
void gutter_click(DisasmPanel* p, int line) {
    if (!p) return;
    g_dis_geometry = p;
    const QPointF pos(p->breakpoint_x() + D_GUTTER_W / 2, D_PAINT_Y + line * D_LINE_H + D_LINE_H / 2);
    QMouseEvent press(QEvent::MouseButtonPress, pos, p->mapToGlobal(pos.toPoint()),
                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(p, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, pos, p->mapToGlobal(pos.toPoint()),
                        Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(p, &release);
    QApplication::processEvents();
}

/// What the gutter column actually holds, measured rather than assumed.
///
/// GEOMETRY-INDEPENDENT ON PURPOSE. The rows below compare an ARMED rendering
/// with a SUSPENDED one, so what they need is "where is the marker and what is
/// at its middle", not "line 1 is at y=70". The bounding box of the pure-red
/// pixels inside the gutter answers both, and it keeps working if the panel's
/// private layout constants move.
struct GutterMark {
    int  red = 0;              // pure-red pixels in the whole gutter column
    int  cx = -1, cy = -1;     // centre of their bounding box
    bool centre_red = false;   // ... and whether that centre is itself red
};

GutterMark gutter_mark(const QImage& img) {
    GutterMark m;
    const QRgb red = qRgb(255, 0, 0);
    int minx = img.width(), maxx = -1, miny = img.height(), maxy = -1;
    const int gx = g_dis_geometry->breakpoint_x();
    const int gw = std::min(gx + D_GUTTER_W, img.width());
    for (int y = 0; y < img.height(); ++y) {
        for (int x = gx; x < gw; ++x) {
            if (img.pixel(x, y) != red) continue;
            ++m.red;
            if (x < minx) minx = x;
            if (x > maxx) maxx = x;
            if (y < miny) miny = y;
            if (y > maxy) maxy = y;
        }
    }
    if (maxx < 0) return m;
    m.cx = (minx + maxx) / 2;
    m.cy = (miny + maxy) / 2;
    m.centre_red = (img.pixel(m.cx, m.cy) == red);
    return m;
}

/// The disassembly panel's painted output, at its current size.
QImage render_disasm(DisasmPanel* p) {
    g_dis_geometry = p;
    QImage img(p->size(), QImage::Format_ARGB32);
    img.fill(Qt::magenta);            // "nothing was painted here" is visible
    p->render(&img);
    return img;
}

/// Point the disassembly at `base` with three-byte instructions under it, the
/// panel paused and actually showing them. Line N is then base + 3N.
bool point_disasm_at(Emulator& emu, DisasmPanel* panel, uint16_t base) {
    if (!panel) return false;
    panel->set_paused(true);   // the gutter only tracks the machine while paused
    if (!fill_disasm_window(emu, panel, base)) return false;
    panel->refresh();
    QApplication::processEvents();
    return true;
}

// ── GH #220 helpers: seeing a re-disassembly without depending on paint ──
//
// The one thing the #220 rows must observe about the DISASSEMBLY is whether it
// re-read memory — "did the gutter repaint?" is not answerable through the
// panel's public surface, and counting Qt paint events would make the rows
// depend on offscreen backing-store delivery. So instead: change the bytes the
// view is showing WITHOUT telling the panel, and watch the selected line's
// address. Three-byte instructions put line N at base + 3N; single-byte NOPs
// put it at base + N. The address therefore moves the instant the panel
// re-disassembles, and holds still for as long as it does not.

/// Overwrite the bytes under the disassembly view with single-byte NOPs. The
/// panel is deliberately not told, and nothing here repaints it.
void poke_nops(Emulator& emu, uint16_t base) {
    for (int i = 0; i < 256; ++i)
        emu.mmu().write(static_cast<uint16_t>(base + i), 0x00);
}

/// Select disassembly line `line` (a plain left-click would do, but the popup
/// helper above already reaches contextMenuEvent's `selected_line_ = line`).
/// `wanted` is deliberately unmatched, so nothing is triggered.
void select_disasm_line(DisasmPanel* panel, int line) {
    PopupAnswer ans;
    ans.wanted = QStringLiteral("\x01 no such item");
    // paint_y_offset_ (52) + line * LINE_HEIGHT (18), landing mid-line.
    context_menu_and_pick(panel, QPoint(120, 52 + line * 18 + 5), ans);
}

/// Arm the probe: three-byte instructions under the view, the panel actually
/// showing them, line 3 selected. Returns that line's address — `base + 9`
/// while the view holds three-byte instructions, `base + 3` once it has
/// re-read memory that poke_nops() shortened. 0 if the setup did not take.
///
/// The refresh() here is SETUP, and it is not optional: fill_disasm_window()
/// nudges the scrollbar, and QScrollBar::setValue() is silent when the value
/// does not change — so a probe armed twice in a row would otherwise keep the
/// first run's stale entries_ and measure nothing.
uint16_t arm_disasm_probe(Emulator& emu, DisasmPanel* panel, uint16_t base) {
    if (!panel) return 0;
    panel->set_paused(true);   // the gutter only tracks the machine while paused
    if (!fill_disasm_window(emu, panel, base)) return 0;
    panel->refresh();
    select_disasm_line(panel, 3);
    return panel->selected_address();
}

/// The fixture's machine, named separately because GH220-06 re-boots with it.
EmulatorConfig next_config() {
    EmulatorConfig cfg;
    cfg.type = MachineType::ZXN_ISSUE2;
    cfg.rewind_buffer_frames = 0;
    return cfg;
}

bool build_next_emulator(Emulator& emu) {
    return emu.init(next_config());
}

/// A headless Next emulator plus the real DebuggerWindow, brought up through
/// DebuggerManager exactly as the product does.
struct DebuggerFixture {
    Emulator         emu;
    // GH #278 WP2 — the loop owner's backend (QtApp::debugger()), built
    // after init() and declared before the window, so it outlives the manager.
    std::unique_ptr<jnext::dbg::Debugger> backend;
    QMainWindow      win;
    DebuggerManager* mgr = nullptr;
    DebuggerWindow*  dbg = nullptr;
    bool             ok  = false;

    // `coverage_on`: the backend is already recording when the window is built
    // over it (--coverage, GH #388).
    explicit DebuggerFixture(bool coverage_on = false) {
        if (!build_next_emulator(emu)) return;
        backend = std::make_unique<jnext::dbg::Debugger>(emu);
        if (coverage_on) backend->mem_coverage_enable(true);
        mgr = new DebuggerManager(&win, *backend, &win);   // parented → auto-freed
        mgr->set_enabled(true);                        // creates + shows the window
        dbg = mgr->debugger_window_ptr();
        ok  = (dbg != nullptr);
        QApplication::processEvents();
    }
    ~DebuggerFixture() {
        if (mgr) mgr->set_enabled(false, /*prompt_on_corrupt=*/false);
    }
};

/// A real MainWindow bound to a real emulator, which is what builds the
/// DebuggerManager and therefore the Debug/View menu wiring under test.
struct MainWindowFixture {
    Emulator   emu;
    // GH #278 WP2 — the loop owner's backend, handed to the window before
    // set_emulator() (QtApp's order); declared before it, so it outlives it.
    std::unique_ptr<jnext::dbg::Debugger> backend;
    MainWindow win;
    bool       ok = false;

    MainWindowFixture() {
        if (!build_next_emulator(emu)) return;
        backend = std::make_unique<jnext::dbg::Debugger>(emu);
        win.set_debugger(backend.get());
        win.set_emulator(&emu);
        QApplication::processEvents();
        ok = win.debugger_manager() != nullptr;
    }
    ~MainWindowFixture() {
        if (win.debugger_manager())
            win.debugger_manager()->set_enabled(false, /*prompt_on_corrupt=*/false);
    }
};

/// GH #278 WP4c — the GUI's breakpoints are no longer the core's
/// `BreakpointSet`: they are debugger-backend subscriptions, owned by the GUI's
/// observer client and edited through `BreakpointModel` (the one model the
/// panel, the gutter and the menu share). The rows below were written against
/// `BreakpointSet`'s API; this adapter gives them the SAME questions over the
/// new model, so each row's assertion is unchanged and only where it reads its
/// answer from moved. Every read goes to the model, which reads the backend's
/// listing — `live` is the backend's own "can it fire" (enabled ∧ master ∧
/// client), the flag the hot loop's gate obeys, as `has_pc()` was. Every write
/// is a model mutator, which notifies the views itself — so a "bare" mutation
/// here is exactly the unannounced GUI call site GH #220 is about.
struct GuiBps {
    BreakpointModel& m;

    static int type_of(WatchType t) {
        switch (t) {
            case WatchType::READ:       return BreakpointModel::Read;
            case WatchType::WRITE:      return BreakpointModel::Write;
            case WatchType::READ_WRITE: return BreakpointModel::ReadWrite;
            case WatchType::IO_READ:    return BreakpointModel::IoRead;
            case WatchType::IO_WRITE:   return BreakpointModel::IoWrite;
        }
        return -1;
    }
    const BreakpointModel::Row* own(int type, uint16_t addr) const {
        for (const auto& r : m.rows())
            if (r.own && r.type == type && r.addr == addr) return &r;
        return nullptr;
    }

    void add_pc(uint16_t a)    { m.add(BreakpointModel::Execute, a); }
    void remove_pc(uint16_t a) { m.remove(BreakpointModel::Execute, a); }
    void add_watchpoint(uint16_t a, WatchType t)    { m.add(type_of(t), a); }
    void remove_watchpoint(uint16_t a, WatchType t) { m.remove(type_of(t), a); }
    void clear_all_pc() {
        std::vector<uint16_t> v;
        for (const auto& r : m.rows())
            if (r.own && r.type == BreakpointModel::Execute) v.push_back(r.addr);
        for (uint16_t a : v) m.remove(BreakpointModel::Execute, a);
    }
    void clear_all_watchpoints() {
        std::vector<std::pair<int, uint16_t>> v;
        for (const auto& r : m.rows())
            if (r.own && r.type != BreakpointModel::Execute) v.emplace_back(r.type, r.addr);
        for (const auto& e : v) m.remove(e.first, e.second);
    }

    bool pc_exists(uint16_t a) const { return own(BreakpointModel::Execute, a) != nullptr; }
    bool has_pc(uint16_t a) const {
        const auto* r = own(BreakpointModel::Execute, a);
        return r && r->live;
    }
    bool pc_enabled(uint16_t a) const {
        const auto* r = own(BreakpointModel::Execute, a);
        return r && r->enabled;
    }
    void set_pc_enabled(uint16_t a, bool e) { m.set_enabled(BreakpointModel::Execute, a, e); }

    bool watchpoint_exists(uint16_t a, WatchType t) const { return own(type_of(t), a) != nullptr; }
    bool watchpoint_enabled(uint16_t a, WatchType t) const {
        const auto* r = own(type_of(t), a);
        return r && r->enabled;
    }
    void set_watchpoint_enabled(uint16_t a, WatchType t, bool e) { m.set_enabled(type_of(t), a, e); }
    /// LIVE, and READ_WRITE matches READ and WRITE — `BreakpointSet`'s rule.
    bool has_watchpoint(uint16_t a, WatchType t) const {
        const auto* r = own(type_of(t), a);
        if (r && r->live) return true;
        if (t == WatchType::READ || t == WatchType::WRITE) {
            const auto* rw = own(BreakpointModel::ReadWrite, a);
            return rw && rw->live;
        }
        return false;
    }

    bool master_enabled() const { return m.master_enabled(); }
    void set_master_enabled(bool e) { m.set_master_enabled(e); }

    /// THE MODEL, BreakpointSet-shaped: every Execute breakpoint, addr -> enabled.
    std::map<uint16_t, bool> pc_breakpoints() const {
        std::map<uint16_t, bool> out;
        for (const auto& r : m.rows())
            if (r.own && r.type == BreakpointModel::Execute) out[r.addr] = r.enabled;
        return out;
    }
    /// ... and every data breakpoint.
    std::vector<BreakpointModel::Row> watchpoints() const {
        std::vector<BreakpointModel::Row> out;
        for (const auto& r : m.rows())
            if (r.own && r.type != BreakpointModel::Execute) out.push_back(r);
        return out;
    }
    bool empty() const { return m.rows().empty(); }
};

} // namespace

// ── BPM: the Breakpoints menu can add an Execute breakpoint ───────────

static void test_breakpoints_menu()
{
    set_group("BPM");

    DebuggerFixture fx;
    if (!fx.ok) {
        check("GH215-01", "the Breakpoints menu offers an Add Execute entry", false, "fixture failed");
        check("GH215-02", "it adds a PC breakpoint at the typed address, not a watchpoint", false, "fixture failed");
        check("GH215-03", "cancelling the dialog adds no breakpoint at all", false, "fixture failed");
        return;
    }

    QMenu* bp_menu = menu_named(fx.dbg->menuBar(), QStringLiteral("Breakpoints"));
    QAction* exec_item = item_named(bp_menu, QStringLiteral("Add Execute Breakpoint..."));

    // GH215-01 — THE issue's first half. The menu listed every breakpoint type
    // except the ordinary one.
    {
        QStringList items;
        if (bp_menu)
            for (QAction* a : bp_menu->actions())
                if (!a->isSeparator()) items << visible(a->text());
        check("GH215-01", "the Breakpoints menu offers an Add Execute entry",
              exec_item != nullptr,
              bp_menu ? fmt("Breakpoints menu holds: %s",
                            items.join(QStringLiteral(" | ")).toUtf8().constData())
                      : "no menu titled \"Breakpoints\" on the debugger menu bar");
    }

    GuiBps bps{fx.mgr->breakpoints()};
    bps.clear_all_pc();
    bps.clear_all_watchpoints();

    // GH215-02 — the effect, end to end: real menu action, real modal, real
    // BreakpointSet. Both halves matter — "in pc_breakpoints()" AND "not in
    // watchpoints()" — because add_watchpoint() would also make the set
    // non-empty while breaking on the wrong event.
    {
        ModalAnswer ans;
        ans.typed  = QStringLiteral("8000");
        ans.accept = true;
        if (exec_item) trigger_and_answer(exec_item, ans);

        const bool is_pc    = bps.has_pc(0x8000);
        const bool no_watch = bps.watchpoints().empty();
        check("GH215-02", "it adds a PC breakpoint at the typed address, not a watchpoint",
              exec_item && ans.seen && is_pc && no_watch,
              fmt("dialog seen=%d title=\"%s\" pc_bps=%zu has_pc($8000)=%d watchpoints=%zu",
                  ans.seen ? 1 : 0, ans.title.toUtf8().constData(),
                  bps.pc_breakpoints().size(), is_pc ? 1 : 0,
                  bps.watchpoints().size()));
    }

    // GH215-03 — Cancel means cancel. Without it, GH215-02 would still pass
    // against a handler that added the breakpoint before showing the dialog.
    {
        bps.clear_all_pc();
        bps.clear_all_watchpoints();

        ModalAnswer ans;
        ans.typed  = QStringLiteral("9000");
        ans.accept = false;
        if (exec_item) trigger_and_answer(exec_item, ans);

        check("GH215-03", "cancelling the dialog adds no breakpoint at all",
              exec_item && ans.seen && bps.empty(),
              fmt("dialog seen=%d pc_bps=%zu watchpoints=%zu",
                  ans.seen ? 1 : 0, bps.pc_breakpoints().size(),
                  bps.watchpoints().size()));
    }
}

// ── BPR: every breakpoint route repaints the Breakpoints panel ────────
//
// GH #218. The panel lists Execute AND data breakpoints, and NOTHING else
// repaints it while the emulator runs — DebuggerManager::refresh_panels() is
// driven by the host frame loop and only reaches the panel on a pause/step.
// So a route that mutated the set without calling breakpoint_panel_->refresh()
// left the list lying for as long as the user kept running. Three routes did:
//
//   show_add_data_bp_dialog()        Breakpoints > Add Read/Write/Read-Write
//   the Clear All Breakpoints lambda (refreshed the disassembly, not the list)
//   DisasmPanel's Break-on-Read/Write context items (refreshed nothing)
//
// The rows below therefore assert the PANEL's contents, never the
// BreakpointSet's — the set was always correct, which is exactly why the bug
// survived. The set is still read, but only to make a failure say WHICH half
// broke: "the breakpoint was never added" reads differently from "it was
// added and the panel did not notice".
//
// No pause(), step() or refresh_panels() call may appear in these rows. Each
// one would repaint the panel by itself and make the row pass against the
// unfixed product — the defect is precisely that the user had to do one of
// those things.

static void test_breakpoint_panel_refresh()
{
    set_group("BPR");

    DebuggerFixture fx;
    struct Case {
        const char* id;
        const char* item;     // visible menu text
        const char* typed;    // address typed into the modal
        const char* row;      // the panel row it must produce
    };
    static const Case cases[] = {
        {"GH218-01", "Add Read Breakpoint...",       "4000", "Read $4000"},
        {"GH218-02", "Add Write Breakpoint...",      "5000", "Write $5000"},
        {"GH218-03", "Add Read/Write Breakpoint...", "6000", "Read/Write $6000"},
    };

    if (!fx.ok) {
        check("GH218-01", "Add Read Breakpoint shows up in the Breakpoints panel at once", false, "fixture failed");
        check("GH218-02", "Add Write Breakpoint shows up in the Breakpoints panel at once", false, "fixture failed");
        check("GH218-03", "Add Read/Write Breakpoint shows up in the Breakpoints panel at once", false, "fixture failed");
        check("GH218-04", "Clear All Breakpoints empties the Breakpoints panel at once", false, "fixture failed");
        return;
    }

    QMenu* bp_menu = menu_named(fx.dbg->menuBar(), QStringLiteral("Breakpoints"));
    GuiBps bps{fx.mgr->breakpoints()};

    // GH218-01/02/03 — THE reported defect, once per data type. Each type is
    // its own row because each is its own menu entry passing its own WatchType,
    // and a fix that reached only one of them would still leave two lying.
    for (const Case& c : cases) {
        bps.clear_all_pc();
        bps.clear_all_watchpoints();
        fx.dbg->breakpoint_panel()->refresh();   // setup, not the assertion:
                                                 // start from a truthful panel

        QAction* item = item_named(bp_menu, QString::fromLatin1(c.item));
        ModalAnswer ans;
        ans.typed  = QString::fromLatin1(c.typed);
        ans.accept = true;
        if (item) trigger_and_answer(item, ans);

        const QStringList rows  = panel_rows(fx.dbg);
        const bool in_panel = rows.contains(QString::fromLatin1(c.row));
        const bool in_set   = bps.watchpoints().size() == 1;

        check(c.id,
              fmt("%s shows up in the Breakpoints panel at once", c.item).c_str(),
              item && ans.seen && in_set && in_panel,
              fmt("menu item=%d dialog seen=%d watchpoints=%zu panel holds: [%s] (want \"%s\")",
                  item ? 1 : 0, ans.seen ? 1 : 0, bps.watchpoints().size(),
                  rows.join(QStringLiteral(", ")).toUtf8().constData(), c.row));
    }

    // GH218-04 — the same gap the other way round. Seeded through the
    // BreakpointSet directly (not through the menu) so this row keeps failing
    // for its OWN reason if the Add fix above is ever reverted: what it pins
    // is that Clear All repaints the list, and its precondition is a panel
    // that really was showing those four.
    {
        bps.clear_all_pc();
        bps.clear_all_watchpoints();
        bps.add_pc(0x1234);
        bps.add_watchpoint(0x4000, WatchType::READ);
        bps.add_watchpoint(0x5000, WatchType::WRITE);
        bps.add_watchpoint(0x6000, WatchType::READ_WRITE);
        fx.dbg->breakpoint_panel()->refresh();

        const int before = panel_rows(fx.dbg).size();

        QAction* clear_item = item_named(bp_menu, QStringLiteral("Clear All Breakpoints"));
        if (clear_item) {
            clear_item->trigger();
            QApplication::processEvents();
        }

        const QStringList after = panel_rows(fx.dbg);
        check("GH218-04", "Clear All Breakpoints empties the Breakpoints panel at once",
              clear_item && before == 4 && bps.empty() && after.isEmpty(),
              fmt("menu item=%d rows before=%d set empty after=%d panel after: [%s]",
                  clear_item ? 1 : 0, before, bps.empty() ? 1 : 0,
                  after.join(QStringLiteral(", ")).toUtf8().constData()));
    }
}

// ── BPC: the disassembly's own Break-on-Read/Write items ──────────────
//
// The third #218 route, and the one furthest from the panel: DisasmPanel has
// no pointer to BreakpointPanel and must not grow one. It already emits
// breakpoint_toggled for its gutter's PC toggles, and DebuggerWindow already
// answers that by refreshing the list — these two rows pin that the data
// items now ride the same wire.

static void test_disasm_data_breakpoints()
{
    set_group("BPC");

    DebuggerFixture fx;
    struct Case { const char* id; const char* item; const char* row; WatchType type; };
    static const Case cases[] = {
        {"GH218-05", "Break on Read $4000",  "Read $4000",  WatchType::READ},
        {"GH218-06", "Break on Write $4000", "Write $4000", WatchType::WRITE},
    };

    if (!fx.ok) {
        for (const Case& c : cases)
            check(c.id, "a data breakpoint set from the disassembly shows up in the panel at once",
                  false, "fixture failed");
        return;
    }

    DisasmPanel* disasm = fx.dbg->disasm_panel();
    GuiBps bps{fx.mgr->breakpoints()};

    for (const Case& c : cases) {
        bps.clear_all_pc();
        bps.clear_all_watchpoints();
        fx.dbg->breakpoint_panel()->refresh();

        const bool armed = fill_disasm_window(fx.emu, disasm, 0x8000);
        PopupAnswer ans;
        if (armed) ans = pick_from_disasm(disasm, QString::fromLatin1(c.item));

        const QStringList rows = panel_rows(fx.dbg);
        const bool in_set   = bps.has_watchpoint(0x4000, c.type);
        const bool in_panel = rows.contains(QString::fromLatin1(c.row));

        check(c.id,
              fmt("\"%s\" shows up in the Breakpoints panel at once", c.item).c_str(),
              armed && ans.found && in_set && in_panel,
              fmt("disasm armed=%d popup seen=%d item found=%d in set=%d "
                  "popup held: [%s] panel holds: [%s] (want \"%s\")",
                  armed ? 1 : 0, ans.seen ? 1 : 0, ans.found ? 1 : 0, in_set ? 1 : 0,
                  ans.items.join(QStringLiteral(", ")).toUtf8().constData(),
                  rows.join(QStringLiteral(", ")).toUtf8().constData(), c.row));
    }
}

// ── BPO: the set notifies; nobody has to remember to repaint ──────────
//
// GH #220. Every row here mutates the BreakpointSet directly — the ONE thing
// none of the thirteen rows above can do, because every one of them drives a
// GUI route and every GUI route was already patched by hand in #215/#218. A
// bare add_pc() with no repaint call anywhere is precisely the "thirteenth call
// site somebody adds next year" the issue exists to make safe.
//
// The clear_all_* + refresh() before each row is SETUP, not the assertion: it
// establishes a truthful panel by a route that works on main too, so the row
// keeps failing on main for its own reason (the mutation went unnoticed) rather
// than for a stale precondition.
//
// As in the #218 groups: no pause(), no step(), no refresh_panels(). The one
// exception is DisasmPanel::set_paused(true) in GH220-04/05, which is not a
// repaint — it only flips the "gutter tracks the machine" flag that the panel
// has always required (refresh() is a documented no-op while running), and it
// rebuilds nothing.

static void test_observer_notifies()
{
    set_group("BPO");

    DebuggerFixture fx;
    if (!fx.ok) {
        check("GH220-01", "a bare add_pc() with no repaint call still reaches the panel", false, "fixture failed");
        check("GH220-02", "a bare add_watchpoint() with no repaint call still reaches the panel", false, "fixture failed");
        check("GH220-03", "bare removals with no repaint call still reach the panel", false, "fixture failed");
        check("GH220-04", "a PC change re-disassembles the gutter; a watchpoint change does not", false, "fixture failed");
        check("GH220-05", "a one-shot breakpoint reaches neither panel", false, "fixture failed");
        return;
    }

    GuiBps bps{fx.mgr->breakpoints()};

    // GH220-01 — THE point of the exercise, Execute half.
    {
        bps.clear_all_pc();
        bps.clear_all_watchpoints();
        fx.dbg->breakpoint_panel()->refresh();   // setup: a truthful panel

        bps.add_pc(0x1234);                      // no repaint call, anywhere

        const QStringList rows = panel_rows(fx.dbg);
        check("GH220-01", "a bare add_pc() with no repaint call still reaches the panel",
              rows == QStringList{QStringLiteral("Execute $1234")},
              fmt("panel holds: [%s] (want exactly \"Execute $1234\")",
                  rows.join(QStringLiteral(", ")).toUtf8().constData()));
    }

    // GH220-02 — the data half. Separate row: the two live in different
    // containers (pc_bps_ vs watchpoints_) and notify with different kinds, so
    // a mechanism wired to only one of them passes exactly one of these.
    {
        bps.clear_all_pc();
        bps.clear_all_watchpoints();
        fx.dbg->breakpoint_panel()->refresh();

        bps.add_watchpoint(0x4000, WatchType::READ);

        const QStringList rows = panel_rows(fx.dbg);
        check("GH220-02", "a bare add_watchpoint() with no repaint call still reaches the panel",
              rows == QStringList{QStringLiteral("Read $4000")},
              fmt("panel holds: [%s] (want exactly \"Read $4000\")",
                  rows.join(QStringLiteral(", ")).toUtf8().constData()));
    }

    // GH220-03 — the other direction, per item rather than Clear All (which
    // GH218-04 already covers through the menu). Removal is its own pair of
    // mutators and would be its own pair of forgotten repaints.
    {
        bps.clear_all_pc();
        bps.clear_all_watchpoints();
        bps.add_pc(0x1234);
        bps.add_watchpoint(0x4000, WatchType::READ);
        fx.dbg->breakpoint_panel()->refresh();
        const int before = panel_rows(fx.dbg).size();

        bps.remove_pc(0x1234);
        const QStringList after_pc = panel_rows(fx.dbg);

        bps.remove_watchpoint(0x4000, WatchType::READ);
        const QStringList after_wp = panel_rows(fx.dbg);

        check("GH220-03", "bare removals with no repaint call still reach the panel",
              before == 2
                  && after_pc == QStringList{QStringLiteral("Read $4000")}
                  && after_wp.isEmpty(),
              fmt("rows before=%d after remove_pc: [%s] after remove_watchpoint: [%s]",
                  before,
                  after_pc.join(QStringLiteral(", ")).toUtf8().constData(),
                  after_wp.join(QStringLiteral(", ")).toUtf8().constData()));
    }

    DisasmPanel* disasm = fx.dbg->disasm_panel();

    // GH220-04 — the asymmetry the issue insists must SURVIVE. The gutter
    // paints has_pc() and nothing else, so an observer that re-disassembles on
    // every watchpoint change is doing useless work, not fixing a bug. Both
    // halves are one row on purpose: "no re-disassembly on a watchpoint" is
    // vacuously true of a panel that never re-disassembles at all, so it is
    // only meaningful next to a PC change that does.
    {
        bps.clear_all_pc();
        bps.clear_all_watchpoints();

        // Three-byte instructions, line 3 selected, address noted.
        const uint16_t at_3byte = arm_disasm_probe(fx.emu, disasm, 0x8000);
        const bool     armed    = (at_3byte != 0);

        // Shorten every instruction behind the panel's back. Nothing repaints.
        poke_nops(fx.emu, 0x8000);

        bps.add_watchpoint(0x5000, WatchType::WRITE);
        const uint16_t after_watch = disasm ? disasm->selected_address() : 0;

        bps.add_pc(0x8001);
        const uint16_t after_pc = disasm ? disasm->selected_address() : 0;

        check("GH220-04", "a PC change re-disassembles the gutter; a watchpoint change does not",
              armed && at_3byte == 0x8009 && after_watch == 0x8009 && after_pc == 0x8003,
              fmt("armed=%d line 3 at $%04X (want $8009); after add_watchpoint $%04X "
                  "(want $8009, unmoved); after add_pc $%04X (want $8003, re-read)",
                  armed ? 1 : 0, at_3byte, after_watch, after_pc));
    }

    // GH220-05 — one-shots stay invisible. rebuild_entries() reads the model's
    // LISTED rows only, and every path that sets a one-shot (Step Over, Run to
    // Here) immediately resumes — so a model that notified on them would fire
    // on every resume, for something no panel draws. Both surfaces are checked:
    // no new list row, no re-read of memory by the disassembly.
    //
    // GH #278 WP4c — the one-shot is the backend's TRANSIENT subscription now
    // (`run_to()` arms one, the next stop — here an explicit `pause()` — drops
    // it), and it changes the backend's subscription revision, so the backend
    // DOES push SubscriptionsChanged for it. The row therefore also pumps and
    // lets the model sync after each half: the push must find no listed change
    // and notify nothing.
    {
        bps.clear_all_pc();
        bps.clear_all_watchpoints();
        fx.dbg->breakpoint_panel()->refresh();

        const uint16_t at_3byte = arm_disasm_probe(fx.emu, disasm, 0x8000);
        const bool     armed    = (at_3byte != 0);
        poke_nops(fx.emu, 0x8000);

        BreakpointModel& model = fx.mgr->breakpoints();
        auto push = [&]() {                          // QtApp's pump, then the tick
            fx.backend->pump(jnext::dbg::PumpBudget{});
            model.sync();
        };
        push();                                      // settle anything pending
        fx.backend->run_to(model.client(), 0x9000);  // a transient Execute
        const bool         armed_oneshot = fx.backend->subscriptions(true).size() == 1 &&
                                           fx.backend->subscriptions(false).empty();
        push();
        const QStringList  rows_set      = panel_rows(fx.dbg);
        const uint16_t     after_set     = disasm ? disasm->selected_address() : 0;

        fx.backend->pause(model.client());           // the stop drops it
        push();
        const QStringList rows_clear  = panel_rows(fx.dbg);
        const uint16_t    after_clear = disasm ? disasm->selected_address() : 0;

        // Positive control, on the SAME armed probe: a row that only asserts
        // "nothing happened" passes against a set that notifies nobody at all.
        // A real PC breakpoint must still move both surfaces here.
        bps.add_pc(0x8001);
        const QStringList rows_real  = panel_rows(fx.dbg);
        const uint16_t    after_real = disasm ? disasm->selected_address() : 0;

        check("GH220-05", "a one-shot breakpoint reaches neither panel",
              armed && armed_oneshot && at_3byte == 0x8009
                  && rows_set.isEmpty() && rows_clear.isEmpty()
                  && after_set == 0x8009 && after_clear == 0x8009
                  && rows_real == QStringList{QStringLiteral("Execute $8001")}
                  && after_real == 0x8003,
              fmt("armed=%d oneshot=%d line 3 at $%04X (want $8009) -> after set $%04X, "
                  "after clear $%04X (both want $8009); panel after set: [%s] after clear: [%s]; "
                  "control add_pc -> $%04X (want $8003) panel: [%s] (want \"Execute $8001\")",
                  armed ? 1 : 0, armed_oneshot ? 1 : 0, at_3byte, after_set, after_clear,
                  rows_set.join(QStringLiteral(", ")).toUtf8().constData(),
                  rows_clear.join(QStringLiteral(", ")).toUtf8().constData(),
                  after_real,
                  rows_real.join(QStringLiteral(", ")).toUtf8().constData()));
    }
}

// ── BPX: the subscription's two lifetime edges ────────────────────────
//
// GH #220. Observation is only structurally safe if it survives what the
// product does to the set and to the panels. Two things do:
//
//   * emulator_cold_boot() (a hard reset / F1 / NR 0x02 bit 1) SAVES this set
//     by value, destroys the whole Emulator, reconstructs it in place, and
//     restores the set — deliberately, so a target reset does not silently
//     discard the user's breakpoints. If the observers did not travel with it,
//     both panels would go quietly stale after every reset: a fresh instance of
//     the very defect this issue closes.
//
//   * a panel that goes away must stop being called, and must not take the
//     other subscriber with it.

static void test_observer_lifetime()
{
    set_group("BPX");

    DebuggerFixture fx;
    if (!fx.ok) {
        check("GH220-06", "the panel keeps observing across a cold boot", false, "fixture failed");
        check("GH220-07", "a destroyed subscriber unsubscribes without disturbing the others", false, "fixture failed");
        return;
    }

    // GH220-06 — GH #278 WP4c: the panels follow the GUI's BreakpointModel,
    // which lives outside the Emulator and holds the backend client that owns
    // the breakpoints, so the reconstruct cannot take the subscription with it.
    // Driven the way QtApp drives a cold boot: the backend's begin, the
    // frontend cold boot, the backend's done.
    {
        GuiBps bps{fx.mgr->breakpoints()};
        bps.clear_all_pc();
        bps.clear_all_watchpoints();
        fx.dbg->breakpoint_panel()->refresh();

        fx.backend->on_cold_boot_begin();
        emulator_cold_boot(fx.emu, next_config());
        fx.backend->on_cold_boot_done();

        // A different machine now; the same model and the same client.
        bps.add_pc(0x2000);

        const QStringList rows = panel_rows(fx.dbg);
        check("GH220-06", "the panel keeps observing across a cold boot",
              rows == QStringList{QStringLiteral("Execute $2000")},
              fmt("panel holds: [%s] (want exactly \"Execute $2000\")",
                  rows.join(QStringLiteral(", ")).toUtf8().constData()));
    }

    // GH220-07 — a second, throwaway BreakpointPanel subscribes to the model and
    // must unsubscribe on destruction. What is asserted is the SURVIVOR: a
    // teardown taking out the wrong connection (or all of them) leaves the
    // window's own panel deaf, which this row catches directly. The dangling
    // half — the freed panel still being called — is caught here only under a
    // sanitiser, and is not claimed otherwise. (GH #278 WP4c: Qt drops a
    // destroyed receiver's connections, where BreakpointSet needed a
    // remove_observer() in the destructor.)
    {
        auto* extra = new BreakpointPanel();
        extra->set_model(&fx.mgr->breakpoints());
        delete extra;

        GuiBps bps{fx.mgr->breakpoints()};
        bps.clear_all_pc();
        bps.clear_all_watchpoints();
        fx.dbg->breakpoint_panel()->refresh();

        bps.add_pc(0x3000);

        const QStringList rows = panel_rows(fx.dbg);
        check("GH220-07", "a destroyed subscriber unsubscribes without disturbing the others",
              rows == QStringList{QStringLiteral("Execute $3000")},
              fmt("panel holds: [%s] (want exactly \"Execute $3000\")",
                  rows.join(QStringLiteral(", ")).toUtf8().constData()));
    }
}

// ── BPI: the panel can create an I/O watchpoint ───────────────────────
//
// GH #222. WatchType::IO_READ and IO_WRITE existed in the enum and no route in
// the product could produce one: the panel's Add dialog offered Execute /
// Read / Write / Read-Write, so the two values were unreachable by a user.
//
// These rows drive the REAL dialog through the REAL Add button and read the
// REAL BreakpointSet, exactly as GH215-02 does for Execute — "the combo has
// six entries" is not the assertion, "a user who picks the sixth gets an
// IO_WRITE watchpoint" is. Each also checks the WRONG type is absent, because
// the four index->WatchType sites in breakpoint_panel.cpp all default to READ:
// an off-by-one there produces a breakpoint, just not the requested one.
//
// Mutation-tested one at a time against the product (reverted from a `cp`
// backup each time):
//   the two addItem() calls removed          -> GH222-01/02/03 all fail; the
//                                               combo reports 4 types and an
//                                               out-of-range setCurrentIndex
//                                               leaves it at -1, so the panel
//                                               shows "Read $00FE"
//   watch_type_for() case 5 -> IO_READ       -> GH222-02/03 fail on the type,
//                                               GH222-01 still passes
//   rebuild_entries() IO_WRITE -> ti = 2     -> GH222-02 fails on the panel
//                                               row ("Write $243B"), and
//                                               GH222-03 on the removal it
//                                               then misdirects
//   type_name() cases 4/5 removed            -> all three fail ("? $243B")
//   on_remove() reverted to the old inline
//   map (which cannot express 4/5)           -> GH222-03 alone fails: the row
//                                               is still in the panel after
//                                               Remove

static void test_panel_io_breakpoints()
{
    set_group("BPI");

    DebuggerFixture fx;
    if (!fx.ok) {
        check("GH222-01", "the panel's Add dialog creates an IO_READ watchpoint", false, "fixture failed");
        check("GH222-02", "the panel's Add dialog creates an IO_WRITE watchpoint", false, "fixture failed");
        check("GH222-03", "an I/O watchpoint can be removed again from the panel", false, "fixture failed");
        return;
    }

    GuiBps bps{fx.mgr->breakpoints()};
    QPushButton* add_btn = panel_button(fx.dbg, QStringLiteral("Add"));

    // GH222-01 — index 4, "IO Read". FE is the partial-decode form: any port
    // with that low byte (see test/debug/io_watchpoint_test.cpp).
    {
        bps.clear_all_pc();
        bps.clear_all_watchpoints();
        fx.dbg->breakpoint_panel()->refresh();

        PanelAnswer ans;
        ans.typed       = QStringLiteral("00FE");
        ans.combo_index = 4;
        click_and_answer(add_btn, ans);

        const QStringList rows = panel_rows(fx.dbg);
        check("GH222-01", "the panel's Add dialog creates an IO_READ watchpoint",
              add_btn && ans.seen
                  && bps.has_watchpoint(0x00FE, WatchType::IO_READ)
                  && !bps.has_watchpoint(0x00FE, WatchType::READ)
                  && bps.pc_breakpoints().empty()
                  && rows == QStringList{QStringLiteral("IO Read $00FE")},
              fmt("button=%d dialog seen=%d combo offered %d types; panel holds: [%s] "
                  "(want exactly \"IO Read $00FE\")",
                  add_btn ? 1 : 0, ans.seen ? 1 : 0, ans.combo_count,
                  rows.join(QStringLiteral(", ")).toUtf8().constData()));
    }

    // GH222-02 — index 5, "IO Write", and on a FULL-decode address: 243B is
    // the NextREG select port and not 253B, whose low byte is the same.
    {
        bps.clear_all_pc();
        bps.clear_all_watchpoints();
        fx.dbg->breakpoint_panel()->refresh();

        PanelAnswer ans;
        ans.typed       = QStringLiteral("243B");
        ans.combo_index = 5;
        click_and_answer(add_btn, ans);

        const QStringList rows = panel_rows(fx.dbg);
        check("GH222-02", "the panel's Add dialog creates an IO_WRITE watchpoint",
              add_btn && ans.seen
                  && bps.has_watchpoint(0x243B, WatchType::IO_WRITE)
                  && !bps.has_watchpoint(0x243B, WatchType::IO_READ)
                  && !bps.has_watchpoint(0x243B, WatchType::WRITE)
                  && rows == QStringList{QStringLiteral("IO Write $243B")},
              fmt("button=%d dialog seen=%d combo offered %d types; panel holds: [%s] "
                  "(want exactly \"IO Write $243B\")",
                  add_btn ? 1 : 0, ans.seen ? 1 : 0, ans.combo_count,
                  rows.join(QStringLiteral(", ")).toUtf8().constData()));
    }

    // GH222-03 — the round trip. Remove reconstructs the WatchType from the
    // table row's type index, so a mapping that cannot express the two I/O
    // values removes the wrong type — which removes nothing, and leaves the
    // row sitting in the panel for ever.
    {
        bps.clear_all_pc();
        bps.clear_all_watchpoints();
        fx.dbg->breakpoint_panel()->refresh();

        PanelAnswer ans;
        ans.typed       = QStringLiteral("243B");
        ans.combo_index = 5;
        click_and_answer(add_btn, ans);
        const QStringList before = panel_rows(fx.dbg);

        select_panel_row(fx.dbg, 0);
        QPushButton* remove_btn = panel_button(fx.dbg, QStringLiteral("Remove"));
        if (remove_btn) {
            remove_btn->click();
            QApplication::processEvents();
        }

        const QStringList after = panel_rows(fx.dbg);
        check("GH222-03", "an I/O watchpoint can be removed again from the panel",
              remove_btn && before == QStringList{QStringLiteral("IO Write $243B")}
                  && !bps.has_watchpoint(0x243B, WatchType::IO_WRITE)
                  && bps.watchpoints().empty() && after.isEmpty(),
              fmt("button=%d panel before: [%s] after: [%s] (want empty)",
                  remove_btn ? 1 : 0,
                  before.join(QStringLiteral(", ")).toUtf8().constData(),
                  after.join(QStringLiteral(", ")).toUtf8().constData()));
    }
}

// ── BPEP: breakpoint enable/disable in the panel and the gutter (GH #225) ──
//
// THE FEATURE, from the user's side. Every newly created breakpoint is
// ENABLED, whichever of the four creation routes made it; a per-row checkbox
// disables one without deleting it; a master switch suspends them all and
// gives them back exactly as they were.
//
// WHAT THESE ROWS ASSERT. The panel is read as a user reads it — the check
// states of the Enabled column, and the rows that are still listed — and the
// EFFECT is read from the BreakpointSet's LIVE query, has_pc(), which is the
// one the hot loop consults. Both halves are needed: "the box is unticked" is
// a label, and a panel that unticked a box without telling the set would
// satisfy it. The backend suite (test/debug/bp_enable_test.cpp) carries the
// other end of that claim — that has_pc() going false is what stops the CPU.
//
// THE GUTTER rows are asserted from PIXELS, because the issue's requirement
// there is about appearance: a suspended breakpoint must still be marked and
// must not look identical to an armed one. They compare an armed rendering
// with a suspended one and never pin a coordinate — see gutter_mark().
//
// Mutation-tested one at a time against the product (reverted from a `cp`
// backup each time); see the branch's report for which mutation kills which
// row.

static void test_breakpoint_enable()
{
    set_group("BPEP");

    DebuggerFixture fx;
    if (!fx.ok) {
        check("BPEP-01", "the panel's Add dialog creates an ENABLED breakpoint", false, "fixture failed");
        return;
    }

    GuiBps bps{fx.mgr->breakpoints()};
    QMenu* bp_menu = menu_named(fx.dbg->menuBar(), QStringLiteral("Breakpoints"));
    DisasmPanel* disasm = fx.dbg->disasm_panel();

    auto reset_set = [&]() {
        bps.set_master_enabled(true);
        bps.clear_all_pc();
        bps.clear_all_watchpoints();
        fx.dbg->breakpoint_panel()->refresh();
        QApplication::processEvents();
    };

    // ── The four creation routes. "Enabled by default" is a claim about
    //    each of them separately, because each reaches a different mutator.

    // BPEP-01 — route 1: the panel's own Add dialog, Execute.
    {
        reset_set();
        QPushButton* add_btn = panel_button(fx.dbg, QStringLiteral("Add"));
        PanelAnswer ans;
        ans.typed       = QStringLiteral("8123");
        ans.combo_index = 0;                       // Execute
        click_and_answer(add_btn, ans);

        check("BPEP-01", "the panel's Add dialog creates an ENABLED breakpoint",
              add_btn && ans.seen && bps.pc_enabled(0x8123) && bps.has_pc(0x8123)
                  && panel_checks(fx.dbg) == QStringLiteral("1")
                  && panel_rows(fx.dbg) == QStringList{QStringLiteral("Execute $8123")},
              fmt("dialog=%d enabled=%d live=%d checks=[%s] rows=[%s]",
                  ans.seen ? 1 : 0, bps.pc_enabled(0x8123) ? 1 : 0,
                  bps.has_pc(0x8123) ? 1 : 0,
                  panel_checks(fx.dbg).toUtf8().constData(),
                  panel_rows(fx.dbg).join(QStringLiteral(", ")).toUtf8().constData()));
    }

    // BPEP-02 — route 2: the Breakpoints MENU. A different entry point
    // (DebuggerWindow::show_add_exec_bp_dialog) reaching the same mutator.
    {
        reset_set();
        QAction* item = item_named(bp_menu, QStringLiteral("Add Execute Breakpoint..."));
        ModalAnswer ans;
        ans.typed = QStringLiteral("8456");
        if (item) trigger_and_answer(item, ans);

        check("BPEP-02", "the Breakpoints menu creates an ENABLED breakpoint",
              item && ans.seen && bps.pc_enabled(0x8456) && bps.has_pc(0x8456)
                  && panel_checks(fx.dbg) == QStringLiteral("1"),
              fmt("item=%d dialog=%d enabled=%d checks=[%s]",
                  item ? 1 : 0, ans.seen ? 1 : 0, bps.pc_enabled(0x8456) ? 1 : 0,
                  panel_checks(fx.dbg).toUtf8().constData()));
    }

    // BPEP-03 — route 3: a click in the disassembly GUTTER. The address it
    // lands on is READ BACK from the set rather than computed from the panel's
    // private layout, so the row asserts enablement and not arithmetic.
    {
        reset_set();
        const bool armed = point_disasm_at(fx.emu, disasm, 0x8000);
        gutter_click(disasm, 1);

        const bool one = bps.pc_breakpoints().size() == 1;
        const uint16_t addr = one ? bps.pc_breakpoints().begin()->first : 0;
        check("BPEP-03", "a disassembly gutter click creates an ENABLED breakpoint",
              armed && one && bps.pc_enabled(addr) && bps.has_pc(addr)
                  && panel_checks(fx.dbg) == QStringLiteral("1"),
              fmt("armed=%d n=%zu addr=$%04X enabled=%d checks=[%s]",
                  armed ? 1 : 0, bps.pc_breakpoints().size(), addr,
                  one && bps.pc_enabled(addr) ? 1 : 0,
                  panel_checks(fx.dbg).toUtf8().constData()));
    }

    // BPEP-04 — route 4: the disassembly CONTEXT MENU's Toggle Breakpoint.
    {
        reset_set();
        const bool armed = point_disasm_at(fx.emu, disasm, 0x8000);
        PopupAnswer ans = pick_from_disasm(disasm, QStringLiteral("Toggle Breakpoint"));
        QApplication::processEvents();

        const bool one = bps.pc_breakpoints().size() == 1;
        const uint16_t addr = one ? bps.pc_breakpoints().begin()->first : 0;
        check("BPEP-04", "the disassembly context menu creates an ENABLED breakpoint",
              armed && ans.found && one && bps.pc_enabled(addr) && bps.has_pc(addr)
                  && panel_checks(fx.dbg) == QStringLiteral("1"),
              fmt("armed=%d picked=%d n=%zu enabled=%d checks=[%s]",
                  armed ? 1 : 0, ans.found ? 1 : 0, bps.pc_breakpoints().size(),
                  one && bps.pc_enabled(addr) ? 1 : 0,
                  panel_checks(fx.dbg).toUtf8().constData()));
    }

    // BPEP-05 — the data half of route 1. Watchpoints are a separate container
    // with a separate mutator, so "enabled by default" is a separate claim.
    {
        reset_set();
        QPushButton* add_btn = panel_button(fx.dbg, QStringLiteral("Add"));
        PanelAnswer ans;
        ans.typed       = QStringLiteral("9000");
        ans.combo_index = 2;                       // Write
        click_and_answer(add_btn, ans);

        check("BPEP-05", "a watchpoint created from the panel is ENABLED too",
              add_btn && ans.seen
                  && bps.watchpoint_enabled(0x9000, WatchType::WRITE)
                  && bps.has_watchpoint(0x9000, WatchType::WRITE)
                  && panel_checks(fx.dbg) == QStringLiteral("1")
                  && panel_rows(fx.dbg) == QStringList{QStringLiteral("Write $9000")},
              fmt("dialog=%d enabled=%d rows=[%s]", ans.seen ? 1 : 0,
                  bps.watchpoint_enabled(0x9000, WatchType::WRITE) ? 1 : 0,
                  panel_rows(fx.dbg).join(QStringLiteral(", ")).toUtf8().constData()));
    }

    // ── The per-breakpoint checkbox.

    // BPEP-06 — THE column. Unticking a row takes the breakpoint OUT of the
    // live set — has_pc() false, which is what the hot loop reads — while the
    // row stays in the panel with its type and address unchanged. A panel that
    // only repainted a checkbox fails the has_pc() half; one that "disabled"
    // by deleting fails the still-listed half.
    {
        reset_set();
        bps.add_pc(0x8123);
        fx.dbg->breakpoint_panel()->refresh();
        set_panel_enabled(fx.dbg, 0, false);

        check("BPEP-06", "unticking a row suspends that breakpoint and leaves "
              "it in the list",
              !bps.has_pc(0x8123) && !bps.pc_enabled(0x8123)
                  && bps.pc_exists(0x8123)
                  && panel_checks(fx.dbg) == QStringLiteral("0")
                  && panel_rows(fx.dbg) == QStringList{QStringLiteral("Execute $8123")},
              fmt("live=%d exists=%d checks=[%s] rows=[%s]",
                  bps.has_pc(0x8123) ? 1 : 0, bps.pc_exists(0x8123) ? 1 : 0,
                  panel_checks(fx.dbg).toUtf8().constData(),
                  panel_rows(fx.dbg).join(QStringLiteral(", ")).toUtf8().constData()));
    }

    // BPEP-07 — and ticking it again arms it.
    {
        set_panel_enabled(fx.dbg, 0, true);
        check("BPEP-07", "re-ticking a row arms that breakpoint again",
              bps.has_pc(0x8123) && bps.pc_enabled(0x8123)
                  && panel_checks(fx.dbg) == QStringLiteral("1"),
              fmt("live=%d checks=[%s]", bps.has_pc(0x8123) ? 1 : 0,
                  panel_checks(fx.dbg).toUtf8().constData()));
    }

    // BPEP-08 — the same, on a watchpoint row. The panel routes the two kinds
    // to different setters (set_pc_enabled vs set_watchpoint_enabled) off one
    // column, so a wrong route here is invisible in BPEP-06.
    {
        reset_set();
        bps.add_watchpoint(0x9000, WatchType::WRITE);
        fx.dbg->breakpoint_panel()->refresh();
        set_panel_enabled(fx.dbg, 0, false);
        const bool off = !bps.has_watchpoint(0x9000, WatchType::WRITE)
                      && bps.watchpoint_exists(0x9000, WatchType::WRITE);
        set_panel_enabled(fx.dbg, 0, true);

        check("BPEP-08", "unticking a watchpoint row suspends the watchpoint, "
              "ticking it back arms it",
              off && bps.has_watchpoint(0x9000, WatchType::WRITE)
                  && panel_rows(fx.dbg) == QStringList{QStringLiteral("Write $9000")},
              fmt("off=%d back_on=%d rows=[%s]", off ? 1 : 0,
                  bps.has_watchpoint(0x9000, WatchType::WRITE) ? 1 : 0,
                  panel_rows(fx.dbg).join(QStringLiteral(", ")).toUtf8().constData()));
    }

    // BPEP-09 — selectivity through the panel: two rows, one unticked, and the
    // OTHER one is still live. A checkbox wired to the master switch by
    // mistake passes BPEP-06 and fails here.
    {
        reset_set();
        bps.add_pc(0x8100);
        bps.add_pc(0x8200);
        fx.dbg->breakpoint_panel()->refresh();
        const int row = panel_row_of(fx.dbg, 0x8100);
        if (row >= 0) set_panel_enabled(fx.dbg, row, false);

        check("BPEP-09", "unticking one row leaves the other armed",
              row >= 0 && !bps.has_pc(0x8100) && bps.has_pc(0x8200)
                  && bps.master_enabled()
                  && panel_checks(fx.dbg) == QStringLiteral("01"),
              fmt("row=%d 8100 live=%d 8200 live=%d checks=[%s]", row,
                  bps.has_pc(0x8100) ? 1 : 0, bps.has_pc(0x8200) ? 1 : 0,
                  panel_checks(fx.dbg).toUtf8().constData()));
    }

    // ── The master switch.

    // BPEP-10 — the control exists, is ON by default, and unticking it
    // suspends an ENABLED breakpoint while leaving the per-breakpoint boxes
    // exactly as they were. That last clause is the interaction the issue asks
    // to get right: the master switch must not consume the individual states.
    {
        reset_set();
        bps.add_pc(0x8100);
        bps.add_pc(0x8200);
        fx.dbg->breakpoint_panel()->refresh();
        const int row = panel_row_of(fx.dbg, 0x8100);
        if (row >= 0) set_panel_enabled(fx.dbg, row, false);

        QCheckBox* master = master_switch(fx.dbg);
        const bool on_by_default = master && master->isChecked();
        if (master) { master->setChecked(false); QApplication::processEvents(); }

        check("BPEP-10", "unticking the master switch suspends every breakpoint "
              "and changes no per-breakpoint box",
              on_by_default && !bps.master_enabled()
                  && !bps.has_pc(0x8100) && !bps.has_pc(0x8200)
                  && bps.pc_exists(0x8100) && bps.pc_exists(0x8200)
                  && !bps.pc_enabled(0x8100) && bps.pc_enabled(0x8200)
                  && panel_checks(fx.dbg) == QStringLiteral("01"),
              fmt("default_on=%d master=%d live=[%d %d] checks=[%s]",
                  on_by_default ? 1 : 0, bps.master_enabled() ? 1 : 0,
                  bps.has_pc(0x8100) ? 1 : 0, bps.has_pc(0x8200) ? 1 : 0,
                  panel_checks(fx.dbg).toUtf8().constData()));
    }

    // BPEP-11 — THE ROUND TRIP, through the control, continuing BPEP-10's
    // state. Everything comes back exactly as it was: same rows, same boxes,
    // and the right one live again.
    {
        QCheckBox* master = master_switch(fx.dbg);
        if (master) { master->setChecked(true); QApplication::processEvents(); }

        check("BPEP-11", "re-ticking the master switch restores exactly the set "
              "that was there",
              master && bps.master_enabled()
                  && !bps.has_pc(0x8100) && bps.has_pc(0x8200)
                  && !bps.pc_enabled(0x8100) && bps.pc_enabled(0x8200)
                  && panel_checks(fx.dbg) == QStringLiteral("01")
                  && panel_rows(fx.dbg) == QStringList{QStringLiteral("Execute $8100"),
                                                       QStringLiteral("Execute $8200")},
              fmt("master=%d live=[%d %d] checks=[%s] rows=[%s]",
                  bps.master_enabled() ? 1 : 0,
                  bps.has_pc(0x8100) ? 1 : 0, bps.has_pc(0x8200) ? 1 : 0,
                  panel_checks(fx.dbg).toUtf8().constData(),
                  panel_rows(fx.dbg).join(QStringLiteral(", ")).toUtf8().constData()));
    }

    // BPEP-12 — the control FOLLOWS the model. GH #220's rule: the set
    // notifies and the views redraw themselves, so a master switch flipped
    // anywhere but this checkbox still has to reach it.
    {
        reset_set();
        bps.add_pc(0x8100);
        fx.dbg->breakpoint_panel()->refresh();
        bps.set_master_enabled(false);       // NOT through the control
        QApplication::processEvents();
        QCheckBox* master = master_switch(fx.dbg);
        const bool unticked = master && !master->isChecked();
        bps.set_master_enabled(true);
        QApplication::processEvents();

        check("BPEP-12", "the master switch control follows the set, not only "
              "the other way round",
              unticked && master && master->isChecked(),
              fmt("unticked=%d reticked=%d", unticked ? 1 : 0,
                  (master && master->isChecked()) ? 1 : 0));
    }

    // ── The gutter.

    // BPEP-13 — a SUSPENDED breakpoint is still marked in the gutter, and does
    // not look like an armed one. Measured from the rendered pixels, and
    // stated as a comparison between the two renderings so no coordinate is
    // pinned: armed is a filled disc (its own centre is red), suspended is a
    // ring (red pixels still there, strictly fewer, centre NOT red).
    {
        reset_set();
        const bool armed_ok = point_disasm_at(fx.emu, disasm, 0x8000);
        bps.add_pc(0x8003);                       // line 1 of the view
        QApplication::processEvents();
        const GutterMark armed = gutter_mark(render_disasm(disasm));

        bps.set_pc_enabled(0x8003, false);
        QApplication::processEvents();
        const GutterMark off = gutter_mark(render_disasm(disasm));

        check("BPEP-13", "a disabled breakpoint is still marked in the gutter, "
              "as a hollow ring rather than a filled dot",
              armed_ok && armed.red > 0 && armed.centre_red &&
                  off.red > 0 && !off.centre_red && off.red < armed.red,
              fmt("armed red=%d centre=%d @(%d,%d); disabled red=%d centre=%d",
                  armed.red, armed.centre_red ? 1 : 0, armed.cx, armed.cy,
                  off.red, off.centre_red ? 1 : 0));
    }

    // BPEP-14 — and the master switch reaches the gutter too. It changes every
    // dot at once, and the disassembly panel subscribes to the PcBreakpoints
    // half only, so this is what proves the master notified that half.
    {
        reset_set();
        const bool armed_ok = point_disasm_at(fx.emu, disasm, 0x8000);
        bps.add_pc(0x8003);
        QApplication::processEvents();
        const GutterMark armed = gutter_mark(render_disasm(disasm));

        bps.set_master_enabled(false);
        QApplication::processEvents();
        const GutterMark off = gutter_mark(render_disasm(disasm));
        bps.set_master_enabled(true);

        check("BPEP-14", "the master switch renders every gutter dot hollow",
              armed_ok && armed.centre_red && off.red > 0 && !off.centre_red,
              fmt("armed red=%d centre=%d; suspended red=%d centre=%d",
                  armed.red, armed.centre_red ? 1 : 0,
                  off.red, off.centre_red ? 1 : 0));
    }

    // BPEP-15 — a gutter click on a SUSPENDED breakpoint REMOVES it. The
    // toggle asks "is one here", not "will one fire"; asking the second would
    // read a disabled breakpoint as absent and stack a second one on top of
    // it, leaving the user unable to clear it from the gutter at all.
    {
        reset_set();
        const bool armed_ok = point_disasm_at(fx.emu, disasm, 0x8000);
        gutter_click(disasm, 1);
        const bool one = bps.pc_breakpoints().size() == 1;
        const uint16_t addr = one ? bps.pc_breakpoints().begin()->first : 0;
        bps.set_pc_enabled(addr, false);
        QApplication::processEvents();
        gutter_click(disasm, 1);                  // the same line again

        check("BPEP-15", "a gutter click on a disabled breakpoint removes it "
              "instead of adding a second",
              armed_ok && one && bps.pc_breakpoints().empty(),
              fmt("first click n=%zu; after second n=%zu (want 0)",
                  one ? size_t(1) : bps.pc_breakpoints().size(),
                  bps.pc_breakpoints().size()));
    }

    // BPEP-16 — Edit MOVES a breakpoint; it does not create one. A disabled
    // breakpoint whose address the user corrects must come back still
    // disabled, or the checkbox silently re-arms behind an unrelated edit.
    {
        reset_set();
        bps.add_pc(0x8100);
        fx.dbg->breakpoint_panel()->refresh();
        set_panel_enabled(fx.dbg, 0, false);

        select_panel_row(fx.dbg, 0);
        QPushButton* edit_btn = panel_button(fx.dbg, QStringLiteral("Edit"));
        PanelAnswer ans;
        ans.typed       = QStringLiteral("8300");
        ans.combo_index = 0;
        click_and_answer(edit_btn, ans);

        check("BPEP-16", "editing a disabled breakpoint's address keeps it "
              "disabled",
              edit_btn && ans.seen && !bps.pc_exists(0x8100)
                  && bps.pc_exists(0x8300) && !bps.pc_enabled(0x8300)
                  && !bps.has_pc(0x8300)
                  && panel_checks(fx.dbg) == QStringLiteral("0"),
              fmt("dialog=%d moved=%d enabled=%d checks=[%s]", ans.seen ? 1 : 0,
                  bps.pc_exists(0x8300) ? 1 : 0, bps.pc_enabled(0x8300) ? 1 : 0,
                  panel_checks(fx.dbg).toUtf8().constData()));
    }

    // BPEP-17 — a WATCHPOINT row's checkbox is painted from THE MODEL.
    //
    // Review found this hole: hardcoding the watchpoint branch of
    // rebuild_entries() to `true` — every watchpoint row always drawn
    // checked, whatever the model says — left the whole suite green.
    // panel_rows() never reads column 0, and BPEP-08 exercises a watchpoint's
    // checkbox but asserts only the behavioural side effect. So the PC half of
    // "the column shows the real state" was pinned and the watchpoint half was
    // left to inference.
    //
    // Two halves, because they reach rebuild_entries() by different routes:
    // a table BUILT from an already-disabled model, and a table REBUILT after
    // the user unticked a row. The second needs the explicit refresh():
    // apply_enabled_cell() deliberately suppresses the rebuild inside its own
    // itemChanged signal, so without it the row would only re-read the
    // checkbox the test itself set.
    {
        reset_set();
        bps.add_watchpoint(0x9000, WatchType::WRITE);
        bps.add_watchpoint(0xA000, WatchType::READ);
        bps.set_watchpoint_enabled(0xA000, WatchType::READ, false);
        fx.dbg->breakpoint_panel()->refresh();
        QApplication::processEvents();
        const QString built = panel_checks(fx.dbg);       // want "10"
        const QStringList built_rows = panel_rows(fx.dbg);

        const int row = panel_row_of(fx.dbg, 0x9000);
        if (row >= 0) set_panel_enabled(fx.dbg, row, false);
        fx.dbg->breakpoint_panel()->refresh();            // rebuild FROM the model
        QApplication::processEvents();
        const QString rebuilt = panel_checks(fx.dbg);     // want "00"

        bps.set_watchpoint_enabled(0xA000, WatchType::READ, true);
        fx.dbg->breakpoint_panel()->refresh();
        QApplication::processEvents();
        const QString back = panel_checks(fx.dbg);        // want "01"

        check("BPEP-17", "a watchpoint row's checkbox shows that watchpoint's "
              "real enabled state, built and rebuilt",
              row >= 0
                  && built    == QStringLiteral("10")
                  && rebuilt  == QStringLiteral("00")
                  && back     == QStringLiteral("01")
                  && built_rows == QStringList{QStringLiteral("Write $9000"),
                                               QStringLiteral("Read $A000")},
              fmt("row=%d built=[%s] (want 10) rebuilt=[%s] (want 00) "
                  "back=[%s] (want 01) rows=[%s]", row,
                  built.toUtf8().constData(), rebuilt.toUtf8().constData(),
                  back.toUtf8().constData(),
                  built_rows.join(QStringLiteral(", ")).toUtf8().constData()));
    }

    // BPEP-18 — GH #278 WP4c: at ONE address the rows list as BreakpointSet's
    // panel listed them — the Execute breakpoint first, then the data
    // breakpoints in the order they were created.
    {
        reset_set();
        bps.add_watchpoint(0x9000, WatchType::WRITE);
        bps.add_pc(0x9000);
        bps.add_watchpoint(0x9000, WatchType::READ);
        const QStringList rows = panel_rows(fx.dbg);
        check("BPEP-18", "at one address the Execute row lists first, then the data "
              "rows in creation order",
              rows == QStringList{QStringLiteral("Execute $9000"),
                                  QStringLiteral("Write $9000"),
                                  QStringLiteral("Read $9000")},
              fmt("rows=[%s]", rows.join(QStringLiteral(", ")).toUtf8().constData()));
    }

    reset_set();
}

// ── BPOW: every owner's subscriptions, and whose are editable ─────────
//
// GH #278 WP4c, REQ-qt-13d. The Breakpoints panel lists the BACKEND's
// subscriptions, and not only the GUI's: a script or a remote debugger that
// subscribed is listed too, marked with its client, READ-ONLY — the GUI cannot
// untick, edit, remove or clear another client's breakpoint. Another client's
// change reaches the panel through the backend's SubscriptionsChanged push,
// which the GUI's listener only RECORDS (REQ-qt-15b): the panel shows it at the
// next tick — the pump, then check_breakpoint_hit() — and not before.

static void test_breakpoint_owners()
{
    set_group("BPOW");

    DebuggerFixture fx;
    if (!fx.ok) {
        check("BPOW-01", "another client's subscription reaches the panel at the next tick", false, "fixture failed");
        check("BPOW-02", "another client's row is read-only in the panel", false, "fixture failed");
        check("BPOW-03", "a master switch flipped outside the panel reaches its control", false, "fixture failed");
        check("BPOW-04", "another client's Execute breakpoint draws no gutter dot", false, "fixture failed");
        check("BPOW-05", "Edit on another client's row is refused", false, "fixture failed");
        check("BPOW-06", "a second gutter click removes the GUI's own breakpoint and leaves the other "
              "client's in the list", false, "fixture failed");
        return;
    }
    GuiBps bps{fx.mgr->breakpoints()};
    bps.clear_all_pc();
    bps.clear_all_watchpoints();
    fx.dbg->breakpoint_panel()->refresh();

    const jnext::dbg::ClientId remote =
        fx.backend->attach(jnext::dbg::ClientInfo{"remote", jnext::dbg::ClientKind::Dzrp}).value;
    auto tick = [&]() {                              // QtApp: the pump, then the tick
        fx.backend->pump(jnext::dbg::PumpBudget{});
        fx.mgr->check_breakpoint_hit();
        QApplication::processEvents();
    };
    tick();                                          // settle the attach
    const QString expect = QStringLiteral("Execute (client %1) $7000").arg(remote);

    // BPOW-01 — listed, marked with its owner, at the tick and not before; and
    // its removal reaches the panel the same way.
    {
        jnext::dbg::Subscription s;
        s.kind = jnext::dbg::EventKind::Execute;
        s.action = jnext::dbg::Action::Stop;
        s.filter.lo = s.filter.hi = 0x7000;
        const jnext::dbg::EventId id = fx.backend->subscribe(remote, s).value;
        const QStringList before_tick = panel_rows(fx.dbg);
        tick();
        const QStringList after_tick = panel_rows(fx.dbg);
        fx.backend->unsubscribe(remote, id);
        tick();
        const QStringList after_remove = panel_rows(fx.dbg);
        check("BPOW-01", "another client's subscription reaches the panel at the next "
              "tick — marked with its client — and its removal does too",
              before_tick.isEmpty() && after_tick == QStringList{expect} &&
                  after_remove.isEmpty(),
              fmt("before tick [%s] after [%s] (want \"%s\") after remove [%s]",
                  before_tick.join(QStringLiteral(", ")).toUtf8().constData(),
                  after_tick.join(QStringLiteral(", ")).toUtf8().constData(),
                  expect.toUtf8().constData(),
                  after_remove.join(QStringLiteral(", ")).toUtf8().constData()));
    }

    // BPOW-02 — read-only: its On cell is not user-checkable, and neither the
    // panel's Remove nor the menu's Clear All removes it — while the GUI's own
    // row beside it IS removed by Clear All.
    {
        jnext::dbg::Subscription s;
        s.kind = jnext::dbg::EventKind::Execute;
        s.action = jnext::dbg::Action::Stop;
        s.filter.lo = s.filter.hi = 0x7000;
        fx.backend->subscribe(remote, s);
        tick();
        bps.add_pc(0x7100);                          // the GUI's own
        const QString checks = panel_checks(fx.dbg); // want "x1": foreign, own
        const int row = panel_row_of(fx.dbg, 0x7000);
        select_panel_row(fx.dbg, row);
        if (QPushButton* rm = panel_button(fx.dbg, QStringLiteral("Remove"))) {
            rm->click();
            QApplication::processEvents();
        }
        const QStringList after_remove = panel_rows(fx.dbg);
        QMenu* bp_menu = menu_named(fx.dbg->menuBar(), QStringLiteral("Breakpoints"));
        if (QAction* clear = item_named(bp_menu, QStringLiteral("Clear All Breakpoints"))) {
            clear->trigger();
            QApplication::processEvents();
        }
        const QStringList after_clear = panel_rows(fx.dbg);
        check("BPOW-02", "another client's row is read-only: not tickable, and "
              "neither Remove nor Clear All deletes it (Clear All takes only the "
              "GUI's own)",
              row == 0 && checks == QStringLiteral("x1") &&
                  after_remove == QStringList{expect, QStringLiteral("Execute $7100")} &&
                  after_clear == QStringList{expect},
              fmt("row=%d checks=[%s] after Remove [%s] after Clear All [%s]", row,
                  checks.toUtf8().constData(),
                  after_remove.join(QStringLiteral(", ")).toUtf8().constData(),
                  after_clear.join(QStringLiteral(", ")).toUtf8().constData()));
    }
    // BPOW-03 — the MASTER SWITCH flipped from outside the panel (it is one
    // switch for every client, and any client may flip it) reaches the panel's
    // control at the next tick even with NOTHING listed: the model notifies a
    // master flip by itself, not only through the rows it changes.
    {
        bps.clear_all_pc();
        bps.clear_all_watchpoints();
        for (const auto& si : fx.backend->subscriptions(false))   // the remote's too
            fx.backend->unsubscribe(si.owner, si.id);
        tick();
        QCheckBox* master = master_switch(fx.dbg);
        const bool empty_on = panel_rows(fx.dbg).isEmpty() && master && master->isChecked();
        fx.backend->set_master_enabled(false);
        const bool before_tick = master && master->isChecked();
        tick();
        const bool off = master && !master->isChecked();
        fx.backend->set_master_enabled(true);
        tick();
        check("BPOW-03", "a master switch flipped outside the panel reaches its "
              "control at the next tick, with no breakpoint listed",
              empty_on && before_tick && off && master->isChecked(),
              fmt("empty+on=%d still on before tick=%d off after tick=%d on again=%d",
                  empty_on, before_tick, off, master && master->isChecked()));
    }
    // BPOW-04 — the GUTTER draws and toggles only this GUI's Execute
    // breakpoints. Another client's Execute subscription at a line draws no
    // dot, and a gutter click there ADDS the GUI's own — it does not try to
    // remove the other client's (which the backend would refuse, leaving the
    // click doing nothing).
    {
        DisasmPanel* disasm = fx.dbg->disasm_panel();
        bps.clear_all_pc();
        bps.clear_all_watchpoints();
        jnext::dbg::Subscription s;
        s.kind = jnext::dbg::EventKind::Execute;
        s.action = jnext::dbg::Action::Stop;
        s.filter.lo = s.filter.hi = 0x8003;          // line 1 of the view below
        fx.backend->subscribe(remote, s);
        tick();
        const bool armed = point_disasm_at(fx.emu, disasm, 0x8000);
        const GutterMark before = gutter_mark(render_disasm(disasm));
        gutter_click(disasm, 1);
        const bool own_added = bps.pc_exists(0x8003) && bps.has_pc(0x8003);
        const GutterMark after = gutter_mark(render_disasm(disasm));
        const QStringList rows = panel_rows(fx.dbg);
        check("BPOW-04", "another client's Execute breakpoint draws no gutter dot, and "
              "a gutter click there adds the GUI's own",
              armed && before.red == 0 && own_added && after.red > 0 &&
                  rows == QStringList{QStringLiteral("Execute (client %1) $8003").arg(remote),
                                      QStringLiteral("Execute $8003")},
              fmt("armed=%d red before=%d own added=%d red after=%d rows=[%s]", armed,
                  before.red, own_added, after.red,
                  rows.join(QStringLiteral(", ")).toUtf8().constData()));
        bps.clear_all_pc();
    }
    // BPOW-06 — a second gutter click removes the GUI's own breakpoint and ONLY that:
    // the other client's stays (the user guide says so: "Whose breakpoints the
    // gutters show and change").
    {
        DisasmPanel* disasm = fx.dbg->disasm_panel();
        bps.clear_all_pc();
        for (const auto& si : fx.backend->subscriptions(false))
            fx.backend->unsubscribe(si.owner, si.id);
        jnext::dbg::Subscription s;
        s.kind = jnext::dbg::EventKind::Execute;
        s.action = jnext::dbg::Action::Stop;
        s.filter.lo = s.filter.hi = 0x8003;
        fx.backend->subscribe(remote, s);
        tick();
        const bool armed = point_disasm_at(fx.emu, disasm, 0x8000);
        gutter_click(disasm, 1);
        const bool own_added = bps.pc_exists(0x8003);
        gutter_click(disasm, 1);
        const bool own_gone = !bps.pc_exists(0x8003);
        const QStringList rows = panel_rows(fx.dbg);
        check("BPOW-06", "a second gutter click removes the GUI's own breakpoint and leaves the other "
              "client's in the list",
              armed && own_added && own_gone &&
                  rows == QStringList{QStringLiteral("Execute (client %1) $8003").arg(remote)},
              fmt("armed=%d added=%d gone=%d rows=[%s]", armed, own_added, own_gone,
                  rows.join(QStringLiteral(", ")).toUtf8().constData()));
        bps.clear_all_pc();
    }
    // BPOW-05 — the panel's Edit refuses another client's row (WP4c review,
    // M22): no dialog opens, and the row is not copied. Without the refusal the
    // edit's remove() is a no-op on a row the GUI does not own, and its add()
    // makes the GUI an OWN copy at the answered address.
    {
        for (const auto& si : fx.backend->subscriptions(false))
            fx.backend->unsubscribe(si.owner, si.id);
        jnext::dbg::Subscription s;
        s.kind = jnext::dbg::EventKind::Execute;
        s.action = jnext::dbg::Action::Stop;
        s.filter.lo = s.filter.hi = 0x7000;
        fx.backend->subscribe(remote, s);
        tick();
        const QStringList before = panel_rows(fx.dbg);
        select_panel_row(fx.dbg, 0);
        QPushButton* edit_btn = panel_button(fx.dbg, QStringLiteral("Edit"));
        PanelAnswer ans;
        ans.typed       = QStringLiteral("7000");
        ans.combo_index = 0;
        click_and_answer(edit_btn, ans);
        tick();
        const QStringList after = panel_rows(fx.dbg);
        check("BPOW-05", "Edit on another client's row is refused: no dialog, and no "
              "own copy of it is made",
              edit_btn && before == QStringList{expect} && !ans.seen &&
                  after == QStringList{expect},
              fmt("button=%d before [%s] dialog=%d after [%s] (want only \"%s\")",
                  edit_btn != nullptr, before.join(QStringLiteral(", ")).toUtf8().constData(),
                  ans.seen, after.join(QStringLiteral(", ")).toUtf8().constData(),
                  expect.toUtf8().constData()));
    }
    fx.backend->detach(remote);
}

// ── DBG: the main window's Debug menu is not a dead end ───────────────

static void test_debug_menu()
{
    set_group("DBG");

    MainWindowFixture fx;
    if (!fx.ok) {
        check("GH215-04", "the Debug menu offers the Debugger toggle", false, "fixture failed");
        check("GH215-05", "Debug and View carry the SAME Debugger QAction", false, "fixture failed");
        check("GH215-06", "toggling from Debug enables the debugger and checks both entries", false, "fixture failed");
        check("GH215-07", "the toolbar Debug button still toggles the debugger", false, "fixture failed");
        return;
    }

    QMenuBar* bar = fx.win.menuBar();
    QMenu* debug_menu = menu_named(bar, QStringLiteral("Debug"));
    QMenu* view_menu  = menu_named(bar, QStringLiteral("View"));
    QAction* from_debug = item_named(debug_menu, QStringLiteral("Debugger"));
    QAction* from_view  = item_named(view_menu,  QStringLiteral("Debugger"));

    // GH215-04 — THE issue's second half. The Debug menu held Magic Breakpoint
    // and nothing else, so the menu named after the debugger did not offer it.
    {
        QStringList items;
        if (debug_menu)
            for (QAction* a : debug_menu->actions())
                if (!a->isSeparator()) items << visible(a->text());
        check("GH215-04", "the Debug menu offers the Debugger toggle",
              from_debug != nullptr && from_debug->isCheckable(),
              debug_menu ? fmt("Debug menu holds: %s",
                               items.join(QStringLiteral(" | ")).toUtf8().constData())
                         : "no menu titled \"Debug\" on the main menu bar");
    }

    // GH215-05 — one QAction, two menus. A COPY would give the user two
    // checkmarks that drift apart, which is worse than the dead end being
    // fixed. Pointer identity is the whole mechanism, so it is asserted
    // directly rather than inferred from the states agreeing once.
    check("GH215-05", "Debug and View carry the SAME Debugger QAction",
          from_debug != nullptr && from_debug == from_view,
          fmt("debug=%p view=%p", static_cast<void*>(from_debug),
              static_cast<void*>(from_view)));

    DebuggerManager* mgr = fx.win.debugger_manager();

    // GH215-06 — the observable consequence: driving the Debug-menu entry
    // really enables the debugger, and the View entry shows it. trigger() is
    // used bare, never preceded by setChecked(): QAction::trigger() TOGGLES a
    // checkable action itself and then emits triggered(newState), so pre-
    // setting the state inverts the argument the manager's slot receives — a
    // trigger meant to enable arrives as set_enabled(false).
    {
        const bool was_enabled = mgr->is_enabled();
        if (from_debug && !was_enabled) {
            from_debug->trigger();
            QApplication::processEvents();
        }
        const bool now_enabled = mgr->is_enabled();
        const bool debug_checked = from_debug && from_debug->isChecked();
        const bool view_checked  = from_view  && from_view->isChecked();
        check("GH215-06", "toggling from Debug enables the debugger and checks both entries",
              now_enabled && debug_checked && view_checked,
              fmt("was_enabled=%d now_enabled=%d debug_checked=%d view_checked=%d",
                  was_enabled ? 1 : 0, now_enabled ? 1 : 0,
                  debug_checked ? 1 : 0, view_checked ? 1 : 0));
    }

    // GH215-07 — NOT a regression row for #215: the toolbar button worked
    // before the change and works after. It is recorded rather than assumed
    // because "the toolbar keeps working" was an explicit constraint on this
    // fix, and the toolbar's checkmark rides a DIFFERENT wire from the menu's
    // (DebuggerManager::enabled_changed, not the shared QAction) — so nothing
    // above would notice if the second menu route had broken it.
    {
        QAction* toolbar_btn = nullptr;
        for (QToolBar* tb : fx.win.findChildren<QToolBar*>())
            for (QAction* a : tb->actions())
                if (a->text() == QStringLiteral("Debug") && a->isCheckable())
                    toolbar_btn = a;

        bool ok = false;
        std::string detail = "no checkable \"Debug\" toolbar action";
        if (toolbar_btn) {
            // Whatever state GH215-06 left, drive the button to the opposite
            // and back, and require the manager to follow both times. Bare
            // trigger() again — see GH215-06 on why setChecked() must not
            // precede it. The button starts in sync because DebuggerManager::
            // enabled_changed is wired to its setChecked, which is the wire
            // this row is here to keep alive.
            const bool start = mgr->is_enabled();
            toolbar_btn->trigger();
            QApplication::processEvents();
            const bool flipped = mgr->is_enabled();

            toolbar_btn->trigger();
            QApplication::processEvents();
            const bool restored = mgr->is_enabled();

            ok = (flipped == !start) && (restored == start)
                 && toolbar_btn->isChecked() == start;
            detail = fmt("start=%d flipped=%d restored=%d button_checked=%d",
                         start ? 1 : 0, flipped ? 1 : 0, restored ? 1 : 0,
                         toolbar_btn->isChecked() ? 1 : 0);
        }
        check("GH215-07", "the toolbar Debug button still toggles the debugger",
              ok, detail);
    }
}

// ── F5R: Run on an already-running machine is a no-op (GH #223) ───────
//
// DebuggerManager::on_run() had no pause check, unlike on_run_to_eof() and
// on_run_to_eosl(), which both open with `if (!paused()) return;`. So F5 on a
// machine that was already running ran DebugState::resume()'s body anyway.
// After #221 the dangerous half of that is gone (no step-off arm is raised
// without a real paused -> running edge, so no breakpoint is swallowed) and
// exactly one observable effect was left:
//
//     void DebugState::resume() {
//         unpause_();                   // no-op when not paused
//         step_mode_ = StepMode::NONE;
//         data_bp_hit_ = false;
//         breakpoints_.clear_oneshot(); // <-- the pending Run to Here, gone
//     }
//
// It is easy to hit and gives no feedback: MainWindow's F5 handler forwards to
// on_run() whenever the debugger is ENABLED — no debugger focus or visibility
// required — so set a Run to Here, alt-tab to the emulator, press F5 out of
// habit, and the target you are waiting for has been cancelled. The machine
// runs on and nothing says why.
//
// Owner's decision: F5 on a running machine is a no-op, and is NOT passed to
// the guest either.
//
// WHAT THE ROWS PIN
//
//   GH223-01  the normal path, unchanged: on_run() while PAUSED still resumes.
//             This is the row that fails if the guard is written the wrong way
//             round, which is the one plausible way to get this wrong.
//   GH223-02  THE DEFECT: on_run() while RUNNING leaves a pending one-shot
//             alone, so the Run to Here still fires.
//   GH223-03  the key never reaches the emulated machine.
//
// GH223-03 is not decoration, but be precise about what it defends. A "no-op"
// F5 that fell through would reach `case Qt::Key_F5` further down MainWindow::
// keyPressEvent and drive the guest's F-key FSM — and TODAY that is INERT:
// jnext implements no F5 side effect at all (emu_fnkeys.h:71-72 puts F5/F6 out
// of scope for G132, tracked under G147; fire_mf_side_effects() dispatches
// F2/F3/F7/F8 only), so no NextREG is written. The fall-through mutation below
// measures exactly that — the FSM moves and nothing else does.
//
// On real HARDWARE F5 is the expansion-bus enable hotkey (zxnext.vhd:6344
// `hotkey_expbus_enable`, effect at :2190 `nr_80_expbus(7) <= '1'`), and NR 0x80
// bit 7 does have live consumers in jnext — NmiSource, and NR 0x07's
// actual-speed readback (emulator.cpp:1460, :8972). It is only the F5 WRITE
// path into that bit which is missing. So this row pins the contract against a
// future G147 completion rather than against a coupling that exists now, and it
// fails if someone later "tidies" the intercept into a fall-through.
//
// Observing it needs a trick, because a completed F5 dispatch leaves no trace:
// simulate_mf_fkey_press() drives IDLE -> A11 -> A12 -> CHECK -> DONE -> IDLE
// and clears local_fnkeys on the way out, so before and after are identical on
// a fresh FSM. So the FSM is ARMED into a distinctive mid-scan state first
// (a membrane F3 press plus one tick = MF_ROW_A11): a dispatched F5 would call
// press_membrane_fkey(5) + 5 ticks + release_membrane() straight over the top
// of it and leave the FSM back at IDLE, while a consumed F5 leaves it exactly
// where it was. Both directions are asserted in the one row — the
// debugger-disabled arm is what proves the observation has teeth.
//
// Discriminative — each row was mutation-tested against the product, one
// mutation at a time (the product reverted from a `cp` backup each time):
//   the new `if (!paused()) return;` removed from on_run()
//                                 -> GH223-02 fails (PC=$800E: the one-shot was
//                                    cancelled), -01 and -03 still pass.
//   the guard inverted to `if (paused()) return;`
//                                 -> BOTH -01 and -02 fail; -03 still passes.
//                                    -02 dies here too, which is worth stating
//                                    because it is not obvious: inverting the
//                                    guard blocks only the paused case, so the
//                                    running case still falls through to
//                                    resume() and still cancels the one-shot.
//                                    -01 is therefore the row that distinguishes
//                                    this mutation from the one above.
//   MainWindow's F5 `event->accept(); return;` replaced by a fall-through
//                                 -> GH223-03 fails (debugger-on state moves to
//                                    MF_CHECK: the FSM was driven), -01/-02 pass.
//                                    This one also settles a question the row
//                                    raises: it proves -03 is measuring
//                                    MainWindow's intercept and not the debugger
//                                    window's own F5 QAction, which would
//                                    otherwise be an alternative explanation for
//                                    a consumed key.

namespace {

/// A 48K machine with a real DebuggerManager attached. The program is
/// byte-identical to test/debug/resume_step_off_test.cpp's LINEAR fixture, so
/// the DebugState-level suite and this DebuggerManager-level one are talking
/// about the same machine:
///
///   8000  00 x6        NOP x6
///   8006  3A 00 90     LD A,(0x9000)   <- the breakpoint we stop at first
///   8009  3E 5A        LD A,0x5A
///   800B  32 00 90     LD (0x9000),A   <- the Run to Here target
///   800E  18 FE        JR $            <- park; where a cancelled one-shot ends
struct RunGuardFixture {
    static constexpr uint16_t PROG = 0x8000;
    static constexpr uint16_t BP   = 0x8006;
    static constexpr uint16_t TGT  = 0x800B;
    static constexpr uint16_t PARK = 0x800E;

    Emulator         emu;
    // GH #278 WP2 — the loop owner's backend (QtApp::debugger()), built
    // after init() and declared before the window, so it outlives the manager.
    std::unique_ptr<jnext::dbg::Debugger> backend;
    QMainWindow      win;
    DebuggerManager* mgr = nullptr;
    bool             ok  = false;

    RunGuardFixture() {
        EmulatorConfig cfg;
        cfg.type                 = MachineType::ZX48K;
        cfg.rewind_buffer_frames = 0;
        if (!emu.init(cfg)) return;

        // Interrupts off, so no frame interrupt lands in the middle of a
        // measured run; SP parked well away from the program.
        Z80Registers r = emu.cpu().get_registers();
        r.PC   = PROG;
        r.SP   = 0xFF00;
        r.IFF1 = 0;
        r.IFF2 = 0;
        emu.cpu().set_registers(r);

        static const uint8_t prog[] = {
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x3A, 0x00, 0x90,
            0x3E, 0x5A,
            0x32, 0x00, 0x90,
            0x18, 0xFE,
        };
        for (size_t i = 0; i < sizeof(prog); ++i)
            emu.mmu().write(static_cast<uint16_t>(PROG + i), prog[i]);
        emu.mmu().write(0x9000, 0x00);

        backend = std::make_unique<jnext::dbg::Debugger>(emu);
        mgr = new DebuggerManager(&win, *backend, &win);   // parented → auto-freed
        ok  = mgr->set_enabled(true);                  // attaches: arms the machine
    }
    ~RunGuardFixture() {
        if (mgr) mgr->set_enabled(false, /*prompt_on_corrupt=*/false);
    }

    uint16_t pc() { return emu.cpu().get_registers().PC; }
    bool paused() { return emu.debug_state().paused(); }
    void run_until_paused(int max_frames = 4) {
        for (int i = 0; i < max_frames && !paused(); ++i)
            emu.run_frame();
    }
};

} // namespace

static void test_run_guard()
{
    set_group("F5R");

    // GH223-01 — the normal path is untouched. Stop at a breakpoint, clear it,
    // press Run: the machine must resume and reach the park. The guard is a
    // one-line early return and the obvious way to get it wrong is to test the
    // wrong sense of paused(), which this row and GH223-02 catch between them.
    {
        RunGuardFixture fx;
        if (!fx.ok) {
            check("GH223-01", "Run on a PAUSED machine still resumes it",
                  false, "fixture failed");
        } else {
            fx.mgr->breakpoints().add(BreakpointModel::Execute, RunGuardFixture::BP);
            fx.run_until_paused();
            const bool stopped = fx.paused() && fx.pc() == RunGuardFixture::BP;

            fx.mgr->breakpoints().remove(BreakpointModel::Execute, RunGuardFixture::BP);
            fx.mgr->on_run();
            const bool released = !fx.paused();

            fx.run_until_paused();
            check("GH223-01", "Run on a PAUSED machine still resumes it",
                  stopped && released && !fx.paused()
                      && fx.pc() == RunGuardFixture::PARK,
                  fmt("stopped=%d released=%d after-run paused=%d PC=$%04X "
                      "(want $%04X)", stopped ? 1 : 0, released ? 1 : 0,
                      fx.paused() ? 1 : 0, fx.pc(), RunGuardFixture::PARK));
        }
    }

    // GH223-02 — THE DEFECT. Stop at a breakpoint, ask for Run to Here at
    // 0x800B (which unpauses and leaves a one-shot armed), then press F5 as the
    // user does out of habit at the emulator window. The one-shot must survive
    // and stop the machine at 0x800B.
    //
    // Before the guard, on_run()'s resume() called clear_oneshot() and the
    // machine sailed past 0x800B to the park at 0x800E without ever pausing —
    // so PC=$800E with paused=0 is precisely the failure this row names.
    //
    // The Run to Here is issued down the disassembly's run_to_requested signal,
    // i.e. DebuggerManager's own handler (since GH #278 WP2 the backend's
    // run_to(), a transient Execute). That handler is deliberately NOT guarded
    // (a fresh target is sensible on a running machine); on_run() is the one
    // that had no business touching it.
    {
        RunGuardFixture fx;
        if (!fx.ok) {
            check("GH223-02", "Run on a RUNNING machine leaves a pending "
                  "Run-to-Here one-shot alone", false, "fixture failed");
        } else {
            fx.mgr->breakpoints().add(BreakpointModel::Execute, RunGuardFixture::BP);
            fx.run_until_paused();
            const bool stopped = fx.paused() && fx.pc() == RunGuardFixture::BP;

            fx.mgr->breakpoints().remove(BreakpointModel::Execute, RunGuardFixture::BP);
            // Run to Here, down the disassembly's own wire to the manager.
            emit fx.mgr->debugger_window_ptr()->disasm_panel()->run_to_requested(
                RunGuardFixture::TGT);
            const bool running = !fx.paused();

            fx.mgr->on_run();          // the habitual, redundant F5
            fx.run_until_paused();

            check("GH223-02", "Run on a RUNNING machine leaves a pending "
                  "Run-to-Here one-shot alone",
                  stopped && running && fx.paused()
                      && fx.pc() == RunGuardFixture::TGT,
                  fmt("stopped=%d running=%d paused=%d PC=$%04X (want $%04X; "
                      "$%04X means the one-shot was cancelled)",
                      stopped ? 1 : 0, running ? 1 : 0, fx.paused() ? 1 : 0,
                      fx.pc(), RunGuardFixture::TGT, RunGuardFixture::PARK));
        }
    }

    // GH223-03 — and the no-op F5 does not leak into the guest. See the group
    // banner for why the FSM has to be pre-armed to see this at all, and for
    // what a fall-through would and would not reach.
    {
        MainWindowFixture fx;
        DebuggerManager*  mgr = fx.ok ? fx.win.debugger_manager() : nullptr;
        if (!mgr) {
            check("GH223-03", "F5 with the debugger enabled never reaches the "
                  "guest F-key FSM", false, "fixture failed");
        } else {
            mgr->set_enabled(true);
            // The machine must be RUNNING: that is the case under test.
            if (fx.emu.debug_state().paused())
                fx.emu.debug_state().resume();
            fx.win.activateWindow();

            // Arm the guest FSM mid-scan. No processEvents() from here to the
            // read-back: MainWindow drives run_frame() off a QTimer, and a
            // frame would tick the FSM underneath the measurement.
            auto arm = [&fx]() {
                fx.emu.emu_fnkeys().reset();
                fx.emu.emu_fnkeys().press_membrane_fkey(3);
                fx.emu.emu_fnkeys().tick();      // IDLE -> MF_ROW_A11
            };

            arm();
            const auto armed = fx.emu.emu_fnkeys().state();
            QKeyEvent on(QEvent::KeyPress, Qt::Key_F5, Qt::NoModifier);
            QApplication::sendEvent(&fx.win, &on);
            const auto after_enabled = fx.emu.emu_fnkeys().state();

            // Control: with the debugger OFF the very same key DOES drive the
            // FSM to completion. Without this half the row would pass against a
            // build where F5 never reached the FSM for some unrelated reason.
            mgr->set_enabled(false, /*prompt_on_corrupt=*/false);
            arm();
            QKeyEvent off(QEvent::KeyPress, Qt::Key_F5, Qt::NoModifier);
            QApplication::sendEvent(&fx.win, &off);
            const auto after_disabled = fx.emu.emu_fnkeys().state();

            // The FSM only ever advances when something ticks it, so "did not
            // move" is exactly "was never dispatched". The control arm's
            // landing state is deliberately NOT pinned to a literal: five
            // unsolicited ticks from a mid-scan state land where the FSM's own
            // transition table puts them (MF_CHECK, as it happens), and that is
            // an artefact of the arming trick rather than part of the contract.
            // What is asserted is the only thing that matters — it moved.
            const bool armed_ok = (armed == EmuFnKeys::State::MF_ROW_A11);
            const bool held     = (after_enabled == armed);
            const bool control  = (after_disabled != armed);

            check("GH223-03", "F5 with the debugger enabled never reaches the "
                  "guest F-key FSM",
                  armed_ok && held && control,
                  fmt("armed=%d (want MF_ROW_A11=1) debugger-on state=%d "
                      "(want unchanged, =%d) debugger-off state=%d (want "
                      "anything else — the FSM must have been driven)",
                      static_cast<int>(armed), static_cast<int>(after_enabled),
                      static_cast<int>(armed),
                      static_cast<int>(after_disabled)));
        }
    }
}

// ── MBP: Debug ▸ Magic Breakpoint toggles on the RUNNING machine ─────
//
// GH #239 (found while auditing every in-place Emulator::init() call once the
// in-place Emulator::reset() was removed). The menu's handler used to copy
// config(), flip magic_breakpoint and call init(cfg) — a full in-place
// re-initialisation of the machine being debugged: RAM cleared, ROM re-seeded
// and, on a booted NextZXOS machine, a drop into 48K BASIC (the Task 70
// symptom; reproduced by driving that exact sequence headless). And because
// init() only ever INSTALLED the hook, unticking it never disarmed it.
//
// Oracle: the menu's own promise — a checkable debugger toggle that enables
// "magic breakpoints (ED FF / FD 00)". Toggling a debugger facility must not
// touch the machine; the tick must mean what the CPU does.
//
// Witnesses that a re-initialisation happened: a RAM byte (init() zero-fills
// RAM) and NR 0x07 (init() resets the NextREG file to 3.5 MHz).

namespace {

/// Put ED FF at 0x8000, point PC at it and execute one instruction. True when
/// that paused the debugger — i.e. the magic breakpoint is armed.
bool ed_ff_pauses(Emulator& emu) {
    emu.debug_state().resume();
    emu.mmu().write(0x8000, 0xED);
    emu.mmu().write(0x8001, 0xFF);
    Z80Registers r = emu.cpu().get_registers();
    r.PC = 0x8000;
    emu.cpu().set_registers(r);
    (void)emu.cpu().execute();
    const bool paused = emu.debug_state().paused();
    emu.debug_state().resume();
    return paused;
}

}  // namespace

static void test_magic_breakpoint_menu()
{
    set_group("MBP");

    MainWindowFixture fx;
    if (!fx.ok) {
        check("MBP-01", "ticking Magic Breakpoint arms it without re-initialising the machine",
              false, "fixture failed");
        check("MBP-02", "unticking Magic Breakpoint disarms it, again without a re-init",
              false, "fixture failed");
        check("MBP-03", "the item shows the bound machine's arm", false, "fixture failed");
        return;
    }

    QMenu* debug_menu = menu_named(fx.win.menuBar(), QStringLiteral("Debug"));
    QAction* item = item_named(debug_menu, QStringLiteral("Magic Breakpoint"));

    // Witnesses that init() did NOT run: a RAM byte clear of the ED FF probe,
    // and NR 0x07 at 28 MHz (init() returns it to 3.5 MHz).
    fx.emu.port().out(0x243B, 0x07);    // NR 0x07 = 28 MHz, via the guest's port path
    fx.emu.port().out(0x253B, 0x03);
    fx.emu.mmu().write(0x9000, 0x5A);
    const bool armed_before = ed_ff_pauses(fx.emu);

    // MBP-01 — tick it. trigger() toggles a checkable action itself.
    if (item) { item->trigger(); QApplication::processEvents(); }
    const bool armed_after_tick = ed_ff_pauses(fx.emu);
    const uint8_t ram_tick = fx.emu.mmu().read(0x9000);
    const uint8_t nr07_tick = fx.emu.nextreg().read(0x07) & 0x03;
    check("MBP-01", "ticking Magic Breakpoint arms it without re-initialising the machine",
          item != nullptr && item->isCheckable() && !armed_before &&
              item->isChecked() && armed_after_tick &&
              fx.emu.config().magic_breakpoint &&
              ram_tick == 0x5A && nr07_tick == 0x03,
          fmt("item=%d armed_before=%d checked=%d armed=%d config=%d "
              "RAM[9000]=0x%02X (want 0x5A) NR07=%u (want 3)",
              item ? 1 : 0, armed_before ? 1 : 0,
              (item && item->isChecked()) ? 1 : 0, armed_after_tick ? 1 : 0,
              fx.emu.config().magic_breakpoint ? 1 : 0, ram_tick, nr07_tick));

    // MBP-02 — untick it: the hook must actually go away.
    if (item) { item->trigger(); QApplication::processEvents(); }
    const bool armed_after_untick = ed_ff_pauses(fx.emu);
    const uint8_t ram_untick = fx.emu.mmu().read(0x9000);
    const uint8_t nr07_untick = fx.emu.nextreg().read(0x07) & 0x03;
    check("MBP-02", "unticking Magic Breakpoint disarms it, again without a re-init",
          item != nullptr && !item->isChecked() && !armed_after_untick &&
              !fx.emu.config().magic_breakpoint &&
              ram_untick == 0x5A && nr07_untick == 0x03,
          fmt("checked=%d armed=%d config=%d RAM[9000]=0x%02X (want 0x5A) "
              "NR07=%u (want 3)",
              (item && item->isChecked()) ? 1 : 0, armed_after_untick ? 1 : 0,
              fx.emu.config().magic_breakpoint ? 1 : 0, ram_untick, nr07_untick));

    // MBP-03 — GH #278 WP6: the item shows whether the BOUND machine's magic
    // breakpoint is armed (CTL-14) — --magic-breakpoint arms it before the
    // window exists. The old read sat in create_menus(), which runs in the
    // constructor with no machine bound, so the item always opened UNCHECKED
    // over an armed machine (measured on the pre-WP6 tree). Re-read on every
    // bind: a cold boot binds a rebuilt machine.
    {
        Emulator emu;
        const bool built = build_next_emulator(emu);
        emu.set_magic_breakpoint(true);                  // as --magic-breakpoint does
        jnext::dbg::Debugger backend(emu);
        MainWindow win;
        win.set_debugger(&backend);
        win.set_emulator(&emu);
        QApplication::processEvents();
        QAction* it = item_named(menu_named(win.menuBar(), QStringLiteral("Debug")),
                                 QStringLiteral("Magic Breakpoint"));
        const bool armed_shows = it && it->isChecked();
        emu.set_magic_breakpoint(false);                 // the rebuilt machine's state
        win.set_emulator(&emu);                          // what a cold boot does
        const bool rebind_shows = it && !it->isChecked();
        if (win.debugger_manager())
            win.debugger_manager()->set_enabled(false, /*prompt_on_corrupt=*/false);
        check("MBP-03",
              "over a machine whose magic breakpoint is armed the item opens checked, "
              "and a bind of an unarmed machine unchecks it",
              built && armed_shows && rebind_shows,
              fmt("item=%d checked over armed=%d unchecked after rebind=%d", it != nullptr,
                  armed_shows, rebind_shows));
    }
}

// ── MWD: the main window's debugger is never quietly missing ─────────
//
// GH #278 WP2 review round 1. MainWindow builds its DebuggerManager in
// set_emulator(), over the backend set_debugger() supplied. A caller that
// forgot set_debugger() used to get a window with NO debugger — no Debug
// button, View > Debugger dead, the debugger keys unforwarded — and nothing
// said so (six suites' fixtures were in exactly that state). Now it is a
// wiring error, refused loudly before anything is bound.

static void test_main_window_debugger_wiring()
{
    set_group("MWD");

    Emulator emu;
    const bool ok = build_next_emulator(emu);
    jnext::dbg::Debugger backend(emu);
    MainWindow win;

    bool        threw = false;
    std::string what;
    try {
        win.set_emulator(&emu);                 // no set_debugger() first
    } catch (const std::logic_error& e) {
        threw = true;
        what  = e.what();
    }
    const bool refused_unbuilt = threw && win.debugger_manager() == nullptr &&
                                 what.find("set_debugger") != std::string::npos;

    win.set_debugger(&backend);                  // the control: wired, it builds
    win.set_emulator(&emu);
    const bool built = win.debugger_manager() != nullptr;
    if (built) win.debugger_manager()->set_enabled(false, /*prompt_on_corrupt=*/false);

    check("MWD-01", "set_emulator() with no debugger backend throws (naming "
          "set_debugger()) and builds no manager; after set_debugger() it builds one",
          ok && refused_unbuilt && built,
          fmt("threw=%d what='%s' manager after refusal=%d manager when wired=%d",
              threw, what.c_str(), refused_unbuilt, built));
}

// ── DWK-03: GH #417 - `--set debugger_keys.X=...` governs the run, not the file ─
//
// main.cpp hands the keymap it built (the saved bindings with the command line's
// entries over them) to MainWindow::set_session_debug_keys(). Both windows must
// answer to it, and jnext.conf's [debugger_keys] must still hold only what the
// FILE held after an unrelated save (the recent-files list). Oracle: the contract
// (man page: "never written to jnext.conf"); the keymap read back from the real
// DebuggerWindow and the real file, no VHDL.
static void test_session_debug_keys()
{
    set_group("DWK");
    const QByteArray prev = qgetenv("JNEXT_CONFIG_DIR");
    QTemporaryDir home;
    {
        QSettings raw(home.path() + QStringLiteral("/jnext.conf"), QSettings::IniFormat);
        raw.setValue("debugger_keys/step_over", "Ctrl+F12");
        raw.sync();
    }
    qputenv("JNEXT_CONFIG_DIR", home.path().toUtf8());

    bool answers = false, file_kept = false, built = false;
    std::string detail;
    {
        MainWindowFixture fx;
        built = fx.ok;
        if (fx.ok) {
            jnext::dbgkeys::Keymap km;
            jnext::dbgkeys::Combo c;
            std::string why;
            jnext::dbgkeys::parse_combo("Shift+F9", c, why);
            km.set(jnext::dbgkeys::Action::Run, c);
            fx.win.set_session_debug_keys(km);
            fx.win.debugger_manager()->set_enabled(true);   // creates the window with the manager's keymap
            DebuggerWindow* dw = fx.win.debugger_manager()->debugger_window_ptr();
            answers = dw && jnext::dbgkeys::render_combo(dw->keymap().combo(jnext::dbgkeys::Action::Run)) == "Shift+F9";
            fx.win.set_startup_load("/x/c.nex", "/x/c.nex");
            fx.win.startup_rzx_started("/x/c.nex");         // an unrelated save of jnext.conf
            QSettings after(home.path() + QStringLiteral("/jnext.conf"), QSettings::IniFormat);
            after.beginGroup("debugger_keys");
            const QStringList keys = after.childKeys();
            file_kept = keys == QStringList{QStringLiteral("step_over")}
                        && after.value("step_over").toString() == QLatin1String("Ctrl+F12");
            detail = keys.join(',').toStdString();
        }
    }
    check("DWK-03", "set_session_debug_keys() makes the debugger window answer the new combination, and an "
                    "unrelated save leaves [debugger_keys] holding only what the file held",
          built && answers && file_kept, detail);
    if (prev.isNull()) qunsetenv("JNEXT_CONFIG_DIR"); else qputenv("JNEXT_CONFIG_DIR", prev);
}

// ── MWSRC: GH #420 - the Source tab's search path, from the file to the panel ─
//
// MainWindow keeps the list IN EFFECT (the command line's, else the saved one;
// Preferences takes over) apart from app_config_, which is what jnext.conf holds. The
// manager gets it when it is created and whenever apply_startup_config() runs; a
// Locate File... Yes appends to the saved list only. Oracle: the contract (man page:
// the command line is never written to jnext.conf; Preferences > Paths edits the saved
// list), read back from the real manager, panel and file. No VHDL.
static void test_source_dirs_wiring()
{
    set_group("MWSRC");
    const QString sep{QLatin1Char(source_search::kListSeparator)};
    const QByteArray prev = qgetenv("JNEXT_CONFIG_DIR");
    QTemporaryDir home;
    const QString conf = home.path() + QStringLiteral("/jnext.conf");
    auto write_saved = [&](const QString& value) {
        QSettings raw(conf, QSettings::IniFormat);
        raw.clear();
        raw.setValue("paths/source_dirs", value);
        raw.sync();
    };
    auto saved_text = [&]() {
        QSettings f(conf, QSettings::IniFormat);
        return f.value("paths/source_dirs").toString();
    };
    qputenv("JNEXT_CONFIG_DIR", home.path().toUtf8());

    // MWSRC-01 - the manager and the panel get the list, in either order.
    {
        write_saved(QString());
        bool now = false, window = false, later = false;
        std::string detail;
        {
            MainWindowFixture fx;
            if (fx.ok) {
                AppConfigData cfg = fx.win.app_config().data();
                cfg.source_dirs = QStringList{QStringLiteral("/s/one"), QStringLiteral("/s/two")};
                fx.win.apply_startup_config(cfg);
                DebuggerManager* mgr = fx.win.debugger_manager();
                now = mgr->source_dirs() == cfg.source_dirs;
                mgr->set_enabled(true);
                SourcePanel* sp = mgr->debugger_window_ptr() ? mgr->debugger_window_ptr()->source_panel() : nullptr;
                window = sp && sp->search_dirs() == std::vector<std::string>({"/s/one", "/s/two"});
                detail += "now=" + std::to_string(now) + " window=" + std::to_string(window);
            }
        }
        {
            Emulator emu;
            if (build_next_emulator(emu)) {
                jnext::dbg::Debugger backend(emu);
                MainWindow win;
                AppConfigData cfg = win.app_config().data();
                cfg.source_dirs = QStringList{QStringLiteral("/s/late")};
                win.apply_startup_config(cfg);   // before the manager exists
                win.set_debugger(&backend);
                win.set_emulator(&emu);
                later = win.debugger_manager() && win.debugger_manager()->source_dirs() == cfg.source_dirs;
                if (win.debugger_manager()) win.debugger_manager()->set_enabled(false, false);
            }
        }
        check("MWSRC-01", "apply_startup_config() hands the search directories to the manager and the Source "
                          "tab, and a manager created after the call gets them too",
              now && window && later, detail + " later=" + std::to_string(later));
    }

    // MWSRC-02 / MWSRC-03 - a command-line list governs the run, not the file; a saved Locate adds to the file.
    {
        write_saved(QStringLiteral("/saved/one"));
        bool cli_in_force = false, file_kept = false, loaded = false;
        bool listed = false, once = false, still_cli = false;
        std::string detail;
        {
            MainWindowFixture fx;
            if (fx.ok) {
                loaded = fx.win.app_config().data().source_dirs == QStringList{QStringLiteral("/saved/one")};
                AppConfigData session = fx.win.app_config().data();
                session.source_dirs = QStringList{QStringLiteral("/cli/one")};
                fx.win.apply_startup_config(session);
                DebuggerManager* mgr = fx.win.debugger_manager();
                cli_in_force = mgr->source_dirs() == session.source_dirs;
                fx.win.set_startup_load("/x/c.nex", "/x/c.nex");
                fx.win.startup_rzx_started("/x/c.nex");         // an unrelated save of jnext.conf
                file_kept = saved_text() == QLatin1String("/saved/one");
                detail = "file=" + saved_text().toStdString();

                emit mgr->source_dir_save_requested(QStringLiteral("/located/dir"));
                emit mgr->source_dir_save_requested(QStringLiteral("/located/dir"));
                listed = saved_text() == QStringLiteral("/saved/one") + sep + QStringLiteral("/located/dir");
                once = fx.win.app_config().data().source_dirs.size() == 2;
                still_cli = mgr->source_dirs() == session.source_dirs;
                detail += " after=" + saved_text().toStdString();
            }
        }
        check("MWSRC-02", "a command-line search path governs the run and an unrelated save of jnext.conf "
                          "leaves paths/source_dirs as the file had it",
              loaded && cli_in_force && file_kept, detail);
        check("MWSRC-03", "a Yes to saving a located directory appends it to the saved list once, written to "
                          "jnext.conf, and the command-line list stays in force",
              listed && once && still_cli, detail);
    }

    // MWSRC-04 - Preferences > Paths edits the saved list and takes over from the command line.
    {
        write_saved(QStringLiteral("/saved/one") + sep + QStringLiteral("/saved/two"));
        QString shown, after_add, saved;
        bool took_over = false, found = false;
        std::string detail;
        QTemporaryDir picked;
        {
            MainWindowFixture fx;
            if (fx.ok) {
                AppConfigData session = fx.win.app_config().data();
                session.source_dirs = QStringList{QStringLiteral("/cli/one")};
                fx.win.apply_startup_config(session);
                DebuggerManager* mgr = fx.win.debugger_manager();
                QAction* prefs = nullptr;
                for (QAction* a : fx.win.findChildren<QAction*>())
                    if (a->text().remove(QLatin1Char('&')).startsWith(QStringLiteral("Preferences"))) prefs = a;
                QTimer::singleShot(0, &fx.win, [&]() {
                    auto* dlg = qobject_cast<PreferencesDialog*>(QApplication::activeModalWidget());
                    auto* edit = dlg ? dlg->findChild<QPlainTextEdit*>(QStringLiteral("sourceDirsEdit")) : nullptr;
                    if (!edit) { if (dlg) dlg->reject(); return; }
                    found = true;
                    shown = edit->toPlainText();
                    edit->setPlainText(QStringLiteral("/x/one\n\n  /y/two  \n/x/one"));
                    QDialogButtonBox* box = dlg->findChild<QDialogButtonBox*>();
                    box->button(QDialogButtonBox::Apply)->click();
                    took_over = mgr->source_dirs() == QStringList({QStringLiteral("/x/one"), QStringLiteral("/y/two")});
                    QTimer pick;
                    QObject::connect(&pick, &QTimer::timeout, [&]() {
                        auto* fd = qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
                        if (!fd) return;
                        fd->selectFile(picked.path());
                        static_cast<QDialog*>(fd)->accept();   // QFileDialog::accept() is protected
                    });
                    pick.start(1);
                    dlg->findChild<QPushButton*>(QStringLiteral("sourceDirsAddButton"))->click();
                    pick.stop();
                    after_add = edit->toPlainText();
                    dlg->reject();
                });
                QTimer::singleShot(4000, &fx.win, []() {
                    if (QWidget* w = QApplication::activeModalWidget()) w->close();
                });
                if (prefs) prefs->trigger();
                saved = saved_text();
                detail = "shown=" + shown.toStdString() + " after_add=" + after_add.toStdString() +
                         " saved=" + saved.toStdString();
            }
        }
        check("MWSRC-04", "Preferences > Paths shows the saved list one directory per line; Apply trims it, "
                          "drops blank lines and duplicates, saves it and takes over from the command-line "
                          "list; Add Directory... appends a line",
              found && shown == QStringLiteral("/saved/one\n/saved/two") && took_over &&
                  saved == QStringLiteral("/x/one") + sep + QStringLiteral("/y/two") &&
                  after_add == QStringLiteral("/x/one\n\n  /y/two  \n/x/one\n") + picked.path(),
              detail);
    }
    // MWSRC-05 - a directory holding the list separator is not saved (it would load back as two).
    {
        write_saved(QStringLiteral("/saved/one"));
        const QString bad = QStringLiteral("/data/a") + sep + QStringLiteral("b");
        QString warning;
        bool refused = false, session_kept = false, plain_saved = false;
        std::string detail;
        {
            MainWindowFixture fx;
            if (fx.ok) {
                DebuggerManager* mgr = fx.win.debugger_manager();
                QTimer dismiss;
                QObject::connect(&dismiss, &QTimer::timeout, [&]() {
                    auto* mb = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                    if (!mb) return;
                    warning = mb->text();
                    mb->button(QMessageBox::Ok)->click();
                });
                dismiss.start(1);
                mgr->on_source_dir_located(bad);
                emit mgr->source_dir_save_requested(bad);
                dismiss.stop();
                refused = saved_text() == QLatin1String("/saved/one") &&
                          fx.win.app_config().data().source_dirs == QStringList{QStringLiteral("/saved/one")};
                session_kept = mgr->source_dirs().contains(bad);
                emit mgr->source_dir_save_requested(QStringLiteral("/fine/dir"));
                plain_saved = saved_text() == QStringLiteral("/saved/one") + sep + QStringLiteral("/fine/dir");
                detail = "file=" + saved_text().toStdString() + " warning=" + warning.toStdString();
            }
        }
        check("MWSRC-05", "a Yes to saving a located directory that contains the list separator is refused "
                          "in a box and nothing is written, the directory stays searched for the session, "
                          "and an ordinary directory is still saved",
              refused && session_kept && plain_saved && warning.contains(bad), detail);
    }

    // MWSRC-06 - Preferences refuses the same directory and neither applies nor saves.
    {
        write_saved(QStringLiteral("/saved/one"));
        const QString bad = QStringLiteral("/data/a") + sep + QStringLiteral("b");
        QString warning;
        bool found = false, nothing_applied = false;
        std::string detail;
        {
            MainWindowFixture fx;
            if (fx.ok) {
                AppConfigData session = fx.win.app_config().data();
                session.source_dirs = QStringList{QStringLiteral("/cli/one")};
                fx.win.apply_startup_config(session);
                DebuggerManager* mgr = fx.win.debugger_manager();
                QAction* prefs = nullptr;
                for (QAction* a : fx.win.findChildren<QAction*>())
                    if (a->text().remove(QLatin1Char('&')).startsWith(QStringLiteral("Preferences"))) prefs = a;
                QTimer::singleShot(0, &fx.win, [&]() {
                    auto* dlg = qobject_cast<PreferencesDialog*>(QApplication::activeModalWidget());
                    auto* edit = dlg ? dlg->findChild<QPlainTextEdit*>(QStringLiteral("sourceDirsEdit")) : nullptr;
                    if (!edit) { if (dlg) dlg->reject(); return; }
                    found = true;
                    edit->setPlainText(QStringLiteral("/ok/dir\n") + bad);
                    QTimer dismiss;
                    QObject::connect(&dismiss, &QTimer::timeout, [&]() {
                        auto* mb = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                        if (!mb) return;
                        warning = mb->text();
                        mb->button(QMessageBox::Ok)->click();
                    });
                    dismiss.start(1);
                    dlg->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Apply)->click();
                    const bool apply_refused = !warning.isEmpty();
                    warning.clear();
                    dlg->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok)->click();   // OK too
                    dismiss.stop();
                    nothing_applied = apply_refused && !warning.isEmpty() && dlg->isVisible() &&
                                      mgr->source_dirs() == session.source_dirs;
                    dlg->reject();
                });
                QTimer::singleShot(4000, &fx.win, []() {
                    if (QWidget* w = QApplication::activeModalWidget()) w->close();
                });
                if (prefs) prefs->trigger();
                detail = "file=" + saved_text().toStdString() + " warning=" + warning.toStdString();
            }
        }
        check("MWSRC-06", "Preferences > Paths refuses a directory that contains the list separator in a "
                          "box: neither Apply nor OK pushes the list or writes jnext.conf, and OK leaves the dialog open",
              found && nothing_applied && saved_text() == QLatin1String("/saved/one") && warning.contains(bad),
              detail);
    }

    // GH #422 stage 2: the Source tab's colour scheme, from the file to the panel.
    auto scheme_of = [](DebuggerManager* mgr) -> SourceScheme {
        DebuggerWindow* dw = mgr ? mgr->debugger_window_ptr() : nullptr;
        SourcePanel* sp = dw ? dw->source_panel() : nullptr;
        auto* hl = sp ? sp->findChild<SourceHighlighter*>() : nullptr;
        return hl ? hl->scheme() : static_cast<SourceScheme>(255);
    };
    auto write_scheme = [&](const QString& word) {
        QSettings raw(conf, QSettings::IniFormat);
        raw.clear();
        raw.setValue("source/colour_scheme", word);
        raw.sync();
    };
    auto saved_scheme = [&]() {
        QSettings f(conf, QSettings::IniFormat);
        return f.value("source/colour_scheme").toString();
    };

    // MWSRC-07 - the manager and the Source tab get the scheme, with the window before or after.
    {
        write_scheme(QString());
        bool manager = false, window_after = false, live = false, later = false;
        {
            MainWindowFixture fx;
            if (fx.ok) {
                AppConfigData cfg = fx.win.app_config().data();
                cfg.source_scheme = SourceScheme::Borland;
                fx.win.apply_startup_config(cfg);
                DebuggerManager* mgr = fx.win.debugger_manager();
                manager = mgr->source_scheme() == SourceScheme::Borland;
                mgr->set_enabled(true);   // the window is created after the call
                window_after = scheme_of(mgr) == SourceScheme::Borland;
                cfg.source_scheme = SourceScheme::Dark;
                fx.win.apply_startup_config(cfg);   // the window exists now
                live = scheme_of(mgr) == SourceScheme::Dark;
            }
        }
        {
            Emulator emu;
            if (build_next_emulator(emu)) {
                jnext::dbg::Debugger backend(emu);
                MainWindow win;
                AppConfigData cfg = win.app_config().data();
                cfg.source_scheme = SourceScheme::Light;
                win.apply_startup_config(cfg);   // before the manager exists
                win.set_debugger(&backend);
                win.set_emulator(&emu);
                later = win.debugger_manager() && win.debugger_manager()->source_scheme() == SourceScheme::Light;
                if (win.debugger_manager()) win.debugger_manager()->set_enabled(false, false);
            }
        }
        check("MWSRC-07", "apply_startup_config() hands the Source tab's colour scheme to the manager and to a "
                          "debugger window created after the call or already open, and to a manager created later",
              manager && window_after && live && later,
              "manager=" + std::to_string(manager) + " after=" + std::to_string(window_after) +
                  " live=" + std::to_string(live) + " later=" + std::to_string(later));
    }

    // MWSRC-08 - Preferences > Debugger: the combo lists the four schemes, shows the saved one, and OK applies and saves.
    {
        write_scheme(QStringLiteral("borland"));
        bool found = false, items_ok = false, shown_ok = false, applied = false;
        QString saved;
        std::string detail;
        {
            MainWindowFixture fx;
            if (fx.ok) {
                DebuggerManager* mgr = fx.win.debugger_manager();
                mgr->set_enabled(true);
                QAction* prefs = nullptr;
                for (QAction* a : fx.win.findChildren<QAction*>())
                    if (a->text().remove(QLatin1Char('&')).startsWith(QStringLiteral("Preferences"))) prefs = a;
                QTimer::singleShot(0, &fx.win, [&]() {
                    auto* dlg = qobject_cast<PreferencesDialog*>(QApplication::activeModalWidget());
                    auto* combo = dlg ? dlg->findChild<QComboBox*>(QStringLiteral("sourceSchemeCombo")) : nullptr;
                    if (!combo) { if (dlg) dlg->reject(); return; }
                    found = true;
                    items_ok = combo->count() == 4;
                    for (int i = 0; i < 4 && items_ok; ++i) items_ok = combo->itemData(i).toInt() == i;
                    shown_ok = combo->currentData().toInt() == static_cast<int>(SourceScheme::Borland);
                    combo->setCurrentIndex(combo->findData(static_cast<int>(SourceScheme::Dark)));
                    dlg->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok)->click();
                });
                QTimer::singleShot(4000, &fx.win, []() {
                    if (QWidget* w = QApplication::activeModalWidget()) w->close();
                });
                if (prefs) prefs->trigger();
                saved = saved_scheme();
                DebuggerWindow* dw = mgr->debugger_window_ptr();
                SourcePanel* sp = dw ? dw->source_panel() : nullptr;
                auto* hl = sp ? sp->findChild<SourceHighlighter*>() : nullptr;
                applied = hl && hl->scheme_in_force() == SourceScheme::Dark;
                detail = "saved=" + saved.toStdString();
            }
        }
        check("MWSRC-08", "Preferences > Debugger has a Source tab colours combo with Auto, Light, Dark and "
                          "Borland in that order showing the saved one; Dark + OK writes source/colour_scheme=dark "
                          "and the Source tab is Dark at once",
              found && items_ok && shown_ok && saved == QLatin1String("dark") && applied, detail);
    }

    // MWSRC-09 - a command-line scheme is for the run only.
    {
        write_scheme(QStringLiteral("light"));
        bool tab_borland = false, file_kept = false, combo_light = false, found = false;
        std::string detail;
        {
            MainWindowFixture fx;
            if (fx.ok) {
                AppConfigData session = fx.win.app_config().data();
                session.source_scheme = SourceScheme::Borland;   // as main.cpp builds it from --set source.colour_scheme=borland
                fx.win.apply_startup_config(session);
                DebuggerManager* mgr = fx.win.debugger_manager();
                mgr->set_enabled(true);
                tab_borland = scheme_of(mgr) == SourceScheme::Borland;
                fx.win.set_startup_load("/x/c.nex", "/x/c.nex");
                fx.win.startup_rzx_started("/x/c.nex");         // an unrelated save of jnext.conf
                file_kept = saved_scheme() == QLatin1String("light");
                QAction* prefs = nullptr;
                for (QAction* a : fx.win.findChildren<QAction*>())
                    if (a->text().remove(QLatin1Char('&')).startsWith(QStringLiteral("Preferences"))) prefs = a;
                QTimer::singleShot(0, &fx.win, [&]() {
                    auto* dlg = qobject_cast<PreferencesDialog*>(QApplication::activeModalWidget());
                    auto* combo = dlg ? dlg->findChild<QComboBox*>(QStringLiteral("sourceSchemeCombo")) : nullptr;
                    if (combo) {
                        found = true;
                        combo_light = combo->currentData().toInt() == static_cast<int>(SourceScheme::Light);
                    }
                    if (dlg) dlg->reject();
                });
                QTimer::singleShot(4000, &fx.win, []() {
                    if (QWidget* w = QApplication::activeModalWidget()) w->close();
                });
                if (prefs) prefs->trigger();
                detail = "file=" + saved_scheme().toStdString();
            }
        }
        check("MWSRC-09", "a command-line colour scheme governs the run: the Source tab is Borland, an unrelated "
                          "save leaves source/colour_scheme=light in jnext.conf, and Preferences shows Light",
              tab_borland && file_kept && found && combo_light, detail);
    }
    if (prev.isNull()) qunsetenv("JNEXT_CONFIG_DIR"); else qputenv("JNEXT_CONFIG_DIR", prev);
}

// ===========================================================================
// QCOV -- GH #388 (E23-25): Debug > Coverage. Enable Coverage toggles the
// backend's memory coverage and mirrors it (also for a window built over a
// backend that --coverage already switched on); Clear Coverage empties every
// map, recording goes on, and the panels refresh. Oracle: the owner's design
// (doc/design/SOURCE-LEVEL-DEBUGGING.md 11.1) and Debug > Trace's pattern.
// ===========================================================================
static QAction* coverage_item(DebuggerFixture& fx, const QString& text)
{
    QAction* sub = item_named(menu_named(fx.dbg->menuBar(), QStringLiteral("Debug")),
                              QStringLiteral("Coverage"));
    return item_named(sub ? sub->menu() : nullptr, text);
}

static void test_coverage_menu()
{
    set_group("QCOV");
    {
        DebuggerFixture on(/*coverage_on=*/true);
        DebuggerFixture off;
        if (!on.ok || !off.ok) {
            check("QCOV-01", "Debug > Coverage > Enable Coverage toggles and mirrors the backend",
                  false, "fixture failed");
            check("QCOV-07", "Debug > Coverage > Clear Coverage empties the maps and refreshes",
                  false, "fixture failed");
            return;
        }
        auto enable_of = [](DebuggerFixture& fx) { return coverage_item(fx, QStringLiteral("Enable Coverage")); };
        auto clear_of  = [](DebuggerFixture& fx) { return coverage_item(fx, QStringLiteral("Clear Coverage")); };
        QAction* en_on = enable_of(on);
        QAction* en_off = enable_of(off);
        // A window built over a recording backend shows it ticked; over a quiet one, not.
        const bool mirrored = en_on && en_on->isCheckable() && en_on->isChecked() &&
                              en_off && !en_off->isChecked() && on.backend->mem_coverage_enabled() &&
                              !off.backend->mem_coverage_enabled();
        if (en_off) { en_off->trigger(); QApplication::processEvents(); }
        const bool turned_on = off.backend->mem_coverage_enabled() && en_off->isChecked() &&
                               off.emu.debug_state().mem_coverage_sink() != nullptr;
        if (en_off) { en_off->trigger(); QApplication::processEvents(); }
        const bool turned_off = !off.backend->mem_coverage_enabled() && !en_off->isChecked() &&
                                off.emu.debug_state().mem_coverage_sink() == nullptr;
        if (en_on) { en_on->trigger(); QApplication::processEvents(); }
        const bool untick_started = !on.backend->mem_coverage_enabled() && !en_on->isChecked();
        check("QCOV-01",
              "Debug > Coverage > Enable Coverage is checkable and mirrors the backend, including a window "
              "built over a backend that was already recording (--coverage); ticking it switches the "
              "backend on and unticking it off",
              mirrored && turned_on && turned_off && untick_started,
              fmt("mirrored=%d on=%d off=%d untick=%d", mirrored, turned_on, turned_off, untick_started));

        // QCOV-07: Clear Coverage.
        DebuggerFixture cl;
        QAction* clear = cl.ok ? clear_of(cl) : nullptr;
        QAction* enable = cl.ok ? enable_of(cl) : nullptr;
        bool ok7 = false;
        std::string why7 = "fixture";
        if (clear && enable) {
            cl.backend->mem_coverage_enable(true);           // behind the window's back: unticked
            const bool unticked = !enable->isChecked();
            cl.emu.mmu().write(0x8000, 0x00);
            Z80Registers r = cl.emu.cpu().get_registers();
            r.PC = 0x8000; r.SP = 0xFF00; r.IFF1 = r.IFF2 = 0;
            cl.emu.cpu().set_registers(r);
            cl.emu.execute_single_instruction();
            const bool marked = !cl.backend->mem_coverage_spaces().empty();
            clear->trigger();
            QApplication::processEvents();
            ok7 = unticked && marked && cl.backend->mem_coverage_spaces().empty() &&
                  cl.backend->mem_coverage_enabled() && enable->isChecked();
            why7 = fmt("unticked=%d marked=%d spaces=%zu enabled=%d ticked_after=%d", unticked, marked,
                       cl.backend->mem_coverage_spaces().size(), cl.backend->mem_coverage_enabled(),
                       enable->isChecked());
            cl.emu.execute_single_instruction();             // recording goes on
            ok7 = ok7 && !cl.backend->mem_coverage_spaces().empty();
        }
        check("QCOV-07",
              "Debug > Coverage > Clear Coverage empties every map, recording goes on, and the panels refresh "
              "(the Enable item, unticked behind the window's back, shows the backend again)",
              ok7, why7);
    }
}

// ===========================================================================
// QLADDR-11 -- GH #360 (E23-22): Debug > Physical Addresses. A checkable item that
// switches every view to the physical style (the Disassembly's Mem column shows the
// SRAM address), writes debugger/physical_addresses at once, and a window built over
// that file starts checked. Oracle: Debug > Coverage's pattern (QCOV-01) and the
// owner's rule that a setting is reachable from the file (DWK-04).
// ===========================================================================
static void test_physical_menu()
{
    set_group("QLADDR");
    const QByteArray prev = qgetenv("JNEXT_CONFIG_DIR");
    QTemporaryDir home;
    qputenv("JNEXT_CONFIG_DIR", home.path().toUtf8());
    const QString conf = home.path() + QStringLiteral("/jnext.conf");
    const QString key = QStringLiteral("debugger/physical_addresses");
    auto file_value = [&]() { QSettings s(conf, QSettings::IniFormat); return s.value(key).toString(); };
    {
        bool item_ok = false, started_off = false, switched = false, wrote = false, again = false;
        std::string why = "fixture";
        {
            DebuggerFixture fx;
            QAction* act = fx.ok ? item_named(menu_named(fx.dbg->menuBar(), QStringLiteral("Debug")),
                                               QStringLiteral("Physical Addresses"))
                                 : nullptr;
            if (act) {
                item_ok = act->isCheckable();
                started_off = !act->isChecked() &&
                              fx.dbg->address_style() == jnext::dbg::AddressStyle::Friendly;
                // The panels repaint in the new style: the pixels of the Disassembly (Mem column), the
                // Memory panel (the row tags) and the MMU panel (Memory column) all change.
                auto look = [&]() {
                    QApplication::processEvents();
                    return std::array<QImage, 3>{fx.dbg->disasm_panel()->grab().toImage(),
                                                   fx.dbg->memory_panel()->grab().toImage(),
                                                   fx.dbg->findChild<MmuPanel*>()->grab().toImage()};
                };
                const auto before = look();
                act->trigger();
                const auto after = look();
                switched = act->isChecked() && fx.dbg->address_style() == jnext::dbg::AddressStyle::Physical &&
                           before[0] != after[0] && before[1] != after[1] && before[2] != after[2];
                wrote = file_value() == QLatin1String("true");
                why = fmt("item=%d off=%d switched=%d wrote='%s'", item_ok, started_off, switched,
                          file_value().toStdString().c_str());
            }
        }
        {
            DebuggerFixture again_fx;   // a new window over the same file
            QAction* act = again_fx.ok ? item_named(menu_named(again_fx.dbg->menuBar(), QStringLiteral("Debug")),
                                                    QStringLiteral("Physical Addresses"))
                                       : nullptr;
            again = act && act->isChecked() &&
                    again_fx.dbg->address_style() == jnext::dbg::AddressStyle::Physical;
        }
        check("QLADDR-11",
              "Debug > Physical Addresses is checkable and starts unchecked; checking it switches the window to the "
              "physical style and writes debugger/physical_addresses=true at once; a new window over the same file "
              "starts checked",
              item_ok && started_off && switched && wrote && again, why + fmt(" again=%d", again));
    }
    if (prev.isNull()) qunsetenv("JNEXT_CONFIG_DIR"); else qputenv("JNEXT_CONFIG_DIR", prev);
}

// QLADDR-16 -- GH #360: MainWindow hands the `--set debugger.attached` and
// `--set debugger.physical_addresses` overrides to the DebuggerManager, which
// gives them to the window it creates. Mutating the hand-off (MainWindow keeps
// the value and does not pass it on) leaves the window on the FILE's values.
static void test_set_override_handoff()
{
    set_group("QLADDR");
    const QByteArray prev = qgetenv("JNEXT_CONFIG_DIR");
    QTemporaryDir home;
    qputenv("JNEXT_CONFIG_DIR", home.path().toUtf8());
    {   // the file says the opposite of both overrides
        QSettings raw(home.path() + QStringLiteral("/jnext.conf"), QSettings::IniFormat);
        raw.setValue(QStringLiteral("debugger/attached"), true);
        raw.setValue(QStringLiteral("debugger/physical_addresses"), false);
        raw.sync();
    }
    bool ok = false, physical = false, detached = false;
    {
        MainWindowFixture fx;
        if (fx.ok) {
            fx.win.set_debugger_attach_override(false);
            fx.win.set_debugger_physical_override(true);
            fx.win.debugger_manager()->set_enabled(true);
            DebuggerWindow* w = fx.win.debugger_manager()->debugger_window_ptr();
            ok = w != nullptr;
            physical = w && w->address_style() == jnext::dbg::AddressStyle::Physical;
            detached = w && !w->attach_enabled();
        }
    }
    check("QLADDR-16",
          "MainWindow hands the --set debugger.physical_addresses and debugger.attached overrides to the "
          "debugger manager: the window it creates opens in the physical style and detached, whatever the "
          "file says",
          ok && physical && detached, fmt("ok=%d physical=%d detached=%d", ok, physical, detached));
    if (prev.isNull()) qunsetenv("JNEXT_CONFIG_DIR"); else qputenv("JNEXT_CONFIG_DIR", prev);
}

// ── STICKY: Preferences > User Interface > Sticky debugger window (the debugger follows the emulator) ──
//
// One setting, `[debugger] attached`, two controls: the debugger's Window > Attach to Emulator Window
// item and this box. No VHDL (host UI). Oracles: the owner's decision on the issue (a Preferences
// option "Sticky debugger window", default on, persisted, applied at once), the `debugger.attached`
// contract in the man page (a run's --set override is not the saved value), and
// compute_attached_placement (window_attach.h, pinned by window_attach_test WA-*) for where an
// attached window belongs. Persistence rows read the raw bytes of jnext.conf, since QSettings
// instances in one process share a cache and only the file shows what a restart reads.
static void test_sticky_debugger()
{
    set_group("STICKY");
    const QByteArray prev = qgetenv("JNEXT_CONFIG_DIR");
    std::vector<std::unique_ptr<QTemporaryDir>> homes;   // a new directory per scenario: no stale QSettings cache
    auto fresh = [&](const char* contents) {
        homes.push_back(std::make_unique<QTemporaryDir>());
        qputenv("JNEXT_CONFIG_DIR", homes.back()->path().toUtf8());
        if (contents) {
            std::ofstream f((homes.back()->path() + QStringLiteral("/jnext.conf")).toStdString());
            f << contents;
        }
    };
    auto raw = [&]() {
        std::ifstream f((homes.back()->path() + QStringLiteral("/jnext.conf")).toStdString());
        return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    };
    auto has = [&](const char* line) {
        const std::string t = "\n" + raw();
        return t.find(std::string("\n") + line + "\n") != std::string::npos;
    };
    auto attach_item = [](DebuggerWindow* dw) -> QAction* {
        if (!dw) return nullptr;
        for (QAction* a : dw->findChildren<QAction*>())
            if (a->text().remove(QLatin1Char('&')) == QLatin1String("Attach to Emulator Window")) return a;
        return nullptr;
    };

    // Open Preferences, let `act` touch the box, then OK or Cancel. Records what the box showed.
    struct Shown { bool found = false; bool checked = false; QString text; QString label; QString tab; };
    auto prefs = [](MainWindowFixture& fx, bool press_ok, const std::function<void(QCheckBox*)>& act) {
        Shown s;
        QAction* pa = nullptr;
        for (QAction* a : fx.win.findChildren<QAction*>())
            if (a->text().remove(QLatin1Char('&')).startsWith(QStringLiteral("Preferences"))) pa = a;
        QTimer::singleShot(0, &fx.win, [&]() {
            auto* dlg = qobject_cast<PreferencesDialog*>(QApplication::activeModalWidget());
            auto* box = dlg ? dlg->findChild<QCheckBox*>(QStringLiteral("stickyDebuggerCheck")) : nullptr;
            if (!box) { if (dlg) dlg->reject(); return; }
            s.found = true;
            s.checked = box->isChecked();
            s.text = box->text();
            // GH #595: the name is the form label on the left of the box.
            for (auto* form : dlg->findChildren<QFormLayout*>())
                if (form->parentWidget() && form->parentWidget()->isAncestorOf(box))
                    if (auto* l = qobject_cast<QLabel*>(form->labelForField(box))) s.label = l->text();
            if (auto* tabs = dlg->findChild<QTabWidget*>())
                for (int i = 0; i < tabs->count(); ++i)
                    if (tabs->widget(i)->isAncestorOf(box)) s.tab = tabs->tabText(i);
            if (act) act(box);
            if (press_ok) dlg->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok)->click();
            else dlg->reject();
        });
        QTimer::singleShot(4000, &fx.win, []() {
            if (QWidget* w = QApplication::activeModalWidget()) w->close();
        });
        if (pa) pa->trigger();
        return s;
    };

    // Does the debugger follow the emulator window? Park both small, record where the debugger is,
    // move the emulator window and report whether the debugger went to where an attached window belongs.
    struct Follow { bool pre = false; bool at_target = false; QPoint before, after, target; };
    auto follow = [](MainWindowFixture& fx, DebuggerWindow* dw) {
        Follow f;
        fx.win.show();
        fx.win.resize(300, 200);
        fx.win.move(10, 10);
        dw->resize(400, 300);
        QTest::qWait(400);
        f.before = dw->frameGeometry().topLeft();
        fx.win.move(30, 300);
        QTest::qWait(500);
        const QRect mf = fx.win.frameGeometry();
        const QRect av = fx.win.screen()->availableGeometry();
        const jnext::AttachDecision d = jnext::compute_attached_placement(
            jnext::AttachRect{mf.x(), mf.y(), mf.width(), mf.height()},
            dw->frameGeometry().width(), dw->frameGeometry().height(),
            jnext::AttachRect{av.x(), av.y(), av.width(), av.height()}, true, false, true);
        f.target = QPoint(d.placement.x, d.placement.y);
        f.after = dw->frameGeometry().topLeft();
        f.pre = d.placement.reposition && !jnext::move_landed(f.target.x(), f.target.y(), f.before.x(), f.before.y());
        f.at_target = jnext::move_landed(f.target.x(), f.target.y(), f.after.x(), f.after.y());
        return f;
    };
    auto fdetail = [](const Follow& f) {
        return fmt("pre=%d before=%d,%d after=%d,%d target=%d,%d", f.pre, f.before.x(), f.before.y(),
                   f.after.x(), f.after.y(), f.target.x(), f.target.y());
    };

    // STICKY-01 - a config with no [debugger] key: the box exists, labelled, and is ticked (default on).
    {
        fresh("[general]\nx=1\n");
        Shown s;
        {
            MainWindowFixture fx;
            if (fx.ok) s = prefs(fx, false, nullptr);
        }
        check("STICKY-01", "Preferences > User Interface has a \"Sticky debugger window\" check box on the User Interface tab, ticked when "
                           "jnext.conf has no [debugger] attached key",
              s.found && s.checked && s.text.isEmpty() && s.label == QLatin1String("Sticky debugger window:")
                  && s.tab == QLatin1String("User Interface"),
              fmt("found=%d checked=%d tab=%s", s.found, s.checked, s.tab.toStdString().c_str()));
    }

    // STICKY-02 - saved false, the debugger never opened: the box shows it, and opening Preferences builds no window.
    {
        fresh("[debugger]\nattached=false\n");
        Shown s;
        bool no_window = false;
        {
            MainWindowFixture fx;
            if (fx.ok) {
                s = prefs(fx, false, nullptr);
                no_window = fx.win.debugger_manager()->debugger_window_ptr() == nullptr;
            }
        }
        check("STICKY-02", "with attached=false saved and the debugger never opened, the box is unticked "
                           "and opening Preferences creates no debugger window",
              s.found && !s.checked && no_window, fmt("found=%d checked=%d no_window=%d", s.found, s.checked, no_window));
    }

    // STICKY-03 - untick + OK on an attached debugger: detached at once, menu unticked, file written, no more following.
    {
        fresh(nullptr);
        Follow f;
        bool enabled = true, menu = true, file = false, have = false;
        {
            MainWindowFixture fx;
            if (fx.ok) {
                fx.win.show();
                DebuggerManager* mgr = fx.win.debugger_manager();
                mgr->set_enabled(true);
                DebuggerWindow* dw = mgr->debugger_window_ptr();
                have = dw && attach_item(dw);
                if (have) {
                    prefs(fx, true, [](QCheckBox* b) { b->setChecked(false); });
                    enabled = dw->attach_enabled();
                    menu = attach_item(dw)->isChecked();
                    file = has("attached=false");
                    f = follow(fx, dw);
                }
            }
        }
        check("STICKY-03", "unticking the box and OK detaches an attached debugger at once: attach off, the "
                           "Attach menu item unticked, attached=false in jnext.conf, and the debugger stays put "
                           "when the emulator window moves",
              have && !enabled && !menu && file && f.pre && !f.at_target && f.after == f.before,
              fmt("have=%d enabled=%d menu=%d file=%d ", have, enabled, menu, file) + fdetail(f));
    }

    // STICKY-04 - tick + OK on a detached debugger: attached at once, menu ticked, file written, follows again.
    {
        fresh("[debugger]\nattached=false\n");
        Follow f;
        bool enabled = false, menu = false, file = false, have = false;
        {
            MainWindowFixture fx;
            if (fx.ok) {
                fx.win.show();
                DebuggerManager* mgr = fx.win.debugger_manager();
                mgr->set_enabled(true);
                DebuggerWindow* dw = mgr->debugger_window_ptr();
                have = dw && attach_item(dw) && !dw->attach_enabled();
                if (have) {
                    prefs(fx, true, [](QCheckBox* b) { b->setChecked(true); });
                    enabled = dw->attach_enabled();
                    menu = attach_item(dw)->isChecked();
                    file = has("attached=true");
                    f = follow(fx, dw);
                }
            }
        }
        check("STICKY-04", "ticking the box and OK on a detached debugger attaches it at once: attach on, the "
                           "menu item ticked, attached=true in jnext.conf, and it follows the emulator window",
              have && enabled && menu && file && f.pre && f.at_target,
              fmt("have=%d enabled=%d menu=%d file=%d ", have, enabled, menu, file) + fdetail(f));
    }

    // STICKY-05 - persists across a restart, debugger never opened for the write; both directions.
    {
        fresh("[debugger]\nattached=true\n");
        bool nowin1 = false, off_file = false, off_win = false, off_menu = false, off_box = false;
        bool on_file = false, on_win = false, on_box = false;
        {
            MainWindowFixture fx;
            if (fx.ok) {
                prefs(fx, true, [](QCheckBox* b) { b->setChecked(false); });
                nowin1 = fx.win.debugger_manager()->debugger_window_ptr() == nullptr;
                off_file = has("attached=false");
            }
        }
        {
            MainWindowFixture fx;
            if (fx.ok) {
                DebuggerManager* mgr = fx.win.debugger_manager();
                mgr->set_enabled(true);
                DebuggerWindow* dw = mgr->debugger_window_ptr();
                off_win = dw && !dw->attach_enabled();
                off_menu = attach_item(dw) && !attach_item(dw)->isChecked();
                const Shown s = prefs(fx, true, [](QCheckBox* b) { b->setChecked(true); });
                off_box = s.found && !s.checked;
            }
        }
        {
            MainWindowFixture fx;
            if (fx.ok) {
                on_file = has("attached=true");
                DebuggerManager* mgr = fx.win.debugger_manager();
                mgr->set_enabled(true);
                DebuggerWindow* dw = mgr->debugger_window_ptr();
                on_win = dw && dw->attach_enabled();
                const Shown s = prefs(fx, false, nullptr);
                on_box = s.found && s.checked;
            }
        }
        check("STICKY-05", "the box persists: unticked with the debugger never opened it writes attached=false "
                           "and builds no window; a fresh run opens detached with the box unticked; ticked again "
                           "it writes attached=true and the next run opens attached with the box ticked",
              nowin1 && off_file && off_win && off_menu && off_box && on_file && on_win && on_box,
              fmt("nowin=%d off: file=%d win=%d menu=%d box=%d on: file=%d win=%d box=%d", nowin1, off_file,
                  off_win, off_menu, off_box, on_file, on_win, on_box));
    }

    // STICKY-06 - a run's --set override survives an untouched dialog; the box shows the saved value.
    {
        fresh("[debugger]\nattached=true\n");
        bool have = false, shown_saved = false, cancel_kept = false, ok_kept = false, file_true = false, cancel_file = false, closed_file = false;
        {
            MainWindowFixture fx;
            if (fx.ok) {
                fx.win.set_debugger_attach_override(false);
                DebuggerManager* mgr = fx.win.debugger_manager();
                mgr->set_enabled(true);
                DebuggerWindow* dw = mgr->debugger_window_ptr();
                have = dw && !dw->attach_enabled();
                if (have) {
                    const Shown s1 = prefs(fx, false, nullptr);
                    shown_saved = s1.found && s1.checked;
                    cancel_kept = !dw->attach_enabled();
                    prefs(fx, true, nullptr);   // OK without touching the box
                    ok_kept = !dw->attach_enabled();
                    file_true = has("attached=true");
                    prefs(fx, false, [](QCheckBox* b) { b->setChecked(false); });   // changed, then Cancel
                    cancel_file = has("attached=true") && !dw->attach_enabled();
                    mgr->set_enabled(false, /*prompt_on_corrupt=*/false);   // closing saves the geometry
                    closed_file = has("attached=true");
                }
            }
        }
        check("STICKY-06", "a run-only attached override survives Preferences: the box shows the saved value "
                           "(ticked), OK without touching it keeps the window detached and the file at "
                           "attached=true, and a change followed by Cancel writes nothing; closing the window keeps the saved value",
              have && shown_saved && cancel_kept && ok_kept && file_true && cancel_file && closed_file,
              fmt("have=%d shown_saved=%d cancel_kept=%d ok_kept=%d file_true=%d cancel_file=%d closed_file=%d", have,
                  shown_saved, cancel_kept, ok_kept, file_true, cancel_file, closed_file));
    }

    // STICKY-07 - the menu item and the box are one setting.
    {
        fresh(nullptr);
        bool have = false, off_box = false, on_box = false;
        {
            MainWindowFixture fx;
            if (fx.ok) {
                DebuggerManager* mgr = fx.win.debugger_manager();
                mgr->set_enabled(true);
                DebuggerWindow* dw = mgr->debugger_window_ptr();
                QAction* item = attach_item(dw);
                have = item && item->isChecked();
                if (have) {
                    item->trigger();   // Window > Attach to Emulator Window off
                    const Shown s1 = prefs(fx, false, nullptr);
                    off_box = s1.found && !s1.checked;
                    item->trigger();   // and on again
                    const Shown s2 = prefs(fx, false, nullptr);
                    on_box = s2.found && s2.checked;
                }
            }
        }
        check("STICKY-07", "the Window > Attach to Emulator Window item and the Preferences box are one setting: "
                           "switched off from the menu the box opens unticked, back on it opens ticked",
              have && off_box && on_box, fmt("have=%d off_box=%d on_box=%d", have, off_box, on_box));
    }

    // STICKY-08 - a change made in the dialog before the debugger opens takes over a run's override, both ways.
    {
        bool d1 = false, d2 = false, have = false;
        for (int pass = 0; pass < 2; ++pass) {
            const bool saved = pass == 0;   // pass 0: saved on, override on, untick; pass 1: saved off, override off, tick
            fresh(saved ? "[debugger]\nattached=true\n" : "[debugger]\nattached=false\n");
            MainWindowFixture fx;
            if (!fx.ok) continue;
            fx.win.set_debugger_attach_override(saved);
            prefs(fx, true, [saved](QCheckBox* b) { b->setChecked(!saved); });
            fx.win.debugger_manager()->set_enabled(true);
            DebuggerWindow* dw = fx.win.debugger_manager()->debugger_window_ptr();
            have = dw != nullptr;
            (pass == 0 ? d1 : d2) = dw && dw->attach_enabled() == !saved;
        }
        check("STICKY-08", "a changed box with no debugger window yet takes over the run's attached override: "
                           "unticked it opens detached, ticked it opens attached, even when the override equalled "
                           "the saved value",
              have && d1 && d2, fmt("have=%d untick_took_over=%d tick_took_over=%d", have, d1, d2));
    }

    if (prev.isNull()) qunsetenv("JNEXT_CONFIG_DIR"); else qputenv("JNEXT_CONFIG_DIR", prev);
}

// ── DRL: GH #374 - File > Reload Last File in the debugger window ─────────────
//
// The emulator window's File > Reload Last File (GH #406) is reachable from the debugger window: its
// own QAction, same host chord, forwarding to the emulator window's action and mirroring its enabled
// state. Oracles: the issue ("File > Reload program"), GH #406's contract for the same command (RFM-19..21
// in recent_files_menu_test), the host Alt rule and GH #124's ambiguity rule. No VHDL (host UI). The key
// rows go through QTest's real platform key path; an inactive window is a loud FAIL, never a skip.
static void test_reload_last_from_debugger()
{
    set_group("DRL");
    namespace fs = std::filesystem;
    const QByteArray prev = qgetenv("JNEXT_CONFIG_DIR");
    QTemporaryDir home, files;
    qputenv("JNEXT_CONFIG_DIR", home.path().toUtf8());
    auto touch = [&](const char* name) {
        const std::string p = (fs::path(files.path().toStdString()) / name).string();
        std::ofstream(p, std::ios::binary) << "x";
        return p;
    };
    const std::string a = touch("a.tap"), b = touch("b.tap");

    {
        MainWindowFixture fx;
        std::string handed;
        int handed_n = 0;
        DebuggerWindow* dbg = nullptr;
        QAction* host = nullptr;
        if (fx.ok) {
            fx.win.set_load_file_callback([&](const std::string& p, bool) { handed = p; ++handed_n; });
            fx.win.debugger_manager()->set_enabled(true);
            dbg = fx.win.debugger_manager()->debugger_window_ptr();
            host = fx.win.reload_last_action();
        }
        auto load = [&](const std::string& p) {
            fx.win.handle_load_path(QString::fromStdString(p));
            fx.win.load_finished(p, true);
        };
        const bool built = fx.ok && dbg && host && dbg->reload_action();
        auto fail_all = [&](const char* id) { check(id, "DRL fixture", false, "fixture failed"); };
        if (!built) {
            for (const char* id : {"DRL-01", "DRL-02", "DRL-03", "DRL-04", "DRL-05", "DRL-06"}) fail_all(id);
        } else {
            QAction* ra = dbg->reload_action();
            // DRL-01
            {
                QMenuBar* bar = dbg->menuBar();
                const auto acts = bar->actions();
                QMenu* fm = (!acts.isEmpty() && acts.first()->menu()) ? acts.first()->menu() : nullptr;
                const bool first_file = !acts.isEmpty() && acts.first()->text() == QLatin1String("&File");
                QAction* item = item_named(fm, QStringLiteral("Reload Last File"));
                const QKeySequence want = host_shortcuts::sequence(host_shortcuts::Action::ReloadLast);
                bool no_l = true;
                for (const auto& m : accel::harvest_widget_mnemonics(dbg))
                    if (m.key == QLatin1String("Alt+L")) no_l = false;
                check("DRL-01", "the debugger menu bar starts with &File, holding Reload Last File on the host "
                                "chord (WindowShortcut); no widget mnemonic is L",
                      first_file && item == ra && ra->shortcuts() == QList<QKeySequence>{want} &&
                          ra->shortcutContext() == Qt::WindowShortcut && no_l,
                      ra->shortcut().toString().toStdString());
            }
            // DRL-02
            {
                const bool e0 = ra->isEnabled(), h0 = host->isEnabled();
                load(a);
                const bool e1 = ra->isEnabled(), h1 = host->isEnabled();
                QMenu* recent = fx.win.recent_menu();
                QAction* clear = nullptr;
                for (QAction* x : recent->actions())
                    if (visible(x->text()).startsWith(QLatin1String("Clear"))) clear = x;
                if (clear) clear->trigger();
                const bool e2 = ra->isEnabled(), h2 = host->isEnabled();
                check("DRL-02", "the item's enabled state follows the emulator window's action: off, on after a "
                                "load, off after Clear Recent Files",
                      clear && !e0 && !h0 && e1 && h1 && !e2 && !h2,
                      fmt("%d%d %d%d %d%d", e0, h0, e1, h1, e2, h2));
            }
            // DRL-03
            {
                load(a); load(b);
                handed_n = 0; handed.clear();
                ra->trigger();
                const bool once = handed_n == 1 && handed == b;
                fx.win.load_finished(b, true);
                const QStringList want{QString::fromStdString(b), QString::fromStdString(a)};
                check("DRL-03", "triggering it hands the newest recent file to the loader once; the list is {b, a}",
                      once && fx.win.app_config().data().recent_files == want,
                      handed + " n=" + std::to_string(handed_n));
            }
            // DRL-04
            {
                const std::string gone = touch("gone.tap");
                load(a); load(gone);
                fs::remove(gone);
                handed_n = 0;
                ra->trigger();
                check("DRL-04", "a vanished newest file: nothing is loaded, it is dropped, the status bar names it, "
                                "the item stays enabled (list {a, b})",
                      handed_n == 0 &&
                          fx.win.app_config().data().recent_files ==
                              QStringList{QString::fromStdString(a), QString::fromStdString(b)} &&
                          fx.win.statusBar()->currentMessage().contains("gone.tap") && ra->isEnabled(),
                      fmt("n=%d list=%s msg=%s en=%d", handed_n,
                          fx.win.app_config().data().recent_files.join('|').toStdString().c_str(),
                          fx.win.statusBar()->currentMessage().toStdString().c_str(), (int)ra->isEnabled()));
            }
            // DRL-05
            {
                load(a); load(b);
                handed_n = 0; handed.clear();
                dbg->show();
                dbg->activateWindow();
                QTest::qWait(150);
                const bool active = dbg->windowHandle() && QApplication::activeWindow() == dbg;
                if (active) {
                    QTest::keyClick(dbg->windowHandle(), Qt::Key_L, Qt::AltModifier);
                    QTest::qWait(100);
                }
                check("DRL-05", "Alt+L pressed in the debugger window (real key path) reloads the newest file once",
                      active && handed_n == 1 && handed == b,
                      active ? handed : "debugger window is not the active window");
            }
            // DRL-06
            {
                handed_n = 0; handed.clear();
                fx.win.show();
                fx.win.activateWindow();
                fx.win.raise();
                QTest::qWait(150);
                const bool active = fx.win.windowHandle() && QApplication::activeWindow() == &fx.win;
                if (active) {
                    QTest::keyClick(fx.win.windowHandle(), Qt::Key_L, Qt::AltModifier);
                    QTest::qWait(100);
                }
                check("DRL-06", "Alt+L in the emulator window, debugger open, loads exactly once (no ambiguity)",
                      active && handed_n == 1,
                      active ? std::to_string(handed_n) : "emulator window is not the active window");
            }
        }
    }
    // DRL-07: the usual order - a program is loaded BEFORE the debugger window first exists. The
    // host action is already enabled then, so the item must be enabled at creation, not only
    // after a later `changed` (that arrives only on a flip).
    {
        MainWindowFixture fx;
        std::string handed;
        int handed_n = 0;
        bool en = false, once = false;
        if (fx.ok) {
            fx.win.set_load_file_callback([&](const std::string& p, bool) { handed = p; ++handed_n; });
            for (const std::string& f : {a, b}) {
                fx.win.handle_load_path(QString::fromStdString(f));
                fx.win.load_finished(f, true);
            }
            handed_n = 0; handed.clear();
            fx.win.debugger_manager()->set_enabled(true);   // creates the window now
            DebuggerWindow* dbg = fx.win.debugger_manager()->debugger_window_ptr();
            if (dbg && dbg->reload_action()) {
                en = dbg->reload_action()->isEnabled();
                dbg->reload_action()->trigger();
                once = handed_n == 1 && handed == b;
            }
        }
        check("DRL-07", "a debugger window created AFTER a load has Reload Last File enabled at once, "
                        "and triggering it loads the newest file once",
              fx.ok && en && once, fmt("en=%d n=%d %s", (int)en, handed_n, handed.c_str()));
    }
    if (prev.isNull()) qunsetenv("JNEXT_CONFIG_DIR"); else qputenv("JNEXT_CONFIG_DIR", prev);
}


int main(int argc, char** argv)
{
    // Both windows own QWidgets, so a QApplication is required — but not a
    // display: force the offscreen QPA platform, the same idiom as the other
    // debugger suites.
    qputenv("QT_QPA_PLATFORM", "offscreen");

    // Isolate the config file: the debugger window restores and saves a
    // geometry, and the real ~/.jnext belongs to the user.
    QTemporaryDir cfg;
    if (!cfg.isValid()) {
        std::printf("  FAIL: could not create a temporary config directory\n");
        std::printf("Total:    0  Passed:    0  Failed:    1  Skipped:    0\n");
        return 1;
    }
    qputenv("JNEXT_CONFIG_DIR", cfg.path().toUtf8());

    QApplication app(argc, argv);

    test_breakpoints_menu();
    std::printf("  Group: BPM            — done\n");
    test_breakpoint_panel_refresh();
    std::printf("  Group: BPR            — done\n");
    test_disasm_data_breakpoints();
    std::printf("  Group: BPC            — done\n");
    test_observer_notifies();
    std::printf("  Group: BPO            — done\n");
    test_observer_lifetime();
    std::printf("  Group: BPX            — done\n");
    test_panel_io_breakpoints();
    std::printf("  Group: BPI            — done\n");
    test_breakpoint_enable();
    std::printf("  Group: BPEP           — done\n");
    test_breakpoint_owners();
    std::printf("  Group: BPOW           — done\n");
    test_debug_menu();
    std::printf("  Group: DBG            — done\n");
    test_run_guard();
    std::printf("  Group: F5R            — done\n");
    test_magic_breakpoint_menu();
    std::printf("  Group: MBP            — done\n");
    test_main_window_debugger_wiring();
    std::printf("  Group: MWD            — done\n");
    test_session_debug_keys();
    std::printf("  Group: DWK            - done\n");
    test_source_dirs_wiring();
    std::printf("  Group: MWSRC          - done\n");
    test_coverage_menu();
    std::printf("  Group: QCOV           - done\n");
    test_physical_menu();
    test_set_override_handoff();
    std::printf("  Group: QLADDR         - done\n");
    test_reload_last_from_debugger();
    std::printf("  Group: DRL            - done\n");
    test_sticky_debugger();
    std::printf("  Group: STICKY         - done\n");

    std::printf("\n=====================================\n");
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped:    0\n",
                g_total, g_pass, g_fail);

    std::printf("\nPer-group breakdown:\n");
    std::string last;
    int gp = 0, gf = 0;
    for (const auto& r : g_results) {
        if (r.group != last) {
            if (!last.empty())
                std::printf("  %-22s %d/%d\n", last.c_str(), gp, gp + gf);
            last = r.group;
            gp = gf = 0;
        }
        if (r.passed) ++gp; else ++gf;
    }
    if (!last.empty())
        std::printf("  %-22s %d/%d\n", last.c_str(), gp, gp + gf);

    return g_fail > 0 ? 1 : 0;
}
