// Debugger accelerator-collision suite (GitHub issue #124).
//
// No VHDL oracle: this is host UI wiring, not emulated hardware. The oracle is
// Qt's accelerator model plus what the running debugger actually did with it,
// measured rather than reasoned about.
//
// WHAT ISSUE #124 REPORTED, AND WHAT IS REALLY GOING ON
//
// Two menu-bar titles carried the same mnemonic: "&Watches" and "&Window",
// both Alt+W (debugger_window.cpp:564 and :573). The issue assumed one of them
// "silently never fires". Qt does something worse than that: QShortcutMap
// classifies two identical sequences as AMBIGUOUS and dispatches them
// ROUND-ROBIN, so Alt+W opened Watches on the 1st, 3rd, 5th... press and Window
// on the 2nd, 4th, 6th. Measured on the offscreen AND the xcb platform, four
// presses each, same result both times. So both menus fired, neither could be
// opened on purpose, and which one appeared depended on how many times Alt+W
// had been pressed since the window opened.
//
// Sweeping the rest of the debugger found the same defect four more times, all
// of them equally unguarded (the mnemonic that loses is listed second):
//
//   <menu bar>    Alt+W   "&Watches"                    / "&Window"
//   Debug         Alt+B   "Pause / &Break"              / "Step &Back"
//   Debug         Alt+F   "|< &Frame Back"              / "Run to End of &Frame"
//   Debug         Alt+T   "Step Ou&t"                   / "&Trace"
//   Breakpoints   Alt+W   "Add &Write Breakpoint..."    / "Add Read/&Write Breakpoint..."
//
// THE SCOPES QT ACTUALLY USES — which is what makes this checkable
//
//   * menu-bar titles and any QAbstractButton / buddy-QLabel mnemonic share ONE
//     window-wide Alt namespace (Qt::WindowShortcut context);
//   * the items inside one QMenu popup share a namespace of their own, live
//     only while that popup is open, and so may legitimately reuse a letter
//     another menu uses;
//   * QKeySequence shortcuts (F5, Shift+F7, ...) are a third, window-wide
//     namespace.
//
// Groups:
//   DACC  walks the REAL DebuggerWindow's accelerators and asserts uniqueness in
//         each of those namespaces. This is the guard the defect class never had
//         — Alt+W was one instance of it, and nothing would have caught the next.
//   AK    presses the keys, through the real platform key path, and asserts the
//         menu that opens is the one asked for and the SAME one every time.
//
// Discriminative — each row was mutation-tested against the product, one
// mutation at a time:
//   DACC-01  "&Window" put back on Alt+W  -> fails, naming both claimants
//   DACC-02  each of the four in-menu collisions put back, separately -> fails
//   DACC-03  a second action given F2                                 -> fails
//            ... and an action given a colliding ALTERNATE sequence via
//            setShortcuts({F3, F5}) -> fails too. That second mutation is the
//            reason the harvest reads shortcuts() rather than shortcut(): run
//            against the singular harvest it PASSES, silently, because F3 is
//            still the primary. Both directions were run.
//   DACC-04  a bottom-bar QPushButton given "&Map"                    -> fails
//   DACC-05  one extra menu item added                                -> fails
//   AK-02  "&Window" put back on Alt+W -> fails with the round-robin in the
//          detail: "four presses opened: Watches, Window, Watches, Window"
//   AK-03  same mutation -> Alt+N opens "<none>"
//   AK-01  Alt+W handed to Window and Alt+A to Watches (a collision-FREE
//          swap, so DACC-01 stays green) -> fails
// Note AK-01 is not a #124 regression row: the broken code opened Watches on
// an odd press too. It is recorded as one rather than quietly counted, and
// earns its place by pinning WHICH of the two menus keeps W — the mutation
// above is a change DACC-01 alone would wave through.
//
// Debugger-scoped: src/gui/main_window.cpp has its own menu bar in its own
// window. Nothing here reads or constrains that file — GH #217 gave it a guard
// of its own (test/gui/main_window_accel_test.cpp), which shares this suite's
// harvest via test/menu_accel.h but keeps its own rows and its own pinned
// shape.
//
// Run: ./build/test/debugger_accel_test

#include "core/emulator.h"
#include "core/emulator_config.h"
#include "debugger/debugger_manager.h"
#include "debugger/debugger_window.h"

#include "menu_accel.h"

#include <QAbstractButton>
#include <QApplication>
#include <QEventLoop>
#include <QKeySequence>
#include <QLabel>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <cstdarg>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "../row_id.h"

// ── Test infrastructure (mirrors the other subsystem suites) ──────────

namespace {

int g_pass  = 0;
int g_fail  = 0;
int g_total = 0;

struct Result {
    std::string group;
    std::string id;
    std::string desc;
    bool        passed;
    std::string detail;
};

std::vector<Result> g_results;
std::string         g_group;

void set_group(const char* name) { g_group = name; }

void check(const char* id, const char* desc, bool cond,
           const std::string& detail = {}) {
    report_row_id(id);
    ++g_total;
    g_results.push_back(Result{g_group, id, desc, cond, detail});
    if (cond) {
        ++g_pass;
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

void settle(int ms = 60) {
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

// ── Accelerator harvesting ────────────────────────────────────────────
//
// The walk itself lives in test/menu_accel.h, shared with the main window's
// guard (GH #217) so the two cannot drift. Everything below — the rows, the
// scopes they check, the pinned shape — stays this suite's own.

using accel::Accel;
using accel::collisions;
using accel::except_scope;
using accel::harvest_menu;
using accel::mnemonic_of;
using accel::only_scope;
using accel::visible;

const QString kMenuBar = accel::menu_bar_scope();

// ── Fixture: a headless Next emulator + the real debugger window ──────

bool build_next_emulator(Emulator& emu) {
    EmulatorConfig cfg;
    cfg.type = MachineType::ZXN_ISSUE2;
    cfg.rewind_buffer_frames = 0;
    return emu.init(cfg);
}

struct Fixture {
    Emulator         emu;
    // GH #278 WP2 — the loop owner's backend (QtApp::debugger()), built
    // after init() and declared before the window, so it outlives the manager.
    std::unique_ptr<jnext::dbg::Debugger> backend;
    QMainWindow      win;
    DebuggerManager* mgr = nullptr;
    DebuggerWindow*  dbg = nullptr;
    bool             ok  = false;

    Fixture() {
        if (!build_next_emulator(emu)) return;
        backend = std::make_unique<jnext::dbg::Debugger>(emu);
        mgr = new DebuggerManager(&win, *backend, &win);   // parented → auto-freed
        mgr->set_enabled(true);                        // creates + shows the window
        dbg = mgr->debugger_window_ptr();
        ok  = (dbg != nullptr);
        if (ok) {
            dbg->show();
            dbg->activateWindow();
        }
        settle(150);
    }
    ~Fixture() {
        if (mgr) mgr->set_enabled(false, /*prompt_on_corrupt=*/false);
    }
};

/// Press Alt+<key> on the debugger window through the real platform key path
/// (the one QShortcutMap listens on — a plain sendEvent() would bypass it and
/// prove nothing), report which menu-bar entry Qt made active, then dismiss
/// whatever opened so the next press starts from a closed menu bar.
QString alt_press(QWindow* wh, QMenuBar* bar, Qt::Key key) {
    QTest::keyClick(wh, key, Qt::AltModifier);
    settle(120);
    QAction* a = bar->activeAction();
    const QString opened = a ? visible(a->text()) : QStringLiteral("<none>");
    QTest::keyClick(wh, Qt::Key_Escape, Qt::NoModifier);
    settle(60);
    QTest::keyClick(wh, Qt::Key_Escape, Qt::NoModifier);
    settle(60);
    return opened;
}

} // namespace

// ── DACC: no two accelerators share a namespace ───────────────────────

static void test_accelerators(Fixture& fx)
{
    set_group("DACC");

    if (!fx.ok) {
        check("DACC-01", "the menu bar's own mnemonics are unique", false, "fixture failed");
        check("DACC-02", "no menu reuses a mnemonic among its own items", false, "fixture failed");
        check("DACC-03", "no two actions share a key-sequence shortcut", false, "fixture failed");
        check("DACC-04", "no widget mnemonic collides in the window-wide Alt namespace", false, "fixture failed");
        check("DACC-05", "the walk covers the whole menu tree", false, "fixture failed");
        return;
    }

    QMenuBar* bar = fx.dbg->menuBar();

    std::vector<Accel> menu_accels;
    std::set<QString>  popup_scopes;
    accel::harvest_menu_bar(bar, menu_accels, popup_scopes);

    // DACC-01 — THE issue-#124 row. Alt+W was on both "&Watches" and "&Window",
    // and Qt answered by alternating between them.
    {
        const std::vector<Accel> top = only_scope(menu_accels, kMenuBar);
        const std::string dups = collisions(top);
        check("DACC-01", "the menu bar's own mnemonics are unique",
              dups.empty(),
              dups.empty() ? fmt("%zu top-level mnemonics, all distinct", top.size()) : dups);
    }

    // DACC-02 — the same rule one level down. A popup's items share a namespace
    // while the popup is open, so a repeat there is the identical defect: the
    // sweep found it three more times in Debug and once in Breakpoints.
    {
        const std::vector<Accel> items = except_scope(menu_accels, kMenuBar);
        const std::string dups = collisions(items);
        check("DACC-02", "no menu reuses a mnemonic among its own items",
              dups.empty(),
              dups.empty() ? fmt("%zu item mnemonics across %zu popups, all distinct",
                                 items.size(), popup_scopes.size())
                           : dups);
    }

    // The third namespace: F-keys and friends. Harvested via shortcuts()
    // (PLURAL), not shortcut(): the singular form returns only an action's
    // PRIMARY sequence, so an action given alternates through setShortcuts()
    // would carry a colliding sequence this suite never looked at. All nine
    // call sites in debugger_window.cpp use the singular setShortcut() today,
    // so the two harvests agree — but a guard with a blind spot is worse than
    // ordinary code with one, because everything else is relying on it to be
    // the thing that catches the NEXT Alt+W.
    const std::vector<Accel> key_accels = accel::harvest_shortcuts(fx.dbg);

    // DACC-03 — clean today, and it is the check being absent, not the collision
    // being present, that this suite exists to fix.
    {
        const std::string dups = collisions(key_accels);
        check("DACC-03", "no two actions share a key-sequence shortcut",
              dups.empty(),
              dups.empty() ? fmt("%zu shortcuts, all distinct", key_accels.size())
                           : dups);
    }

    // DACC-04 — the cross-mechanism row, and the reason it is separate from
    // DACC-01: a QPushButton labelled "&Watch" or a buddy QLabel takes Alt+W out
    // of the SAME window-wide namespace as the menu bar, from a completely
    // different call site. Nothing today carries one; this is the row that
    // notices when something does.
    {
        const std::vector<Accel> widgets = accel::harvest_widget_mnemonics(fx.dbg);
        const std::vector<Accel> top     = only_scope(menu_accels, kMenuBar);
        const std::string bad = accel::widget_alt_conflicts(widgets, top);

        check("DACC-04", "no widget mnemonic collides in the window-wide Alt namespace",
              bad.empty(),
              bad.empty() ? fmt("%zu widget mnemonics vs %zu menu-bar mnemonics",
                                widgets.size(), top.size())
                          : bad);
    }

    // DACC-05 — the denominator. Every row above passes trivially against an
    // empty harvest, so the shape of the walk is pinned: five menus, eight
    // popups (Debug + its Trace and Rewind submenus, Map + Load MAP File,
    // Breakpoints, Watches, Window), thirty-one mnemonics, eleven shortcuts.
    // (Thirty mnemonics until GH #215 added "Add &Execute Breakpoint...",
    // whose E is free in the Breakpoints popup — DACC-02 is what proves
    // that. Nine shortcuts until GH #21 gave the disassembly panel Ctrl+C
    // and Ctrl+A: those two are Qt::WidgetShortcut actions on the panel
    // rather than menu-bar entries; harvest_shortcuts() scopes them by their
    // widget (GH #423), and still reports a window-wide action, or one on an ancestor
    // or descendant widget, that later took Ctrl+C, so DACC-03 would say so.) Adding
    // or removing a menu entry means updating these numbers, and that edit is
    // the point — it is the claim about how much of the menu tree is checked.
    // It counts the SAME vector DACC-03 checks, not a second walk that could
    // drift from it: the denominator has to describe the harvest it vouches
    // for, or it vouches for nothing.
    {
        const size_t top = only_scope(menu_accels, kMenuBar).size();
        const size_t shortcuts = key_accels.size();

        // GH #26 WP5: + the &Script menu (one menu, one popup, its title and
        // three items' mnemonics) and the eight Alt+1..Alt+8 script host-key
        // actions (window-wide shortcuts, not menu items).
        // GH #26 WP6: + the recorder's three &Script items (Re&cord Script...,
        // Capture &Screen, S&top Recording) — three more mnemonics.
        // GH #390: + the Load MAP File popup's s&jasmplus item: one more
        // mnemonic, J (Z and S are taken in that popup), no new popup.
        // GH #337: + the Debug > Source popup (one popup, its "Sourc&e" title
        // and seven item mnemonics = 8 more) and Ctrl+F6/F7/F8 (Back and
        // Reverse Continue ship unbound).
        // GH #388: + the Debug > Coverage popup (one popup, its "Co&verage"
        // title and the two items' mnemonics, &Enable Coverage and &Clear
        // Coverage = 3 more mnemonics); no new shortcut (bound to no key). The Source tab's Ctrl+C and Ctrl+A (GH #423): 22 -> 24.
        // GH #360: + the Debug menu's "Physical &Addresses" toggle: one more mnemonic (A, free in
        // the Debug popup), no new popup, no shortcut: 50 -> 51.
        // GH #387: + the Map menu's &Open Annotations..., &Save Annotations and Save Annotations &As... (O, S and A
        // are free in that popup): three more mnemonics, no new popup, no shortcut: 51 -> 54.
        // GH #389 stage C: + the Map menu's &Import and &Export submenus (two popups; their own two
        // mnemonics in the Map popup and two items each, &skoolkit Control Files... and &Ghidra Symbols...):
        // 11 -> 13 popups, 54 -> 60 mnemonics, no shortcut.
        // GH #480: + Debug > Source's Open Source &File... (F, free in that popup): 60 -> 61.
        // GH #376: + the Breakpoints menu's &Save as Script... and &Load from Script... (S and L, free in that popup):
        // two more mnemonics, no new popup, no shortcut: 61 -> 63.
        // GH #374: + the &File menu (one popup, its title's mnemonic; Reload Last File has none) and its Alt+L: 6 -> 7 menus, 13 -> 14 popups, 63 -> 64 mnemonics, 24 -> 25 shortcuts.
        // GH #366: + the &Go menu (one menu, one popup; its own mnemonic and &Symbols) and the F12 / Alt+Left /
        // Alt+Right shortcuts of Follow, Back and Forward: 7 -> 8 menus, 14 -> 15 popups, 64 -> 66 mnemonics,
        // 25 -> 28 shortcuts (recounted from the harvest; an authorized tally pin).
        // GH #372: + Debug > Run to Next &Interrupt (I, free in the Debug popup): one more mnemonic,
        // no new popup, no shortcut (unbound by default): 66 -> 67 (an authorized tally pin).
        // GH #377: + Window > &Panels (one popup, its mnemonic; its items are the docks' view actions, titled
        // without one) and &Reset Layout: 15 -> 16 popups, 67 -> 69 mnemonics (recounted from the harvest).
        // GH #517: + Debug > Re&mote Target... (M, free in the Debug popup): 69 -> 70, no new popup or shortcut
        // (an authorized tally pin).
        const bool as_expected = top == 8
                              && popup_scopes.size() == 16
                              && menu_accels.size() == 70
                              && shortcuts == 28;
        // Described as what it is — a comparison against pinned sizes — not as
        // "the walk covers the whole tree", which would claim a completeness
        // four size checks cannot establish (add one menu and delete another
        // and the counts still agree).
        check("DACC-05", "the harvest matches the pinned shape of the menu tree",
              as_expected,
              fmt("menus=%zu (want 8), popups=%zu (want 16), mnemonics=%zu (want 70), "
                  "shortcuts=%zu (want 28)",
                  top, popup_scopes.size(), menu_accels.size(), shortcuts));
    }
}

// ── AK: pressing the keys does what the labels promise ────────────────

static void test_keystrokes(Fixture& fx)
{
    set_group("AK");

    QWindow* wh = fx.ok ? fx.dbg->windowHandle() : nullptr;
    const bool active = fx.ok && wh != nullptr
                     && QApplication::activeWindow() == fx.dbg;
    if (!active) {
        // Loud, never a silent skip: without an active window the key path
        // under test is not reachable and these rows prove nothing.
        const std::string why = !fx.ok ? "fixture failed"
                              : !wh    ? "debugger window has no platform handle"
                                       : "debugger window is not the active window";
        check("AK-01", "the first Alt+W press opens the Watches menu", false, why);
        check("AK-02", "Alt+W opens Watches on every press", false, why);
        check("AK-03", "Alt+N opens the Window menu", false, why);
        return;
    }

    QMenuBar* bar = fx.dbg->menuBar();

    // Four presses of the same key, each from a closed menu bar.
    QStringList opened;
    for (int i = 0; i < 4; ++i)
        opened << alt_press(wh, bar, Qt::Key_W);

    // AK-01 — which of the two menus keeps W. NOT a regression row: the broken
    // code opened Watches on this press too. It pins the decision, so a later
    // change that quietly hands W to some other menu is a visible edit.
    check("AK-01", "the first Alt+W press opens the Watches menu",
          opened.value(0) == QStringLiteral("Watches"),
          fmt("first press opened \"%s\"", opened.value(0).toUtf8().constData()));

    // AK-02 — THE regression row. Under the duplicate, Qt's ambiguous-shortcut
    // dispatch alternated: Watches, Window, Watches, Window.
    //
    // Note what this asserts, because the obvious reading is wrong: it requires
    // Watches on ALL FOUR presses, which is the ASSIGNMENT on every press, not
    // mere self-consistency. A collision-free swap that handed W to Window
    // would report "Window, Window, Window, Window" — perfectly consistent —
    // and this row would still fail, correctly. The description says exactly
    // that, so a reader trusting the sentence is not misled.
    {
        bool all_watches = true;
        for (const QString& m : opened)
            if (m != QStringLiteral("Watches")) all_watches = false;
        check("AK-02", "Alt+W opens Watches on every press",
              all_watches,
              fmt("four presses opened: %s", opened.join(QStringLiteral(", "))
                                                   .toUtf8().constData()));
    }

    // AK-03 — the Window menu now has an accelerator that works. Under the
    // duplicate Alt+N was bound to nothing at all, and Window could only be
    // reached by an even-numbered Alt+W press.
    {
        const QString got = alt_press(wh, bar, Qt::Key_N);
        check("AK-03", "Alt+N opens the Window menu",
              got == QStringLiteral("Window"),
              fmt("opened \"%s\"", got.toUtf8().constData()));
    }
}

int main(int argc, char** argv)
{
    // The debugger window owns QWidgets, so a QApplication is required — but
    // not a display: force the offscreen QPA platform, the same idiom as the
    // other debugger suites. The offscreen plugin still runs the real
    // QShortcutMap, which is what the AK rows exercise.
    qputenv("QT_QPA_PLATFORM", "offscreen");

    // Isolate the config file: the window restores a saved geometry, and the
    // real ~/.jnext/jnext.conf belongs to the user.
    QTemporaryDir cfg;
    if (!cfg.isValid()) {
        std::printf("  FAIL: could not create a temporary config directory\n");
        std::printf("Total:    0  Passed:    0  Failed:    1  Skipped:    0\n");
        return 1;
    }
    qputenv("JNEXT_CONFIG_DIR", cfg.path().toUtf8());

    QApplication app(argc, argv);

    Fixture fx;
    test_accelerators(fx);
    std::printf("  Group: DACC           — done\n");
    test_keystrokes(fx);
    std::printf("  Group: AK             — done\n");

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
