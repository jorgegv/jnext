// The GUI side of the +3 floppy interface (GH #657): File > Floppy Drives, the Save / Discard /
// Cancel question before a changed disk is lost, the Preferences fields and a .dsk opened from the
// GUI. Plan: doc/testing/FLOPPY-TEST-PLAN-DESIGN.md, rows K3G-*. A real MainWindow and Emulator
// under the offscreen platform; the question is answered through its callback.

#include "gui/app_config.h"
#include "gui/main_window.h"
#include "gui/preferences_dialog.h"

#include "core/emulator.h"
#include "debug/debugger.h"
#include "peripheral/plus3_floppy.h"
#include "upd765/image.h"
#include "upd765/test/make_disk.h"
#include "../row_id.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTimer>

#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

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

QTemporaryDir* g_dir = nullptr;

QByteArray disk_bytes()
{
    std::vector<make_disk::Track> tracks;
    for (unsigned c = 0; c < 40; ++c) tracks.push_back(make_disk::uniform(c, 0));
    const make_disk::Bytes b = make_disk::dsk(40, 1, tracks);
    return QByteArray(reinterpret_cast<const char*>(b.data()), static_cast<int>(b.size()));
}

QByteArray read_all(const QString& path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

QString new_disk(const char* name)
{
    const QString path = g_dir->filePath(QString::fromUtf8(name));
    QFile f(path);
    if (f.open(QIODevice::WriteOnly)) f.write(disk_bytes());
    return path;
}

struct Fixture {
    Emulator emu;
    std::unique_ptr<jnext::dbg::Debugger> backend;
    MainWindow win;
    std::vector<int> asked;   // the drive of every Save/Discard/Cancel question
    QMessageBox::StandardButton answer = QMessageBox::Cancel;
    std::vector<std::string> loads;   // what was handed to a cold boot

    explicit Fixture(bool attached, MachineType type = MachineType::ZXN_ISSUE2)
    {
        EmulatorConfig cfg;
        cfg.type = type;
        cfg.board = Board::Issue5;
        cfg.floppy_attached = attached;
        cfg.rewind_buffer_frames = 0;
        emu.init(cfg);
        backend = std::make_unique<jnext::dbg::Debugger>(emu);
        win.set_debugger(backend.get());
        win.set_emulator(&emu);
        win.set_floppy_loss_callback([this](int d) {
            asked.push_back(d);
            return answer;
        });
        win.set_load_file_callback([this](const std::string& f, bool) { loads.push_back(f); });
    }

    QAction* action(const char* name) { return win.findChild<QAction*>(QString::fromLatin1(name)); }
    // What opening the submenu does.
    void open_menu()
    {
        QMetaObject::invokeMethod(win.findChild<QMenu*>(QStringLiteral("floppyMenu")), "aboutToShow");
    }
    bool enabled(const char* name)
    {
        open_menu();
        return action(name) && action(name)->isEnabled();
    }
    // The disk in drive `d`, with its first track changed as a guest write would leave it.
    void change_disk(int d)
    {
        const QString path = QString::fromStdString(emu.floppy()->medium(d).path);
        const QByteArray b = read_all(path);
        auto r = upd765::read_dsk(reinterpret_cast<const uint8_t*>(b.data()),
                                  static_cast<std::size_t>(b.size()), upd765::ReadOptions{});
        if (!r.disk) return;
        r.disk->edit(0, 0);
        const FloppyMedium m = emu.floppy()->medium(d);
        emu.floppy()->insert_disk(d, std::move(*r.disk), m, 0);
    }
};

void test_menu_enabling()
{
    Fixture off(false);
    Fixture on(true);
    bool all_off = true;
    for (const char* n : {"floppyInsertA", "floppySaveA", "floppySaveAsA", "floppyProtectA",
                          "floppyEjectA", "floppyInsertB", "floppyEjectB"})
        all_off = all_off && off.action(n) && !off.enabled(n);
    check("K3G-01", "File > Floppy Drives: all off when detached; attached, Insert is on, Eject needs a disk",
          all_off && on.enabled("floppyInsertA") && on.enabled("floppyInsertB") &&
              !on.enabled("floppyEjectA") && !on.enabled("floppySaveA"));
}

void test_menu_actions()
{
    Fixture f(true);
    const QString disk = new_disk("menu.dsk");
    const bool in = f.win.insert_floppy(1, disk);
    const bool shown = f.enabled("floppyEjectB") && f.enabled("floppySaveAsB") &&
                       !f.enabled("floppySaveB") && !f.enabled("floppyEjectA") &&
                       f.action("floppyEjectB")->text().contains(QStringLiteral("menu.dsk"));
    f.action("floppyProtectB")->trigger();
    const bool protect = f.emu.floppy()->write_protected(1);
    f.action("floppyProtectB")->trigger();
    const bool unprotect = !f.emu.floppy()->write_protected(1);
    f.action("floppyEjectB")->trigger();
    check("K3G-02", "insert, write protect and eject reach the interface, with no question asked",
          in && shown && protect && unprotect && !f.emu.floppy()->present(1) && f.asked.empty());
}

void test_changed_disk()
{
    Fixture f(true);
    const QString disk = new_disk("changed.dsk");
    const QString other = new_disk("other.dsk");
    f.win.insert_floppy(0, disk);
    f.change_disk(0);
    const bool save_on = f.enabled("floppySaveA");

    f.answer = QMessageBox::Cancel;
    f.action("floppyEjectA")->trigger();
    const bool kept_eject = f.emu.floppy()->modified(0);
    const bool replaced = f.win.insert_floppy(0, other);
    const bool closed = f.win.close();
    const int asked_cancel = static_cast<int>(f.asked.size());

    f.answer = QMessageBox::Discard;
    f.action("floppyEjectA")->trigger();
    const bool discarded = !f.emu.floppy()->present(0) && read_all(disk) == disk_bytes();

    f.win.insert_floppy(0, disk);
    f.change_disk(0);
    f.answer = QMessageBox::Save;
    const bool quit = f.win.close();
    check("K3G-03", "a changed disk at eject, replace and quit asks; Cancel keeps it, Save writes it",
          save_on && kept_eject && !replaced && !closed && asked_cancel == 3 && discarded && quit &&
              !f.emu.floppy()->modified(0),
          std::to_string(asked_cancel) + " " + std::to_string(closed) + std::to_string(quit));
}

void test_preferences()
{
    AppConfigData initial;
    initial.machine_type = MachineType::ZXN_ISSUE2;
    initial.board = Board::Issue5;
    initial.floppy_attached = true;
    initial.floppy_disk_a = QStringLiteral("/x/a.dsk");
    initial.floppy_disk_b = QStringLiteral("/x/b.dsk");
    initial.floppy_disk_b_readonly = true;
    initial.floppy_save_on_exit = true;
    PreferencesDialog dlg(initial);
    AppConfigData got;
    QObject::connect(&dlg, &PreferencesDialog::apply_requested,
                     [&got](const AppConfigData& c) { got = c; });
    dlg.findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Apply)->click();
    auto* box = dlg.findChild<QCheckBox*>(QStringLiteral("floppyAttachedCheck"));
    auto* board = dlg.findChild<QComboBox*>(QStringLiteral("boardCombo"));
    const bool on_ks3 = box && box->isEnabled();
    board->setCurrentIndex(board->findData(static_cast<int>(Board::Issue2)));
    const bool off_ks1 = box && !box->isEnabled();

    // Apply of the box restarts, and hands the interface to the next cold boot first.
    Fixture f(false);
    std::vector<std::string> order;
    bool attached = false;
    f.win.set_board_callback([](Board) {});
    f.win.set_confirm_restart_callback([](MachineType) { return true; });
    f.win.set_floppy_config_callback([&](const MainWindow::FloppyConfig& c) {
        attached = c.attached;
        order.push_back("floppy");
    });
    f.win.set_reboot_callback([&](MachineType) { order.push_back("reboot"); });
    AppConfigData apply = initial;
    apply.floppy_disk_a.clear();
    apply.floppy_disk_b.clear();
    f.win.apply_preferences(apply);
    check("K3G-04", "Preferences: the fields round trip, off unless Issue 5; Apply attaches by a restart",
          got.floppy_attached && got.floppy_disk_a == initial.floppy_disk_a &&
              got.floppy_disk_b == initial.floppy_disk_b && !got.floppy_disk_a_readonly &&
              got.floppy_disk_b_readonly && got.floppy_save_on_exit && on_ks3 && off_ks1 && attached &&
              order == std::vector<std::string>({"floppy", "reboot"}),
          std::to_string(order.size()));
}

void test_open_dsk()
{
    const QString disk = new_disk("open.dsk");
    Fixture none(false);
    none.win.set_unattended(true);
    none.win.handle_load_path(disk);
    const bool refused = none.loads.empty();

    Fixture next(true);
    next.win.set_unattended(true);
    next.win.handle_load_path(disk);
    const bool inserted = next.loads.empty() && next.emu.floppy()->present(0);

    Fixture plus3(true, MachineType::ZX_PLUS3);
    plus3.win.set_unattended(true);
    plus3.win.handle_load_path(disk);
    check("K3G-05", "an opened .dsk: refused without the interface, into A on a Next, a cold boot on a +3",
          refused && inserted && plus3.loads.size() == 1,
          std::to_string(refused) + std::to_string(inserted) + std::to_string(plus3.loads.size()));
}

// Answers the warning a failed save shows, and any file dialog (refused), while `fn` runs.
template <typename F>
void dismissing(F fn)
{
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, []() {
        if (auto* w = qobject_cast<QDialog*>(QApplication::activeModalWidget())) w->reject();
    });
    timer.start(20);
    fn();
}

void test_questions()
{
    Fixture f(true);
    const QString disk = new_disk("q.dsk");
    const QString other = new_disk("q-other.dsk");
    const QString jns = g_dir->filePath(QStringLiteral("q.jns"));
    f.emu.save_jns_file(jns.toStdString());
    f.win.insert_floppy(0, disk);
    f.change_disk(0);
    f.answer = QMessageBox::Cancel;
    f.win.handle_load_path(jns);
    check("K3G-06", "loading a .jns asks about a changed disk; Cancel loads nothing",
          f.asked.size() == 1 && f.loads.empty() && f.emu.floppy()->modified(0),
          std::to_string(f.asked.size()));

    f.asked.clear();
    f.win.handle_load_path(other);
    check("K3G-07", "opening a .dsk asks about a changed disk in drive A; Cancel keeps it",
          f.asked.size() == 1 && f.emu.floppy()->modified(0) &&
              f.emu.floppy()->medium(0).path == disk.toStdString(),
          std::to_string(f.asked.size()));

    // Preferences detach.
    std::vector<bool> handed;
    int reboots = 0;
    bool confirm = false;
    f.win.set_board_callback([](Board) {});
    f.win.set_confirm_restart_callback([&](MachineType) { return confirm; });
    f.win.set_floppy_config_callback(
        [&](const MainWindow::FloppyConfig& c) { handed.push_back(c.attached); });
    f.win.set_reboot_callback([&](MachineType) { ++reboots; });
    AppConfigData off;
    off.machine_type = MachineType::ZXN_ISSUE2;
    off.board = Board::Issue5;
    off.floppy_attached = false;
    f.asked.clear();
    f.win.apply_preferences(off);
    check("K3G-08", "a declined restart leaves the interface attached, and asks nothing about disks",
          handed == std::vector<bool>({true}) && reboots == 0 && f.asked.empty() &&
              f.emu.config().floppy_attached);

    confirm = true;
    f.win.apply_preferences(off);
    const bool cancelled = f.asked.size() == 1 && reboots == 0 && f.emu.config().floppy_attached;
    f.answer = QMessageBox::Discard;
    f.win.apply_preferences(off);
    check("K3G-09", "detaching asks about a changed disk; Cancel declines, Discard releases and restarts",
          cancelled && reboots == 1 && !f.emu.config().floppy_attached,
          std::to_string(f.asked.size()) + " " + std::to_string(reboots));
}

void test_close_save_fails()
{
    Fixture f(true);
    const QString disk = new_disk("locked.dsk");
    f.win.insert_floppy(0, disk);
    f.change_disk(0);
    f.emu.set_floppy_save_on_exit(true);
    QFile::setPermissions(disk, QFileDevice::ReadOwner);
    f.answer = QMessageBox::Cancel;
    bool closed = true;
    dismissing([&] { closed = f.win.close(); });
    const bool asked = f.asked.size() == 1;
    f.answer = QMessageBox::Discard;
    bool discarded = false;
    dismissing([&] { discarded = f.win.close(); });
    check("K3G-10", "write on close: a disk that cannot be written is asked about before the window goes",
          !closed && asked && discarded && !f.emu.floppy()->present(0) && read_all(disk) == disk_bytes(),
          std::to_string(closed) + std::to_string(f.asked.size()) + std::to_string(discarded));
    QFile::setPermissions(disk, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
}

void test_file_changed()
{
    Fixture f(true);
    const QString disk = new_disk("theirs.dsk");
    f.win.insert_floppy(0, disk);
    f.change_disk(0);
    const QByteArray theirs("edited elsewhere");
    {
        QFile g(disk);
        if (g.open(QIODevice::WriteOnly)) g.write(theirs);
    }
    int asked = 0;
    auto answer = MainWindow::FloppyFileAnswer::Cancel;
    f.win.set_floppy_file_callback([&](int) {
        ++asked;
        return answer;
    });
    // Without the question a refused save shows a warning, which must not hang the row.
    bool kept = false, written = false;
    dismissing([&] { kept = !f.win.save_floppy(0) && read_all(disk) == theirs; });
    answer = MainWindow::FloppyFileAnswer::Overwrite;
    dismissing([&] { written = f.win.save_floppy(0) && read_all(disk) != theirs; });
    check("K3G-11", "Save over a file another program changed asks: Cancel leaves it, Overwrite writes",
          kept && written && asked == 2 && !f.emu.floppy()->modified(0), std::to_string(asked));
}

// Both disks changed and "write on close" on, but neither file can be written: every drive is
// asked about. The answer is the one of its drive.
struct LockedPair {
    Fixture f{true};
    QString a, b;
    LockedPair(const char* name_a, const char* name_b)
        : a(new_disk(name_a)), b(new_disk(name_b))
    {
        f.win.insert_floppy(0, a);
        f.win.insert_floppy(1, b);
        f.change_disk(0);
        f.change_disk(1);
        f.emu.set_floppy_save_on_exit(true);
        QFile::setPermissions(a, QFileDevice::ReadOwner);
        QFile::setPermissions(b, QFileDevice::ReadOwner);
    }
    ~LockedPair()
    {
        QFile::setPermissions(a, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        QFile::setPermissions(b, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    }
};

void test_close_discard_then_cancel()
{
    LockedPair p("two-a.dsk", "two-b.dsk");
    p.f.win.set_floppy_loss_callback([&](int d) {
        p.f.asked.push_back(d);
        return d == 0 ? QMessageBox::Discard : QMessageBox::Cancel;
    });
    bool closed = true;
    dismissing([&] { closed = p.f.win.close(); });
    check("K3G-12", "close: Discard at A then Cancel at B keeps the window and A's changed disk",
          !closed && p.f.asked == std::vector<int>({0, 1}) && p.f.emu.floppy()->modified(0) &&
              p.f.emu.floppy()->modified(1),
          std::to_string(closed) + std::to_string(p.f.asked.size()) +
              std::to_string(p.f.emu.floppy()->present(0)));
}

void test_close_save_opens_save_as()
{
    LockedPair p("as-a.dsk", "as-b.dsk");
    const QString target = g_dir->filePath(QStringLiteral("as-new.dsk"));
    p.f.win.set_floppy_loss_callback([&](int d) {
        p.f.asked.push_back(d);
        return d == 0 ? QMessageBox::Save : QMessageBox::Cancel;
    });
    bool file_dialog = false;
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, [&]() {
        QWidget* w = QApplication::activeModalWidget();
        if (auto* fd = qobject_cast<QFileDialog*>(w)) {
            file_dialog = true;
            // The name as a user types it; done() then takes it without a further question.
            if (auto* name = fd->findChild<QLineEdit*>(QStringLiteral("fileNameEdit")))
                name->setText(target);
            static_cast<QDialog*>(fd)->done(QDialog::Accepted);
        } else if (auto* dlg = qobject_cast<QDialog*>(w)) {
            dlg->reject();
        }
    });
    timer.start(20);
    p.f.win.close();
    timer.stop();
    check("K3G-13", "close: Save in the question after a failed write opens Save As, and writes there",
          file_dialog && !read_all(target).isEmpty() &&
              p.f.emu.floppy()->medium(0).path == target.toStdString(),
          std::to_string(file_dialog));
}

}  // namespace

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QTemporaryDir home;   // no user configuration is read or written
    qputenv("JNEXT_CONFIG_DIR", home.path().toUtf8());
    // The file dialog K3G-13 answers must be Qt's own widget, not one of the desktop's theme.
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    QTemporaryDir dir;
    g_dir = &dir;

    test_menu_enabling();
    test_menu_actions();
    test_changed_disk();
    test_preferences();
    test_open_dsk();
    test_questions();
    test_close_save_fails();
    test_file_changed();
    test_close_discard_then_cancel();
    test_close_save_opens_save_as();

    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n", g_pass + g_fail, g_pass,
                g_fail, 0);
    return g_fail ? 1 : 0;
}
