// File > Recent Files wiring test (GitHub issue #406).
//
// No VHDL oracle: host UI behaviour. The oracle is the issue's request -- a
// "Recent Files" menu (SimCoupe's) so a rebuilt program is one click away and
// the Load dialog opens on the file last loaded -- and the plan's rules: a
// SUCCESSFUL load the user asked for, or a startup --load, is recorded (a
// failed one and Quick Load are not), most recent first, ten at most, persisted in jnext.conf, a
// vanished file is dropped with a message, Preferences leaves the list alone.
//
// Drives a real offscreen MainWindow: handle_load_path() + load_finished() (the
// frontend's report) and handle_tape_path(), and triggers the real menu
// actions. The load callback stands in for the cold boot.
//
// The Load Program and Open Tape pickers are opened for real (RFM-31/32) and
// shown to select the seeded file. NOT covered: the native macOS open panel (it
// is Cocoa, not Qt's own dialog), which Linux CI cannot open.
//
// Run: ./build/test/recent_files_menu_test

#include "core/emulator.h"
#include "core/emulator_config.h"
#include "debug/debugger.h"
#include "gui/app_config.h"
#include "gui/main_window.h"
#include "gui/preferences_dialog.h"

#include <QAbstractButton>
#include <QAction>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QKeyEvent>
#include <QKeySequence>
#include <QApplication>
#include <QMenu>
#include <QPushButton>
#include <QStatusBar>
#include <QString>
#include <QMessageBox>
#include <QStringList>
#include <QTimer>
#include <QEventLoop>
#include <QElapsedTimer>
#include <QStatusBar>
#include <QDialog>

#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include "../row_id.h"
#include "../test_portable.h"

namespace {

int g_pass = 0, g_fail = 0;

void check(const char* id, const char* desc, bool cond, const std::string& detail = {})
{
    report_row_id(id);
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("  FAIL %s: %s", id, desc);
        if (!detail.empty()) std::printf(" [%s]", detail.c_str());
        std::printf("\n");
    }
}

namespace fs = std::filesystem;
fs::path g_root;
int      g_cfg_n = 0;

std::string touch(const std::string& name, const std::string& body = "x")
{
    const fs::path p = g_root / name;
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << body;
    return p.string();
}

// A well-formed one-block TAP, so Tape > Open accepts it.
std::string good_tap(const std::string& name)
{
    const unsigned char b[] = {19, 0, 0, 3, 'T', 'E', 'S', 'T', ' ', ' ', ' ', ' ', ' ', ' ',
                               5, 0, 0, 0x80, 0, 0x80, 0};
    unsigned char x = 0;
    for (int i = 2; i < 20; ++i) x ^= b[i];
    std::string s(reinterpret_cast<const char*>(b), sizeof b);
    s[20] = static_cast<char>(x);
    return touch(name, s);
}

struct Fixture {
    Emulator emu;
    std::unique_ptr<jnext::dbg::Debugger> backend;
    std::unique_ptr<MainWindow> win;
    std::string handed;
    int         handed_n = 0;
    bool        ok = false;
    std::string cfgdir;

    // `keep_cfg`: reuse the previous fixture's config dir (a restart).
    explicit Fixture(bool keep_cfg = false, MachineType mt = MachineType::ZXN_ISSUE2)
    {
        if (!keep_cfg) {
            cfgdir = (g_root / ("cfg" + std::to_string(++g_cfg_n))).string();
            fs::create_directories(cfgdir);
            jtp::set_env("JNEXT_CONFIG_DIR", cfgdir.c_str());
        }
        EmulatorConfig cfg;
        cfg.type                 = mt;
        cfg.rewind_buffer_frames = 0;
        if (!emu.init(cfg)) return;
        backend = std::make_unique<jnext::dbg::Debugger>(emu);
        win = std::make_unique<MainWindow>();
        win->set_debugger(backend.get());
        win->set_emulator(&emu);
        win->set_load_file_callback([this](const std::string& p, bool) { handed = p; ++handed_n; });
        QApplication::processEvents();
        ok = true;
    }
    // A menu load that worked / failed, as the frontend reports it.
    void load(const std::string& path, bool good = true)
    {
        win->handle_load_path(QString::fromStdString(path));
        win->load_finished(path, good);
    }
    QStringList entries() const
    {
        QStringList out;
        for (QAction* a : win->recent_menu()->actions())
            if (!a->isSeparator()) out << a->text();
        return out;
    }
    QStringList list() const { return win->app_config().data().recent_files; }
};

// Dismisses the "Load Failed" box a refused tape raises.
struct DialogWatcher {
    int    seen = 0;
    QTimer timer;
    DialogWatcher() {
        QObject::connect(&timer, &QTimer::timeout, [this]() {
            if (auto* mb = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                ++seen;
                mb->done(QMessageBox::Ok);
            }
        });
        timer.start(1);
    }
};

// Opens the real picker behind the menu action `text` and reports what it was
// seeded with (the file it has selected, and its directory); then rejects it.
struct Picked { int seen = 0; std::string selected, dir; };
Picked open_picker(MainWindow& w, const char* text)
{
    Picked p;
    QAction* act = nullptr;
    for (QAction* a : w.findChildren<QAction*>())
        if (a->text() == QString::fromUtf8(text)) act = a;
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, [&]() {
        auto* fd = qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
        if (!fd || !fd->isVisible()) return;
        ++p.seen;
        p.selected = fd->selectedFiles().value(0).toStdString();
        p.dir = fd->directory().absolutePath().toStdString();
        static_cast<QDialog*>(fd)->reject();
    });
    timer.start(1);
    if (act) act->trigger();
    timer.stop();
    QApplication::processEvents();
    return p;
}

// ---- GH #616 helpers. A change is made with an explicit mtime and a different size, so no
// test sleeps to get a different stamp (RFM-50 alone waits, for the real timer).
int g_change_n = 0;
void change(const std::string& p)
{
    ++g_change_n;
    { std::ofstream f(p, std::ios::binary | std::ios::trunc); f << std::string(20 + g_change_n, 'y'); }
    std::error_code e;
    fs::last_write_time(p, fs::file_time_type::clock::now() + std::chrono::hours(g_change_n), e);
}
void enable(Fixture& f, bool on = true)
{
    AppConfigData c = f.win->app_config().data();
    c.reload_on_change = on;
    f.win->apply_startup_config(c, false);
}
void ticks(Fixture& f, int n)
{
    for (int i = 0; i < n; ++i) {
        const int before = f.handed_n;
        f.win->reload_on_change_tick();
        // The frontend reports a finished load; until it does, a pending File > Load holds the watch.
        if (f.handed_n != before) f.win->load_finished(f.handed, true);
    }
}
// Records `p` as the newest entry without loading it (a startup --load of a recording).
void record(Fixture& f, const std::string& p)
{
    f.win->set_startup_load(p, p);
    f.win->startup_rzx_started(p);
}
void spin_ms(int ms)
{
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

std::string fmt_n(int n) { return std::to_string(n); }
QString S(const std::string& s) { return QString::fromStdString(s); }
std::string str(const QStringList& l) { return l.join("|").toStdString(); }

}  // namespace

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    std::printf("File > Recent Files wiring (GH #406)\n\n");

    g_root = fs::temp_directory_path() / ("jnext-recent-menu-" + std::to_string(static_cast<long>(::getpid())));
    std::error_code ec;
    fs::remove_all(g_root, ec);
    fs::create_directories(g_root);

    const std::string a = good_tap("a.tap"), b = good_tap("b.tap");

    {
        Fixture f;
        check("RFM-01", "with nothing loaded the submenu is one disabled (empty) item and a disabled Clear",
              f.ok && f.win->recent_menu() && f.win->recent_menu()->title() == "Recent &Files" &&
                  f.entries().size() == 2 && f.entries()[0] == "(empty)" &&
                  !f.win->recent_menu()->actions()[0]->isEnabled() &&
                  !f.win->recent_menu()->actions().back()->isEnabled(),
              f.ok ? str(f.entries()) : "no fixture");
    }
    {
        Fixture f;
        f.load(a);
        const QList<QAction*> acts = f.win->recent_menu()->actions();
        check("RFM-02", "a successful menu load adds a numbered entry whose status tip is the full path",
              f.ok && f.entries().size() == 2 && f.entries()[0] == "&1 a.tap" &&
                  acts[0]->statusTip() == S(a) && f.list() == QStringList{S(a)},
              str(f.entries()));
        check("RFM-03", "the Clear item is enabled once there is an entry",
              acts.back()->isEnabled() && acts.back()->text() == "&Clear Recent Files");
    }
    {
        Fixture f;
        f.load(a, false);
        check("RFM-04", "a failed load is not recorded", f.ok && f.list().isEmpty(), str(f.list()));
    }
    {
        Fixture f;
        f.win->load_finished(a, true);   // --load: no handle_load_path() asked for it
        const bool plain = f.list().isEmpty();
        f.win->handle_load_path(S(a));   // a menu load is pending...
        f.win->load_finished(b, true);   // ...and a different file (--load) reports first
        check("RFM-05", "a load nobody registered with the window is not recorded, nor a pending menu load's neighbour",
              f.ok && plain && f.list().isEmpty(), str(f.list()));
    }
    {
        Fixture f;
        f.win->handle_load_path(S(a), true);   // Quick Load's call
        f.win->load_finished(a, true);
        check("RFM-06", "Quick Load (jns already probed) is not recorded", f.ok && f.list().isEmpty(),
              str(f.list()));
    }
    {
        Fixture f;
        f.load(a); f.load(b); f.load(a);
        check("RFM-07", "most recent first, a reloaded file moves to the top without a duplicate",
              f.ok && f.list() == QStringList({S(a), S(b)}) &&
                  f.entries()[0] == "&1 a.tap" && f.entries()[1] == "&2 b.tap", str(f.list()));
    }
    {
        Fixture f;
        for (int i = 0; i < 12; ++i) f.load(touch("n" + std::to_string(i) + ".tap"));
        const QStringList e = f.entries();   // 10 entries + separator skipped + Clear
        check("RFM-08", "ten entries at most, numbered 1..9 then 0, newest first",
              f.ok && f.list().size() == 10 && e.size() == 11 && e[0] == "&1 n11.tap" &&
                  e[8] == "&9 n3.tap" && e[9] == "1&0 n2.tap", str(e));
    }
    {
        Fixture f;
        const std::string amp = touch("x&y.tap");
        f.load(amp);
        check("RFM-09", "an '&' in a file name is a literal '&' in the entry, not a mnemonic",
              f.ok && f.entries()[0] == "&1 x&&y.tap", str(f.entries()));
    }
    {
        Fixture f;
        f.load(a);
        f.win->recent_menu()->actions().back()->trigger();
        check("RFM-10", "Clear Recent Files empties the list and the menu",
              f.ok && f.list().isEmpty() && f.entries()[0] == "(empty)" &&
                  !f.win->recent_menu()->actions().back()->isEnabled(), str(f.list()));
    }
    {
        Fixture f;
        f.load(a); f.load(b);
        f.handed_n = 0;
        f.win->recent_menu()->actions()[1]->trigger();   // "&2 a.tap"
        check("RFM-11", "choosing an entry loads that file through the Load route",
              f.ok && f.handed_n == 1 && f.handed == a, f.handed);
        f.win->load_finished(a, true);
        check("RFM-11b", "and the reloaded file moves to the top",
              f.list() == QStringList({S(a), S(b)}), str(f.list()));
    }
    {
        Fixture f;
        f.win->app_config().data().last_load_dir = S(g_root.string());
        f.load(a);
        check("RFM-12", "load_dialog_seed() is the file just loaded while it is still in the last load directory",
              f.ok && f.win->load_dialog_seed() == S(a), f.ok ? f.win->load_dialog_seed().toStdString() : "no fixture");
    }
    {
        Fixture f;
        const std::string gone = touch("gone.tap");
        f.load(gone); f.load(a);
        fs::remove(gone);
        f.handed_n = 0;
        f.win->recent_menu()->actions()[1]->trigger();   // "&2 gone.tap"
        check("RFM-13", "choosing a vanished file loads nothing, drops it, and says so in the status bar",
              f.ok && f.handed_n == 0 && f.list() == QStringList{S(a)} &&
                  f.win->statusBar()->currentMessage().contains("gone.tap"),
              str(f.list()) + " / " + f.win->statusBar()->currentMessage().toStdString());
    }
    {
        Fixture f;
        const std::string comma = touch("with,comma.tap");
        f.load(a); f.load(comma);
        Fixture g(true);   // same config dir: a restart
        check("RFM-14", "the list persists in jnext.conf and a new window shows it (comma in a name included)",
              g.ok && g.list() == QStringList({S(comma), S(a)}) && g.entries()[0] == "&1 with,comma.tap",
              str(g.list()));
    }
    {
        Fixture f;
        f.win->handle_tape_path(S(good_tap("t.tap")));
        const std::string bad = touch("bad.tap", "nope");
        DialogWatcher w;
        f.win->handle_tape_path(S(bad));   // refused: the "Load Failed" box, dismissed by w
        check("RFM-15", "Tape > Open Tape File records a tape that attached, not one that was refused",
              f.ok && f.list().size() == 1 && f.list()[0].endsWith("t.tap") && w.seen == 1, str(f.list()));
    }
    {
        Fixture f;
        f.load((g_root / "sub" / ".." / "a.tap").string());
        f.load(a);
        check("RFM-16", "two spellings of one path are one entry, holding the last spelling pushed",
              f.ok && f.list() == QStringList{S(a)}, str(f.list()));
    }
    {
        Fixture f;
        const std::string zip = std::string(JNEXT_ZIP_FIXTURE_DIR) + "/beeper.tap.zip";
        f.win->handle_load_path(S(zip));
        f.win->load_finished(f.handed, true);   // the extracted member, as the frontend reports it
        check("RFM-17", "a program loaded from inside a .zip is recorded as the archive, not its scratch copy",
              f.ok && f.list() == QStringList{S(fs::path(zip).lexically_normal().string())} &&
                  f.handed != zip, str(f.list()) + " / " + f.handed);
    }
    {
        Fixture f;
        f.win->app_config().data().last_load_dir = S(g_root.string());
        const std::string tmp = touch("vanish.tap");
        f.load(tmp);
        fs::remove(tmp);
        const QString gone_seed = f.ok ? f.win->load_dialog_seed() : QString();
        f.load(a);
        f.win->app_config().data().last_load_dir = S((g_root / "elsewhere").string());
        check("RFM-18", "the dialog seed falls back to the last load directory when the file is gone "
                        "or the user has since browsed elsewhere",
              f.ok && gone_seed == S(g_root.string()) &&
                  f.win->load_dialog_seed() == S((g_root / "elsewhere").string()),
              gone_seed.toStdString() + " / " + f.win->load_dialog_seed().toStdString());
    }
    {
        Fixture f;
        QAction* r = f.ok ? f.win->reload_last_action() : nullptr;
        const bool empty_off = r && !r->isEnabled();
        f.load(a);
        check("RFM-19", "File > Reload Last File carries Alt+L, disabled with an empty list, enabled after a load",
              r && r->text() == "Reload Last File" && r->shortcut() == QKeySequence("Alt+L") &&
                  empty_off && r->isEnabled(),
              r ? r->text().toStdString() : "no action");
    }
    {
        Fixture f;
        f.load(a); f.load(b);
        f.handed_n = 0; f.handed.clear();
        f.win->reload_last_action()->trigger();
        check("RFM-20", "Reload Last File loads the newest recent file, the one entry 1 would",
              f.ok && f.handed_n == 1 && f.handed == b, f.handed);
        f.win->load_finished(b, true);
        check("RFM-20b", "and the list order is unchanged by it", f.list() == QStringList({S(b), S(a)}),
              str(f.list()));
    }
    {
        Fixture f;
        const std::string gone = touch("gone2.tap");
        f.load(a); f.load(gone);
        fs::remove(gone);
        f.handed_n = 0;
        f.win->reload_last_action()->trigger();
        check("RFM-21", "Reload Last File on a vanished newest file loads nothing, drops it and says so",
              f.ok && f.handed_n == 0 && f.list() == QStringList{S(a)} &&
                  f.win->statusBar()->currentMessage().contains("gone2.tap") &&
                  f.win->reload_last_action()->isEnabled(), str(f.list()));
    }
    {
        Fixture f;
        f.win->show();
        QApplication::processEvents();
        f.load(a); f.load(b);
        f.handed_n = 0; f.handed.clear();
        QKeyEvent e(QEvent::KeyPress, Qt::Key_L, Qt::AltModifier);
        QApplication::sendEvent(f.win.get(), &e);
        QApplication::processEvents();
        check("RFM-22", "the Alt+L key chord itself reloads the newest recent file",
              f.ok && f.handed_n == 1 && f.handed == b, fmt_n(f.handed_n) + " " + f.handed);
    }

    {
        Fixture f;
        f.win->set_startup_load(a, a);
        f.win->load_finished(a, true);
        check("RFM-23", "a startup --load that worked is recorded",
              f.ok && f.list() == QStringList{S(a)}, str(f.list()));
    }
    {
        Fixture f;
        f.win->set_startup_load(a, a);
        f.win->load_finished(a, false);
        f.win->load_finished(b, true);   // some other load reporting: not the --load file
        check("RFM-24", "a startup --load that failed is not recorded, nor is another file's report",
              f.ok && f.list().isEmpty(), str(f.list()));
    }
    {
        Fixture f;
        const std::string zip = std::string(JNEXT_ZIP_FIXTURE_DIR) + "/beeper.tap.zip";
        f.win->set_startup_load(b, zip);   // main.cpp loads the extracted copy, names the archive
        f.win->load_finished(b, true);
        check("RFM-25", "a startup --load of a .zip records the archive, not the extracted copy",
              f.ok && f.list() == QStringList{S(fs::path(zip).lexically_normal().string())},
              str(f.list()));
    }

    {
        Fixture f;
        f.load(a);
        f.win->recent_menu()->actions().back()->trigger();   // Clear
        Fixture g(true);
        check("RFM-26", "Clear Recent Files is saved: a restart finds the list empty",
              f.ok && g.ok && g.list().isEmpty(), str(g.list()));
    }
    {
        Fixture f;
        const std::string gone = touch("gone3.tap");
        f.load(a); f.load(gone);
        fs::remove(gone);
        f.win->recent_menu()->actions()[0]->trigger();   // the vanished one
        Fixture g(true);
        check("RFM-27", "dropping a vanished file is saved: a restart does not bring it back",
              f.ok && g.ok && g.list() == QStringList{S(a)}, str(g.list()));
    }
    {
        Fixture f;
        f.load(a);
        f.win->app_config().data().last_load_dir = S((g_root / "elsewhere").string());
        f.win->recent_menu()->actions()[0]->trigger();
        Fixture g(true);
        check("RFM-28", "choosing an entry makes its folder the last load directory, saved like Load Program does",
              f.ok && g.ok && f.win->app_config().data().last_load_dir == S(g_root.string()) &&
                  g.win->app_config().data().last_load_dir == S(g_root.string()),
              f.win->app_config().data().last_load_dir.toStdString());
    }
    {
        Fixture f;
        f.win->set_unattended(true);
        f.win->handle_load_path(S(a));                               // handed, pending
        f.win->handle_load_path(S(touch("junk.xyz")));               // refused before the cold boot
        f.win->load_finished(a, true);
        check("RFM-29", "a refused request made while a load is pending does not take its place in the list",
              f.ok && f.list() == QStringList{S(a)}, str(f.list()));
    }
    {
        Fixture f;
        f.win->handle_load_path(S(a));                  // handed, pending
        f.win->handle_load_path(S(b), true);            // Quick Load's call, handed on: supersedes it
        f.win->load_finished(b, true);
        check("RFM-30", "a Quick Load handed on while a menu load is pending records neither file",
              f.ok && f.list().isEmpty(), str(f.list()));
    }
    {
        Fixture f;
        f.win->app_config().data().last_load_dir = S(g_root.string());
        f.load(a);
        const Picked p = open_picker(*f.win, "&Load NEX File...");
        check("RFM-31", "the real Load Program picker opens with the file last loaded selected",
              f.ok && p.seen > 0 && p.selected == a && p.dir == g_root.string(),
              p.selected + " | " + p.dir);
    }
    {
        Fixture f;
        f.win->app_config().data().last_load_dir = S(g_root.string());
        f.load(a);
        const Picked p = open_picker(*f.win, "&Open Tape File...");
        check("RFM-32", "the real Open Tape picker opens with the file last loaded selected",
              f.ok && p.seen > 0 && p.selected == a && p.dir == g_root.string(),
              p.selected + " | " + p.dir);
    }
    {
        // A hand-typed "link/.." entry: Qt folds ".." lexically when it seeds a
        // picker, so seeding the file would preselect ldir/dec.tap, a DIFFERENT
        // file from the real tdir/dec.tap. The picker must not do that.
        Fixture f;
        const fs::path t = g_root / "rtdir" / "sub", l = g_root / "rldir";
        fs::create_directories(t);
        fs::create_directories(l);
        good_tap("rtdir/dec.tap");
        const std::string decoy = good_tap("rldir/dec.tap");
        std::error_code lec;
        fs::create_directory_symlink(t, l / "lnk", lec);
        f.load((l / "lnk" / ".." / "dec.tap").string());
        f.win->recent_menu()->actions()[0]->trigger();
        const Picked p = open_picker(*f.win, "&Load NEX File...");
        check("RFM-38", "the real picker never preselects another file for a link/.. entry",
              f.ok && !lec && p.seen > 0 && p.selected != decoy,
              p.selected + " | " + p.dir);
    }
    {
        Fixture f;
        f.load(a);
        QAction* first = f.win->recent_menu()->actions()[0];
        check("RFM-33", "the submenu shows tooltips and an entry's tooltip is its full path",
              f.ok && f.win->recent_menu()->toolTipsVisible() && first->toolTip() == S(a),
              first->toolTip().toStdString());
    }
    {
        Fixture f;
        f.load(a);
        QAction* prefs = nullptr;
        for (QAction* x : f.win->findChildren<QAction*>())
            if (x->text() == "&Preferences...") prefs = x;
        f.win->handle_load_path(S(b));   // pending while the dialog is open
        int polls = 0;
        QTimer timer;
        QObject::connect(&timer, &QTimer::timeout, [&]() {
            auto* d = qobject_cast<PreferencesDialog*>(QApplication::activeModalWidget());
            if (!d || !d->isVisible() || polls++) return;
            f.win->load_finished(b, true);   // the load finishes under the open dialog
            if (auto* bb = d->findChild<QDialogButtonBox*>())
                if (auto* ap = bb->button(QDialogButtonBox::Apply)) ap->click();
            static_cast<QDialog*>(d)->reject();
        });
        timer.start(1);
        if (prefs) prefs->trigger();
        timer.stop();
        Fixture g(true);
        check("RFM-34", "Preferences Apply keeps a file recorded while the dialog was open",
              f.ok && prefs && polls > 0 && f.list() == QStringList({S(b), S(a)}) &&
                  g.list() == QStringList({S(b), S(a)}), str(f.list()));
    }
    {
        Fixture f;
        f.win->set_startup_load(a, a);
        f.win->startup_rzx_started(a);
        Fixture g;   // another file started the same way is not the --load file
        g.win->set_startup_load(a, a);
        g.win->startup_rzx_started(b);
        check("RFM-35", "a startup --load of a recording is recorded once it plays, and only that file",
              f.ok && g.ok && f.list() == QStringList{S(a)} && g.list().isEmpty(), str(f.list()));
    }

    // ---- GH #616: Reload on change (startup.reload_on_change). Oracle: the issue's request
    // (watch the last loaded file, reload it when it changes, as an option) and the plan's rules:
    // never on first sight, never a missing or non-regular file, never behind a modal dialog,
    // never for jnext's own write. The reload is File > Reload Last File: `handed` is the load callback.
    {
        Fixture f;
        f.load(a);
        const int n0 = f.handed_n;
        ticks(f, 1);   // would be the baseline, were it on
        change(a);
        ticks(f, 4);
        check("RFM-39", "the setting is off by default: the timer is not running and a change reloads nothing",
              f.ok && !f.win->reload_on_change_active() && f.handed_n == n0, fmt_n(f.handed_n - n0));
    }
    {
        Fixture f;
        f.load(a);
        enable(f);
        ticks(f, 1);   // first sight: the baseline
        const int n0 = f.handed_n;
        change(a);
        ticks(f, 1);
        const int after1 = f.handed_n;
        ticks(f, 1);
        const int after2 = f.handed_n;
        const std::string path_handed = f.handed;
        ticks(f, 3);
        check("RFM-40", "on: a changed file is handed on at the second tick (one poll of debounce), once, and the status bar names it",
              f.ok && f.win->reload_on_change_active() && after1 == n0 && after2 == n0 + 1 && path_handed == a &&
                  f.handed_n == n0 + 1 &&
                  f.win->statusBar()->currentMessage().contains("a.tap changed on disk"),
              fmt_n(after1 - n0) + "," + fmt_n(after2 - n0) + "," + fmt_n(f.handed_n - n0) + " | " +
                  f.win->statusBar()->currentMessage().toStdString());
    }
    {
        Fixture f;
        const std::string w = good_tap("rename.tap");
        f.load(w);
        enable(f);
        ticks(f, 1);
        const int n0 = f.handed_n;
        const std::string tmp = touch("rename.tap.new", std::string(40, 'z'));
        std::error_code e;
        fs::last_write_time(tmp, fs::file_time_type::clock::now() + std::chrono::hours(500), e);
        fs::rename(tmp, w, e);
        ticks(f, 3);
        check("RFM-41", "a rename-replace of the watched file reloads it",
              f.ok && !e && f.handed_n == n0 + 1 && f.handed == w, fmt_n(f.handed_n - n0));
    }
    {
        Fixture f;
        DialogWatcher dw;
        const std::string w = good_tap("gone.tap");
        f.load(w);
        enable(f);
        ticks(f, 1);
        const int n0 = f.handed_n;
        std::error_code e;
        fs::remove(w, e);
        ticks(f, 3);
        fs::create_directory(w, e);
        ticks(f, 3);
        fs::remove(w, e);
        const bool fifo = ::mkfifo(w.c_str(), 0600) == 0;
        ticks(f, 3);
        const int quiet = f.handed_n - n0;
        const bool kept = f.list() == QStringList{S(w)};
        fs::remove(w, e);
        change(w);
        ticks(f, 3);
        check("RFM-42", "a deleted file, a directory and a FIFO in its place are never reloaded nor dropped from Recent Files; "
                        "a regular file again reloads",
              f.ok && fifo && quiet == 0 && kept && dw.seen == 0 && f.handed_n == n0 + 1 && f.handed == w,
              fmt_n(quiet) + "," + fmt_n(kept) + "," + fmt_n(dw.seen) + "," + fmt_n(f.handed_n - n0) + " | " +
                  f.win->statusBar()->currentMessage().toStdString());
    }
    {
        Fixture f;
        f.load(a);
        enable(f);
        ticks(f, 1);
        const int n0 = f.handed_n;
        change(a);
        QDialog dlg;
        dlg.setModal(true);
        dlg.show();
        QApplication::processEvents();
        const bool modal = QApplication::activeModalWidget() == &dlg;
        ticks(f, 4);
        const int during = f.handed_n - n0;
        dlg.close();
        QApplication::processEvents();
        ticks(f, 2);
        check("RFM-43", "nothing is reloaded while a modal dialog is open; the change reloads once it closes",
              f.ok && modal && during == 0 && f.handed_n == n0 + 1, fmt_n(modal) + "," + fmt_n(during) + "," + fmt_n(f.handed_n - n0));
    }
    {
        // jnext's own writes to the watched file: a tape being saved into it, the one right before the
        // stop, a save to ANOTHER file (not own), an RZX recording into it, and a snapshot saved over it.
        Fixture f;
        DialogWatcher dw;
        const std::string w = good_tap("own.tap"), other = good_tap("other.tap");
        f.load(w);
        enable(f);
        ticks(f, 1);
        const int n0 = f.handed_n;
        const bool started = f.emu.start_tape_save(w);
        change(w);
        ticks(f, 3);
        change(w);   // the stop's last write, before any tick sees it
        f.emu.stop_tape_save();
        ticks(f, 3);
        const int saving = f.handed_n - n0;
        change(w);   // an outside change after the save ended
        ticks(f, 3);
        const int outside = f.handed_n - n0;
        const bool started2 = f.emu.start_tape_save(other);
        change(w);
        ticks(f, 3);
        const int other_save = f.handed_n - n0;
        f.emu.stop_tape_save();
        check("RFM-44", "jnext's own tape save into the watched file (and the write before its stop) is not reloaded; "
                        "an outside change after it, and one while saving to ANOTHER file, are",
              f.ok && started && started2 && saving == 0 && outside == 1 && other_save == 2 && dw.seen == 0,
              fmt_n(started) + fmt_n(started2) + " " + fmt_n(saving) + "," + fmt_n(outside) + "," + fmt_n(other_save));
    }
    {
        Fixture f(false, MachineType::ZX48K);   // a Next refuses to record (see rzx_record_refusal)
        DialogWatcher dw;
        const std::string w = touch("rec.rzx", "RZX!");
        record(f, w);
        enable(f);
        ticks(f, 1);
        const int n0 = f.handed_n;
        f.win->handle_rzx_record_path(S(w));
        const bool recording = f.emu.rzx_recorder().is_recording();
        ticks(f, 3);
        f.win->handle_rzx_stop();   // writes the recording over the watched file
        ticks(f, 4);
        check("RFM-44b", "an RZX recording into the watched file, and the write when it stops, is not reloaded",
              f.ok && recording && f.handed_n == n0, fmt_n(recording) + "," + fmt_n(f.handed_n - n0));
    }
    {
        Fixture f;
        DialogWatcher dw;
        const std::string w = touch("snap.nex", "old");
        record(f, w);
        enable(f);
        ticks(f, 1);
        const int n0 = f.handed_n;
        f.win->handle_save_snapshot_path(S(w));
        const std::uintmax_t size = fs::file_size(w);
        ticks(f, 4);
        check("RFM-44c", "File > Save Snapshot over the watched file is not reloaded",
              f.ok && size > 3 && f.handed_n == n0, std::to_string(size) + "," + fmt_n(f.handed_n - n0));
    }
    {
        Fixture f(false, MachineType::ZX48K);
        DialogWatcher dw;   // a refused load must not leave a box blocking the suite
        const std::string w = (g_root / "w.sna").string();
        f.win->handle_save_snapshot_path(S(w));   // a real 48K .sna, which the reload accepts
        record(f, w);
        enable(f);
        ticks(f, 1);
        const int n0 = f.handed_n;
        {   // a rebuilt file: one byte of RAM differs, the length is the same, the mtime moves
            std::string body;
            { std::ifstream in(w, std::ios::binary); body.assign(std::istreambuf_iterator<char>(in), {}); }
            body.back() = static_cast<char>(body.back() ^ 0x5a);
            std::ofstream(w, std::ios::binary | std::ios::trunc) << body;
            std::error_code e;
            fs::last_write_time(w, fs::file_time_type::clock::now() + std::chrono::hours(900), e);
        }
        ticks(f, 3);
        check("RFM-45", "every format Reload Last File loads is watched, not only tapes: a changed .sna is reloaded",
              f.ok && f.handed_n == n0 + 1 && f.handed == w, fmt_n(f.handed_n - n0));
    }
    {
        Fixture f;
        f.load(a);
        enable(f);
        ticks(f, 1);
        f.load(b);   // b is now the newest entry
        const int n0 = f.handed_n;
        change(b);   // its stamp differs from anything seen: first sight of b must not reload
        ticks(f, 1);
        const int first_sight = f.handed_n - n0;
        change(a);   // the older file is no longer watched
        ticks(f, 3);
        const int older = f.handed_n - n0;
        change(b);
        ticks(f, 3);
        check("RFM-46", "loading another file moves the watch: the new newest entry is not reloaded on first sight, "
                        "the older file's change is ignored, the new one's reloads",
              f.ok && first_sight == 0 && older == 0 && f.handed_n == n0 + 1 && f.handed == b,
              fmt_n(first_sight) + "," + fmt_n(older) + "," + fmt_n(f.handed_n - n0));
    }
    {
        Fixture f;
        const std::string w = good_tap("j\xc3\xbc" "ego.tap");
        f.load(w);
        enable(f);
        ticks(f, 1);
        const int n0 = f.handed_n;
        change(w);
        ticks(f, 3);
        check("RFM-47", "a non-ASCII file name is watched and reloaded",
              f.ok && f.handed_n == n0 + 1 && f.handed == w, fmt_n(f.handed_n - n0));
    }
    {
        Fixture f;
        const std::string t1 = good_tap("link-t1.tap"), t2 = good_tap("link-t2.tap");
        change(t2);   // a different size and time from t1
        const std::string lnk = (g_root / "link.tap").string();
        std::error_code e;
        fs::remove(lnk, e);
        fs::create_symlink(t1, lnk, e);
        f.load(lnk);
        enable(f);
        ticks(f, 1);
        const int n0 = f.handed_n;
        fs::remove(lnk, e);
        fs::create_symlink(t2, lnk, e);
        ticks(f, 3);
        check("RFM-48", "a symlink entry re-pointed to another file reloads",
              f.ok && !e && f.handed_n == n0 + 1 && f.handed == lnk, fmt_n(f.handed_n - n0) + " " + f.handed);
    }
    {
        Fixture f;
        f.load(a);
        const int n_start = f.handed_n;
        change(a);   // while off
        enable(f);   // off to on: a fresh watch
        ticks(f, 3);
        const int off_change = f.handed_n;
        const int n0 = f.handed_n;
        // on, off, a change, on again: the stale baseline of the first stretch must not survive
        enable(f, false);
        change(a);
        enable(f);
        ticks(f, 3);
        const int reenabled = f.handed_n - n0;
        change(a);
        ticks(f, 1);
        enable(f);   // an Apply with it already on keeps the pending change
        ticks(f, 1);
        const int pending = f.handed_n - n0;
        enable(f, false);
        const bool stopped = !f.win->reload_on_change_active();
        change(a);
        ticks(f, 4);
        check("RFM-49", "enabling starts the timer on a fresh watch (a change made while off is not reloaded); an Apply with it "
                        "already on keeps a pending change; disabling stops the timer and the reloads",
              f.ok && off_change == n_start && reenabled == 0 && pending == 1 && stopped && f.handed_n == n0 + 1,
              fmt_n(off_change - n_start) + "," + fmt_n(reenabled) + "," + fmt_n(pending) + "," + fmt_n(stopped) + "," + fmt_n(f.handed_n - n0));
    }
    {
        Fixture f;
        f.load(a);
        enable(f);
        spin_ms(1200);   // two real ticks: the baseline
        const int n0 = f.handed_n;
        change(a);
        QElapsedTimer clock;
        clock.start();
        while (f.handed_n == n0 && clock.elapsed() < 5000) spin_ms(50);
        const int got = f.handed_n - n0;
        spin_ms(1300);
        check("RFM-50", "the real 500 ms timer drives it: a change is handed on within 5 s, once",
              f.ok && got == 1 && f.handed_n == n0 + 1, fmt_n(got) + "," + fmt_n(f.handed_n - n0));
    }

    // ---- GH #616 review round 1: each own-write guard on its own, the empty-file and pending-load rules.
    {   // RFM-44d: ticks see an RZX recording, which then ends with no stop-time note (a machine switch ends it)
        Fixture f(false, MachineType::ZX48K);
        DialogWatcher dw;
        const std::string w = touch("rec-d.rzx", "RZX!");
        record(f, w);
        enable(f);
        ticks(f, 1);
        const int n0 = f.handed_n;
        f.win->handle_rzx_record_path(S(w));
        const bool recording = f.emu.rzx_recorder().is_recording();
        ticks(f, 2);
        const bool stopped = f.emu.stop_rzx_recording();   // no MainWindow note
        ticks(f, 4);
        check("RFM-44d", "an RZX recording seen by the ticks and ended without a note (as a machine switch ends it) is not reloaded",
              f.ok && recording && stopped && f.handed_n == n0, fmt_n(recording) + fmt_n(stopped) + "," + fmt_n(f.handed_n - n0));
    }
    {   // RFM-44e: Stop RZX with no tick between start and stop
        Fixture f(false, MachineType::ZX48K);
        DialogWatcher dw;
        const std::string w = touch("rec-e.rzx", "RZX!");
        record(f, w);
        enable(f);
        ticks(f, 1);
        const int n0 = f.handed_n;
        f.win->handle_rzx_record_path(S(w));
        const bool recording = f.emu.rzx_recorder().is_recording();
        f.win->handle_rzx_stop();
        ticks(f, 4);
        check("RFM-44e", "an RZX recording started and stopped between two ticks is not reloaded (the stop notes its write)",
              f.ok && recording && f.handed_n == n0, fmt_n(recording) + "," + fmt_n(f.handed_n - n0));
    }
    {   // RFM-44f: Tape > Stop Saving with no tick between start and stop
        Fixture f;
        DialogWatcher dw;
        const std::string w = good_tap("own-f.tap");
        f.load(w);
        enable(f);
        ticks(f, 1);
        const int n0 = f.handed_n;
        f.win->handle_tape_save_path(S(w));
        const bool saving = f.emu.tape_save_active();
        change(w);
        QAction* stop = nullptr;
        for (QAction* x : f.win->findChildren<QAction*>())
            if (x->text() == "Stop Sa&ving") stop = x;
        const bool enabled = stop && stop->isEnabled();
        if (stop) stop->trigger();
        ticks(f, 4);
        check("RFM-44f", "Tape > Stop Saving with no tick since Start Saving does not get the saved file reloaded",
              f.ok && saving && enabled && !f.emu.tape_save_active() && f.handed_n == n0,
              fmt_n(saving) + fmt_n(enabled) + "," + fmt_n(f.handed_n - n0));
    }
    {   // RFM-44g: a reset ended the recording (rzx_recording_ended_by_reset), no tick meanwhile
        Fixture f(false, MachineType::ZX48K);
        DialogWatcher dw;
        const std::string w = touch("rec-g.rzx", "RZX!");
        record(f, w);
        enable(f);
        ticks(f, 1);
        const int n0 = f.handed_n;
        f.win->handle_rzx_record_path(S(w));
        const bool recording = f.emu.rzx_recorder().is_recording();
        const bool stopped = f.emu.stop_rzx_recording();
        f.win->rzx_recording_ended_by_reset(S(w), true);
        ticks(f, 4);
        check("RFM-44g", "an RZX recording ended by a reset, with no tick since it started, is not reloaded (the report notes its write)",
              f.ok && recording && stopped && f.handed_n == n0, fmt_n(recording) + fmt_n(stopped) + "," + fmt_n(f.handed_n - n0));
    }
    {   // RFM-44h: Save Snapshot of a name with no suffix while the suffixed file is the watched entry
        Fixture f(false, MachineType::ZX48K);
        DialogWatcher dw;
        const std::string w = (g_root / "snapfoo.sna").string();
        f.win->handle_save_snapshot_path(S(w));
        std::error_code e;
        fs::last_write_time(w, fs::file_time_type::clock::now() - std::chrono::hours(1), e);
        record(f, w);
        enable(f);
        ticks(f, 1);
        const int n0 = f.handed_n;
        f.win->handle_save_snapshot_path(S((g_root / "snapfoo").string()));   // the suffix is added: writes snapfoo.sna
        ticks(f, 4);
        check("RFM-44h", "File > Save Snapshot of 'foo' over the watched foo.sna (the suffix is added) is not reloaded",
              f.ok && !e && f.handed_n == n0, fmt_n(f.handed_n - n0));
    }
    {   // RFM-51: an empty file is a build between truncate and write
        Fixture f;
        const std::string w = good_tap("empty.tap");
        f.load(w);
        enable(f);
        ticks(f, 1);
        const int n0 = f.handed_n;
        {   std::ofstream out(w, std::ios::binary | std::ios::trunc); }
        std::error_code e;
        fs::last_write_time(w, fs::file_time_type::clock::now() + std::chrono::hours(700), e);
        ticks(f, 4);
        const int while_empty = f.handed_n - n0;
        change(w);
        ticks(f, 3);
        check("RFM-51", "a zero-length watched file is not reloaded; once it has content it is, once",
              f.ok && while_empty == 0 && f.handed_n == n0 + 1 && f.handed == w, fmt_n(while_empty) + "," + fmt_n(f.handed_n - n0));
    }
    {   // RFM-52: a File > Load countdown pending: the old newest entry is not reloaded over it
        Fixture f;
        f.load(a);
        enable(f);
        ticks(f, 1);
        f.win->handle_load_path(S(b));   // handed on, load_finished() not reported yet
        const int n0 = f.handed_n;
        change(a);
        ticks(f, 4);
        const int pending = f.handed_n - n0;
        f.win->load_finished(b, true);
        ticks(f, 3);
        check("RFM-52", "a change to the old newest entry while a File > Load is still pending is not reloaded over it, nor after it finishes",
              f.ok && pending == 0 && f.handed_n == n0 && f.handed == b, fmt_n(pending) + "," + fmt_n(f.handed_n - n0));
    }

    fs::remove_all(g_root, ec);
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n",
                g_pass + g_fail, g_pass, g_fail, 0);
    return g_fail ? 1 : 0;
}
