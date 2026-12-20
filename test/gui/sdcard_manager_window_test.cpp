// The SD card file manager window (GH #558 S3): src/gui/sdcard_manager_dialog.*, src/gui/sdcard_card_model.*.
//
// ORACLES. The issue and its owner decisions, nothing read back from the code:
//   - two panes (the card left, a host folder right), each navigated and viewed (icons or list) on its own;
//   - the card selector offers the two slots only; a card jnext cannot write, a write-protected card and a state
//     that forbids a card change are SHOWN read-only (forced Read-only box, greyed, with the reason);
//   - copy both ways, rename, delete (the card permanently, the host to the trash), New Folder in both panes, drag
//     and drop with Shift = move; an overwrite asks; the warning before the FIRST card change must be accepted,
//     and a declined one changes nothing;
//   - the machine is paused while the window is open; a card change ends in a hard reset, a browse does not;
//   - what the window opens on follows the owner's amendment: the emulator wins (a remembered card that is not
//     mounted gives the mounted one; another card or a vanished folder gives the ROOT; a card change while open
//     resets the view to the new card's root); the host pane falls back to the nearest existing parent.
// What the user SEES is asserted: the model's rows and display names, the widgets' enabled state, what is on the card
// (read back with extract_from_image, an independent reader) and on the host, the number of message boxes shown.
// Fixtures are built at run time (FatFs f_mkfs); never a NextZXOS image, in any form. Qt is required, a display is not.
//
//   Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d
// Qt's `slots` keyword would swallow the FAT helper's local named slots: this test uses none of Qt's keywords. The
// main window's header needs them while it is read, so they are undefined after the last include instead of
// disabled (QT_NO_KEYWORDS would break that header).
#include <QAbstractItemView>
#include <QAction>
#include <QScrollBar>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QMenu>
#include <QTimer>
#include <QElapsedTimer>
#include <QFileSystemModel>
#include <QItemSelectionModel>
#include <QKeyEvent>
#include <QLabel>
#include <QLayout>
#include <QStatusBar>
#include <QListView>
#include <QMimeData>
#include <QPushButton>
#include <QStandardItemModel>
#include <QTemporaryDir>
#include <QTest>   // QTest::keyClick: a key press delivered the way a real one arrives, through the shortcut map
#include <QThread>
#include <QToolButton>
#include <QUrl>

#include "core/fat32_image.h"
#include "core/emulator.h"
#include "core/emulator_config.h"
#include "core/fatfs_diskio.h"
#include "core/sd_rom_extractor.h"
#include "core/sdcard_card_ops.h"
#include "core/sdcard_file_add.h"
#include "core/sdcard_file_extract.h"
#include "core/sha256.h"
#include "debug/debugger.h"
#include "core/held_files.h"
#include "core/output_files.h"
#include "gui/app_config.h"
#include "gui/main_window.h"
#include "gui/sdcard_card_model.h"
#include "gui/sdcard_manager_dialog.h"
#include "peripheral/sd_card.h"
#include "peripheral/sd_write_journal.h"
#include "platform/emulator_boot.h"
#include "platform/sdcard_manager.h"
#include "../row_id.h"
#include "../scratch_dir.h"

extern "C" {
#include "third_party/fatfs/ff.h"
#include "third_party/fatfs/diskio.h"
}

#include <sys/stat.h>   // mkfifo (SDMW-73)

#include <algorithm>
#include <chrono>
#include <thread>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

// Qt 6.12 deprecates the QPoint QDragEnterEvent/QDragMoveEvent constructors in favour of QPointF.
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
#define DRAG_POS(x, y) QPointF(x, y)
#else
#define DRAG_POS(x, y) QPoint(x, y)
#endif

namespace fs = std::filesystem;
namespace sm = sdmanager;
using jnext::dbg::ClientId;
using jnext::dbg::ClientInfo;
using jnext::dbg::ClientKind;
using jnext::dbg::Debugger;

namespace {

int g_total = 0, g_pass = 0, g_fail = 0;

void check(const char* id, const char* desc, bool ok, const std::string& detail = {})
{
    report_row_id(id);
    ++g_total;
    if (ok) {
        ++g_pass;
        std::printf("  PASS %s: %s\n", id, desc);
    } else {
        ++g_fail;
        std::printf("  FAIL %s: %s", id, desc);
        if (!detail.empty()) std::printf(" [%s]", detail.c_str());
        std::printf("\n");
    }
}

}  // namespace

#undef signals
#undef slots
#undef emit
#include "../sdcard_file_extract/sdfx_helpers.h"

namespace {

using Tree = std::map<std::string, Bytes>;

const Bytes kWotef = payload(1500, 1);
const Bytes kFileBin = payload(400, 4);
const Bytes kA = payload(700, 5);
const Bytes kB = payload(1, 6);
const Bytes kHost1 = payload(210, 71), kHost2 = payload(220, 72), kX = payload(120, 73);

bool populate(FATFS&, Pokes&)
{
    return f_mkdir("0:/GAMES") == FR_OK && fat_write("0:/GAMES/WOTEF.NEX", kWotef) && f_mkdir("0:/GAMES/SUB") == FR_OK &&
           f_mkdir("0:/MYDIR") == FR_OK && fat_write("0:/MYDIR/A.BIN", kA) && fat_write("0:/MYDIR/B.BIN", kB) &&
           f_mkdir("0:/EMPTYD") == FR_OK && fat_write("0:/FILE.BIN", kFileBin);
}

// /SHD: an earlier long entry "foo" (alias FOO~1) and a later 8.3-only "FOO". FatFs resolves the name FOO to the first, so
// the second has no spelling that opens IT: the card pane shows it and never acts on it (empty open_name).
const Bytes kD1 = payload(200, 21), kD2 = payload(210, 22);
bool populate_shadow(FATFS& fsv, Pokes& pokes)
{
    if (f_mkdir("0:/DATA") != FR_OK || f_mkdir("0:/SHD") != FR_OK || !fat_write("0:/DATA/D1.BIN", kD1) || !fat_write("0:/DATA/D2.BIN", kD2))
        return false;
    const uint32_t c1 = file_cluster("0:/DATA/D1.BIN"), c2 = file_cluster("0:/DATA/D2.BIN");
    hand_dir(fsv, dir_cluster("0:/SHD"), 2,
             {{u"foo", "FOO~1      ", 0x20, c1, static_cast<uint32_t>(kD1.size())},
              {u"", "FOO        ", 0x20, c2, static_cast<uint32_t>(kD2.size())}},
             pokes);
    return c1 != 0 && c2 != 0;
}

// A card whose names hold code page 437 bytes (FatFs's OEM encoding): /caf\x82.bin and /D\x82R/inner.bin ("\x82" is e-acute).
const Bytes kCaf = payload(333, 81);
bool populate_cp437(FATFS&, Pokes&)
{
    return fat_write("0:/caf\x82.bin", kCaf) && f_mkdir("0:/D\x82R") == FR_OK && fat_write("0:/D\x82R/inner.bin", kA) &&
           fat_write("0:/plain.bin", kB);
}

struct Img {
    std::string p;
    explicit Img(const std::string& master)
    {
        p = tmp_name("c") + ".img";
        fs::copy_file(master, p, fs::copy_options::overwrite_existing);
    }
    ~Img() { std::error_code ec; fs::remove(p, ec); }
    Img(const Img&) = delete;
    Img& operator=(const Img&) = delete;
};

fs::path fresh_dir(const std::string& stem)
{
    const fs::path d = g_dir / (stem + "-" + std::to_string(++g_n));
    fs::create_directories(d);
    return d;
}

bool on_card(const std::string& img, const std::string& path)
{
    bool ex = false, d = false;
    std::string err;
    return sdcard::cardops::stat(img, path, ex, d, err) == sdcard::FileAddStatus::Ok && ex;
}

Tree extracted(const std::string& img, const std::string& card_path)
{
    const fs::path d = fresh_dir("x");
    std::string err;
    sdcard::extract_from_image(img, card_path, d.string(), err);
    Tree t = tree_of(d);
    std::error_code ec;
    fs::remove_all(d, ec);
    return t;
}

// The machine and its backend (with a loop driver that counts cold boots).
struct Rig {
    std::unique_ptr<Emulator> emu_owner = std::make_unique<Emulator>();
    Emulator& emu = *emu_owner;
    EmulatorConfig cfg;
    std::unique_ptr<Debugger> dbg;
    int boots = 0;
    explicit Rig(bool no_sd = false, MachineType type = MachineType::ZX48K)
    {
        cfg.type = type;
        cfg.no_sdcard = no_sd;
        emu.init(cfg);
        dbg = std::make_unique<Debugger>(emu);
        jnext::dbg::LoopDriver d;
        d.cold_boot = [this]() {
            ++boots;
            emulator_frontend_cold_boot(emu, emu.config(), std::string(), ColdBootHooks{});
            return true;
        };
        dbg->set_loop_driver(d);
    }
};

// What the boxes of a dialog saw, and what to answer.
struct Boxes {
    std::vector<std::string> titles, texts;
    std::function<QMessageBox::StandardButton(const QString&)> answer = [](const QString&) { return QMessageBox::Yes; };
    std::vector<QString> names;   // answers for the text prompts, in order
    size_t next_name = 0;
    void say(const QString& n) { names = {n}; next_name = 0; }
    std::vector<std::string> trashed;
    bool trash_ok = true;
    bool boxes_shown_is_zero() const { return titles.empty(); }
    int count(const char* title_part) const
    {
        int n = 0;
        for (const auto& t : titles) if (t.find(title_part) != std::string::npos) ++n;
        return n;
    }
};

void wire(SdManagerDialog& d, Boxes& b)
{
    d.stop_polling_for_test();
    d.set_box_hook_for_test([&b](const QString& title, const QString& text, QMessageBox::StandardButtons) {
        b.titles.push_back(title.toStdString());
        b.texts.push_back(text.toStdString());
        return b.answer(title);
    });
    d.set_text_hook_for_test([&b](const QString&, const QString&, const QString&) -> std::optional<QString> {
        if (b.next_name >= b.names.size()) return std::nullopt;
        return b.names[b.next_name++];
    });
    d.set_trash_hook_for_test([&b](const QString& path, QString& err) {
        b.trashed.push_back(path.toStdString());
        if (!b.trash_ok) { err = QStringLiteral("no trash here"); return false; }
        std::error_code ec;
        fs::remove_all(path.toStdString(), ec);
        return !ec;
    });
}

void pump_until(const std::function<bool()>& done, int ms = 5000)
{
    QElapsedTimer t;
    t.start();
    while (!done() && t.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
    QCoreApplication::processEvents();
}

template <class T> T* child(QObject& o, const char* name) { return o.findChild<T*>(QString::fromLatin1(name)); }

// The host pane: wait for the directory to be read, then select the named entries.
void select_host(SdManagerDialog& d, const std::vector<std::string>& paths)
{
    auto* view = child<QListView>(d, "host_view");
    auto* model = qobject_cast<SdHostModel*>(view->model());
    pump_until([&] { return model->rowCount() > (model->has_up_row() ? 1 : 0); });
    view->selectionModel()->clearSelection();
    for (const std::string& p : paths) {
        const QModelIndex i = model->index_of_path(QString::fromStdString(p));
        view->selectionModel()->select(i, QItemSelectionModel::Select | QItemSelectionModel::Rows);
    }
}

void select_card(SdManagerDialog& d, const std::vector<std::string>& names)
{
    auto* view = child<QListView>(d, "card_view");
    auto* model = qobject_cast<SdCardModel*>(view->model());
    view->selectionModel()->clearSelection();
    for (int r = 0; r < model->rowCount(); ++r) {
        const std::string n = model->index(r, 0).data(Qt::DisplayRole).toString().toStdString();
        if (std::find(names.begin(), names.end(), n) != names.end())
            view->selectionModel()->select(model->index(r, 0), QItemSelectionModel::Select);
    }
}

std::vector<std::string> card_names(SdManagerDialog& d)
{
    auto* model = qobject_cast<SdCardModel*>(child<QListView>(d, "card_view")->model());
    std::vector<std::string> v;
    for (int r = 0; r < model->rowCount(); ++r) v.push_back(model->index(r, 0).data(Qt::DisplayRole).toString().toStdString());
    return v;
}

// Double-click the card pane's folder `name`, and its up row (row 0 of every folder but the root).
void enter_card(SdManagerDialog& d, const char* name)
{
    auto* view = child<QListView>(d, "card_view");
    auto* model = qobject_cast<SdCardModel*>(view->model());
    for (int r = 0; r < model->rowCount(); ++r)
        if (model->index(r, 0).data().toString() == name) { Q_EMIT view->doubleClicked(model->index(r, 0)); return; }
}
void up_card(SdManagerDialog& d)
{
    auto* view = child<QListView>(d, "card_view");
    Q_EMIT view->doubleClicked(view->model()->index(0, 0));
}
void up_host(SdManagerDialog& d)
{
    auto* view = child<QListView>(d, "host_view");
    Q_EMIT view->doubleClicked(view->model()->index(0, 0));
}

bool has(const std::vector<std::string>& v, const std::string& n) { return std::find(v.begin(), v.end(), n) != v.end(); }

sm::Remembered none_remembered() { return {}; }

QMimeData* uri_list(const std::vector<std::string>& paths)
{
    auto* m = new QMimeData;
    QList<QUrl> urls;
    for (const std::string& p : paths) urls << QUrl::fromLocalFile(QString::fromStdString(p));
    m->setUrls(urls);
    return m;
}

QMimeData* card_mime(const std::string& image, const std::vector<std::string>& paths)
{
    auto* m = new QMimeData;
    QStringList l;
    for (const std::string& p : paths) l << QString::fromStdString(p);
    m->setData(QString::fromLatin1(SdCardModel::kMime), SdCardModel::encode_items(QString::fromStdString(image), l));
    return m;
}

}  // namespace

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QTemporaryDir cfg_dir;
    if (!cfg_dir.isValid()) { std::printf("  FAIL SDMW-00: no scratch directory\nTotal:    0  Passed:    0  Failed:    1  Skipped:    0\n"); return 1; }
    qputenv("JNEXT_CONFIG_DIR", cfg_dir.path().toUtf8());
    QApplication app(argc, argv);
    g_dir = make_scratch_dir("sdmw");
    sd_write_journal::forget_all_for_test();

    const std::string G = tmp_name("general") + ".img";
    const int gt = make_card(G, kLba, kFat32Sectors, FM_FAT32, 512, 0, 0x0C, populate);
    const std::string F16 = tmp_name("fat16") + ".img";
    const int t16 = make_card(F16, kLba, kFat16Sectors, FM_FAT, 512, 512, 0x06, [&](FATFS&, Pokes&) {
        return f_mkdir("0:/GAMES") == FR_OK && fat_write("0:/GAMES/WOTEF.NEX", kWotef);
    });
    const std::string sha_g = sha_file(G);
    const fs::path host = g_dir / "host";
    fs::create_directories(host);
    write_host_file(host / "h1.bin", kHost1);
    write_host_file(host / "h2.bin", kHost2);

    // SDMW-01
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d, b);
        d.show();
        auto* card = child<QListView>(d, "card_view");
        auto* hostv = child<QListView>(d, "host_view");
        const bool left = card && hostv && card->mapTo(&d, QPoint(0, 0)).x() < hostv->mapTo(&d, QPoint(0, 0)).x();
        const bool models = card && hostv && qobject_cast<SdCardModel*>(card->model()) && qobject_cast<SdHostModel*>(hostv->model());
        // the icon view is gone: both panes are lists, and nothing offers another mode, and the old Up buttons are gone too
        const bool list_only = card->viewMode() == QListView::ListMode && hostv->viewMode() == QListView::ListMode &&
                               !d.findChild<QToolButton*>(QStringLiteral("card_mode_button")) && !d.findChild<QToolButton*>(QStringLiteral("host_mode_button")) &&
                               !d.findChild<QToolButton*>(QStringLiteral("card_up")) && !d.findChild<QToolButton*>(QStringLiteral("host_up"));
        const char* names[] = {"card_copy", "card_rename", "card_delete", "card_new_folder", "host_copy", "host_rename", "host_delete", "host_new_folder"};
        bool actions = true;
        for (const char* n : names) actions = actions && d.findChild<QAction*>(QString::fromLatin1(n)) != nullptr;
        check("SDMW-01", "two panes, the card left and the host right, each a native list view (SdCardModel, SdHostModel over QFileSystemModel), list only (no icon view, no Up button); each pane has Copy, Rename, Delete and New Folder actions",
              left && models && list_only && actions, "left=" + std::to_string(left));
    }
    // SDMW-02
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d, b);
        const std::vector<std::string> root = card_names(d);
        const bool listed = has(root, "GAMES") && has(root, "MYDIR") && has(root, "FILE.BIN") && root.size() == 4 &&
                            root.front() == "EMPTYD";   // directories first, then by name
        auto* card = child<QListView>(d, "card_view");
        auto* model = qobject_cast<SdCardModel*>(card->model());
        int games = -1;
        for (int r = 0; r < model->rowCount(); ++r) if (model->index(r, 0).data().toString() == "GAMES") games = r;
        Q_EMIT card->doubleClicked(model->index(games, 0));
        const bool entered = d.card_dir() == "/GAMES" && has(card_names(d), "WOTEF.NEX") && has(card_names(d), "SUB");
        up_card(d);
        const bool up = d.card_dir() == "/";
        auto* hostv = child<QListView>(d, "host_view");
        auto* hmodel = qobject_cast<SdHostModel*>(hostv->model());
        pump_until([&] { return hmodel->rowCount() >= 3; });
        // the host folder holds two entries and the up row
        const bool host_ok = d.host_dir() == QString::fromStdString(host.string()) && hmodel->rowCount() == 3 &&
                             !hmodel->source()->index(hmodel->source()->rootPath()).data(Qt::DecorationRole).isNull();
        const bool icons = !model->index(games, 0).data(Qt::DecorationRole).value<QIcon>().isNull();
        check("SDMW-02", "the card pane lists the fixture root (directories first, then by name), a double-click enters a folder and the up row returns; the host pane is a QFileSystemModel at the resolved folder; entries carry the platform's generic icons",
              listed && entered && up && host_ok && icons, "root=" + std::to_string(root.size()));
    }
    // SDMW-03
    {
        Img a(G), c(F16);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d, b);
        auto* combo = child<QComboBox>(d, "slot_combo");
        auto* im = qobject_cast<QStandardItemModel*>(combo->model());
        const bool two = combo->count() == 2;
        const bool empty_disabled = im && !im->item(1)->isEnabled() && im->item(0)->isEnabled();
        rig.emu.sd_card2().mount(c.p, false);
        d.check_card_change();   // the machine has a second card now
        const bool enabled_now = im && im->item(1)->isEnabled();   // the selector follows the machine, not only the shown slot
        rig.emu.sd_card2().unmount();   // and it goes away again: the selector follows
        d.check_card_change();
        const bool disabled_again = im && !im->item(1)->isEnabled();
        rig.emu.sd_card2().mount(c.p, false);
        d.check_card_change();
        combo->setCurrentIndex(1);
        const bool second = d.slot() == 1 && d.card_dir() == "/" && has(card_names(d), "GAMES") && card_names(d).size() == 1;
        check("SDMW-03", "the selector lists the two slots only (an empty one disabled, and the selector follows a card that appears or goes away); choosing the second slot lists the second card at its root",
              two && empty_disabled && enabled_now && disabled_again && second, "slot=" + std::to_string(d.slot()));
    }
    // SDMW-41, SDMW-42, SDMW-43 (owner change: the selector names the slots "SD Card 1: <file>" / "SD Card 2: <empty>")
    {
        Img a(G), c(F16), c2(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d, b);
        auto* combo = child<QComboBox>(d, "slot_combo");
        const QString name_a = QString::fromStdString(fs::path(a.p).filename().string());
        const QString path_a = QDir::toNativeSeparators(QString::fromStdString(a.p));
        check("SDMW-41", "a mounted slot reads 'SD Card N: <image file name>' (numbered from 1) and its tooltip is the image's full path",
              combo->itemText(0) == QStringLiteral("SD Card 1: ") + name_a && combo->itemData(0, Qt::ToolTipRole).toString() == path_a,
              combo->itemText(0).toStdString() + " | " + combo->itemData(0, Qt::ToolTipRole).toString().toStdString());
        check("SDMW-42", "an empty slot reads 'SD Card 2: <empty>' and is disabled",
              combo->itemText(1) == QStringLiteral("SD Card 2: <empty>") && combo->itemData(1, Qt::ToolTipRole).toString().isEmpty() &&
                  !qobject_cast<QStandardItemModel*>(combo->model())->item(1)->isEnabled(),
              combo->itemText(1).toStdString());
        rig.emu.sd_card2().mount(c.p, false);
        d.check_card_change();
        const bool second = combo->itemText(1) == QStringLiteral("SD Card 2: ") + QString::fromStdString(fs::path(c.p).filename().string()) &&
                            combo->itemData(1, Qt::ToolTipRole).toString() == QDir::toNativeSeparators(QString::fromStdString(c.p));
        rig.emu.sd_card2().unmount();
        d.check_card_change();
        const bool gone = combo->itemText(1) == QStringLiteral("SD Card 2: <empty>");
        rig.emu.sd_card().unmount();
        rig.emu.sd_card().mount(c2.p, false);   // slot 1's card is replaced by another file
        d.check_card_change();
        const bool replaced = combo->itemText(0) == QStringLiteral("SD Card 1: ") + QString::fromStdString(fs::path(c2.p).filename().string()) &&
                              combo->itemData(0, Qt::ToolTipRole).toString() == QDir::toNativeSeparators(QString::fromStdString(c2.p));
        check("SDMW-43", "the labels follow the machine while the window is open: a card inserted in the other slot, ejected again, and the shown slot's image replaced by another file",
              second && gone && replaced, std::to_string(second) + std::to_string(gone) + std::to_string(replaced));
    }
    // SDMW-04
    {
        auto state = [&](SdManagerDialog& d, bool& forced, bool& greyed, std::string& tip) {
            auto* ro = child<QCheckBox>(d, "read_only_box");
            forced = ro->isChecked();
            greyed = !ro->isEnabled();
            tip = ro->toolTip().toStdString();
        };
        auto writes_off = [&](SdManagerDialog& d) {
            const char* names[] = {"card_rename", "card_delete", "card_new_folder", "host_copy"};
            bool off = !child<QPushButton>(d, "copy_to_card")->isEnabled();
            for (const char* n : names) off = off && !d.findChild<QAction*>(QString::fromLatin1(n))->isEnabled();
            return off;
        };
        // a writable card: the box is off and enabled; ticking it disables the writing actions and refuses a drop
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d, b);
        select_host(d, {(host / "h1.bin").string()});
        bool f0, g0; std::string t0;
        state(d, f0, g0, t0);
        const bool plain = !f0 && !g0 && child<QPushButton>(d, "copy_to_card")->isEnabled();
        child<QCheckBox>(d, "read_only_box")->setChecked(true);
        const bool ticked = writes_off(d);
        std::unique_ptr<QMimeData> m(uri_list({(host / "h1.bin").string()}));
        const bool refused = !d.drop_on_card(*m, false) && sha_file(a.p) == sha_g;
        // a FAT16 card
        Img f(F16);
        Rig rig2;
        rig2.emu.sd_card().mount(f.p, false);
        SdManagerDialog d2(rig2.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d2, b);
        bool f1, g1; std::string t1;
        state(d2, f1, g1, t1);
        const bool fat16 = f1 && g1 && t1.find("first FAT32 partition") != std::string::npos && writes_off(d2);
        // --sdcard-readonly
        Img w(G);
        Rig rig3;
        rig3.emu.sd_card().mount(w.p, true);
        SdManagerDialog d3(rig3.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d3, b);
        bool f2, g2; std::string t2;
        state(d3, f2, g2, t2);
        const bool wp = f2 && g2 && t2.find("--sdcard-readonly") != std::string::npos && writes_off(d3);
        // while an RZX records
        Img r(G);
        Rig rig4;
        rig4.emu.sd_card().mount(r.p, false);
        rig4.emu.start_rzx_recording((g_dir / "w04.rzx").string());
        SdManagerDialog d4(rig4.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d4, b);
        bool f3, g3; std::string t3;
        state(d4, f3, g3, t3);
        const bool rzx = f3 && g3 && t3.find("RZX") != std::string::npos && writes_off(d4);
        check("SDMW-04", "a writable card has an enabled, unticked Read-only box; ticking it disables every card-writing action and refuses a drop on the card; the box is FORCED on and greyed, with the reason, for a FAT16 card, for --sdcard-readonly and while an RZX records",
              plain && ticked && refused && fat16 && wp && rzx,
              std::to_string(plain) + std::to_string(ticked) + std::to_string(refused) + std::to_string(fat16) + std::to_string(wp) + std::to_string(rzx));
    }
    // SDMW-05
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d, b);
        select_host(d, {(host / "h1.bin").string(), (host / "h2.bin").string()});
        child<QPushButton>(d, "copy_to_card")->click();
        const bool first = on_card(a.p, "/h1.bin") && on_card(a.p, "/h2.bin") && b.count("Change the SD card") == 0;
        const bool refreshed = has(card_names(d), "h1.bin") && has(card_names(d), "h2.bin");
        select_host(d, {(host / "h1.bin").string()});
        child<QPushButton>(d, "copy_to_card")->click();   // exists now: asks to replace, and nothing else
        const bool once = b.count("Change the SD card") == 0 && b.count("Already exists") == 1;
        check("SDMW-05", "'< Copy' copies the host selection onto the card: no question about changing the card is asked, the card pane shows the new files, and an existing one asks",
              first && refreshed && once && extracted(a.p, "/h1.bin") == Tree{{"h1.bin", kHost1}},
              "first=" + std::to_string(first) + " refreshed=" + std::to_string(refreshed) + " once=" + std::to_string(once));
    }
    // SDMW-06
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        const fs::path out = fresh_dir("drop-out");
        SdManagerDialog d(rig.emu, sm::Remembered{{}, {}, out.string()}, QString::fromStdString(host.string()));
        wire(d, b);
        std::unique_ptr<QMimeData> m1(card_mime(a.p, {"/GAMES/WOTEF.NEX"}));
        const bool copy = d.drop_on_host(*m1, false) && read_host_file(out / "WOTEF.NEX") == kWotef && on_card(a.p, "/GAMES/WOTEF.NEX") &&
                          b.count("Change the SD card") == 0;
        std::unique_ptr<QMimeData> m2(card_mime(a.p, {"/FILE.BIN"}));
        const bool move = d.drop_on_host(*m2, true) && read_host_file(out / "FILE.BIN") == kFileBin && !on_card(a.p, "/FILE.BIN") &&
                          b.count("Change the SD card") == 0;
        // a drop from another card is refused
        std::unique_ptr<QMimeData> m3(card_mime((g_dir / "other.img").string(), {"/MYDIR"}));
        const bool foreign = !d.drop_on_host(*m3, false) && !fs::exists(out / "MYDIR");
        // host files onto the card: a copy, and with Shift a move (the original goes to the trash)
        const fs::path src = fresh_dir("drop-src");
        write_host_file(src / "c1.bin", kHost1);
        write_host_file(src / "c2.bin", kHost2);
        std::unique_ptr<QMimeData> m4(uri_list({(src / "c1.bin").string()}));
        const bool to_card = d.drop_on_card(*m4, false) && on_card(a.p, "/c1.bin") && fs::exists(src / "c1.bin");
        std::unique_ptr<QMimeData> m5(uri_list({(src / "c2.bin").string()}));
        const bool to_card_move = d.drop_on_card(*m5, true) && on_card(a.p, "/c2.bin") && !fs::exists(src / "c2.bin") &&
                                  b.trashed.size() == 1 && b.trashed[0] == (src / "c2.bin").string();
        check("SDMW-06", "a drop of the card's items on the host pane copies them (the card is not changed), with Shift it moves (the card source is removed, with no question about changing the card); a drop from another card is refused; local files dropped on the card pane are copied, with Shift moved (the original to the trash)",
              copy && move && foreign && to_card && to_card_move,
              std::to_string(copy) + std::to_string(move) + std::to_string(foreign) + std::to_string(to_card) + std::to_string(to_card_move));
    }
    // SDMW-07
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        const fs::path hd = fresh_dir("del");
        write_host_file(hd / "d1.bin", kHost1);
        SdManagerDialog d(rig.emu, sm::Remembered{{}, {}, hd.string()}, QString::fromStdString(host.string()));
        wire(d, b);
        select_card(d, {"FILE.BIN"});
        b.answer = [](const QString& t) { return t.contains("Delete") ? QMessageBox::No : QMessageBox::Yes; };
        d.findChild<QAction*>("card_delete")->trigger();
        const bool declined = on_card(a.p, "/FILE.BIN") && sha_file(a.p) == sha_g;
        b.answer = [](const QString&) { return QMessageBox::Yes; };
        d.findChild<QAction*>("card_delete")->trigger();
        const bool card_gone = !on_card(a.p, "/FILE.BIN") && !has(card_names(d), "FILE.BIN");
        select_host(d, {(hd / "d1.bin").string()});
        d.findChild<QAction*>("host_delete")->trigger();
        const bool host_trashed = b.trashed.size() == 1 && b.trashed[0] == (hd / "d1.bin").string() && !fs::exists(hd / "d1.bin");
        check("SDMW-07", "Delete asks: No changes nothing; Yes on the card removes it permanently, and on the host sends it to the trash",
              declined && card_gone && host_trashed,
              std::to_string(declined) + std::to_string(card_gone) + std::to_string(host_trashed));
    }
    // SDMW-08
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        const fs::path hd = fresh_dir("ren");
        write_host_file(hd / "r1.bin", kHost1);
        write_host_file(hd / "r2.bin", kHost2);
        SdManagerDialog d(rig.emu, sm::Remembered{{}, {}, hd.string()}, QString::fromStdString(host.string()));
        wire(d, b);
        select_card(d, {"FILE.BIN"});
        b.say(QStringLiteral("RENAMED.BIN"));
        d.findChild<QAction*>("card_rename")->trigger();
        const bool card_ok = on_card(a.p, "/RENAMED.BIN") && !on_card(a.p, "/FILE.BIN") && has(card_names(d), "RENAMED.BIN");
        select_card(d, {"RENAMED.BIN"});
        b.say(QStringLiteral("MYDIR"));
        d.findChild<QAction*>("card_rename")->trigger();   // an existing name: refused, never overwritten
        const bool card_refused = on_card(a.p, "/RENAMED.BIN") && on_card(a.p, "/MYDIR/A.BIN");
        select_host(d, {(hd / "r1.bin").string()});
        b.say(QStringLiteral("r1b.bin"));
        d.findChild<QAction*>("host_rename")->trigger();
        const bool host_ok = fs::exists(hd / "r1b.bin") && !fs::exists(hd / "r1.bin");
        select_host(d, {(hd / "r1b.bin").string()});
        b.say(QStringLiteral("r2.bin"));
        d.findChild<QAction*>("host_rename")->trigger();
        const bool host_refused = fs::exists(hd / "r1b.bin") && read_host_file(hd / "r2.bin") == kHost2;
        check("SDMW-08", "Rename on the card and on the host; a name that exists is refused on both sides and nothing is overwritten",
              card_ok && card_refused && host_ok && host_refused,
              std::to_string(card_ok) + std::to_string(card_refused) + std::to_string(host_ok) + std::to_string(host_refused));
    }
    // SDMW-09
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        const fs::path hd = fresh_dir("rem9");
        fs::create_directories(hd / "sub");
        sm::Remembered saved;
        {
            SdManagerDialog d(rig.emu, sm::Remembered{{}, {}, (hd / "sub").string()}, QString::fromStdString(host.string()));
            wire(d, b);
            auto* card = child<QListView>(d, "card_view");
            auto* model = qobject_cast<SdCardModel*>(card->model());
            int games = -1;
            for (int r = 0; r < model->rowCount(); ++r) if (model->index(r, 0).data().toString() == "GAMES") games = r;
            Q_EMIT card->doubleClicked(model->index(games, 0));
            saved = d.remembered();
        }
        SdManagerDialog again(rig.emu, saved, QString::fromStdString(host.string()));
        wire(again, b);
        check("SDMW-09", "close and reopen in-process: the same card, card folder and host folder",
              saved.card_image == a.p && again.slot() == 0 && again.card_dir() == "/GAMES" && again.host_dir() == QString::fromStdString((hd / "sub").string()) &&
                  b.titles.empty(),
              again.card_dir().toStdString());
    }
    // SDMW-10
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        const fs::path hd = fresh_dir("rem10");
        const QString ini = QString::fromStdString((g_dir / "restart.conf").string());
        {
            SdManagerDialog d(rig.emu, sm::Remembered{{}, {}, hd.string()}, QString::fromStdString(host.string()));
            wire(d, b);
            AppConfig cfg(ini);
            cfg.load();
            const sm::Remembered r = d.remembered();
            cfg.data().sdmanager_card = QString::fromStdString(r.card_image);
            cfg.data().sdmanager_card_dir = QString::fromStdString(r.card_dir);
            cfg.data().sdmanager_host_dir = QString::fromStdString(r.host_dir);
            cfg.save();
        }
        AppConfig cfg2(ini);   // "a second run": a new AppConfig over the same file
        cfg2.load();
        sm::Remembered r2;
        r2.card_image = cfg2.data().sdmanager_card.toStdString();
        r2.card_dir = cfg2.data().sdmanager_card_dir.toStdString();
        r2.host_dir = cfg2.data().sdmanager_host_dir.toStdString();
        SdManagerDialog d2(rig.emu, r2, QString::fromStdString(host.string()));
        wire(d2, b);
        check("SDMW-10", "restart: a second AppConfig over the same file gives the window the same card, card folder and host folder",
              d2.slot() == 0 && d2.card_dir() == "/" && d2.host_dir() == QString::fromStdString(hd.string()) && r2.card_image == a.p,
              r2.card_image + "|" + r2.host_dir);
    }
    // SDMW-11
    {
        Img a(G), c(F16);
        Rig rig;
        rig.emu.sd_card2().mount(c.p, false);   // only slot 1 holds a card now; the remembered card (slot 0's) is gone
        Boxes b;
        const fs::path base = fresh_dir("rem11");
        fs::create_directories(base / "a" / "b");
        sm::Remembered gone;
        gone.card_image = a.p;
        gone.card_dir = sm::encode_card_dir("/GAMES/SUB");
        gone.host_dir = (base / "a" / "b" / "c").string();   // the leaf does not exist
        SdManagerDialog d(rig.emu, gone, QString::fromStdString(host.string()));
        wire(d, b);
        const bool emulator_wins = d.slot() == 1 && d.card_dir() == "/" && has(card_names(d), "GAMES");
        const bool host_parent = d.host_dir() == QString::fromStdString((base / "a" / "b").string());
        // the remembered card is mounted but the folder is gone: the ROOT, not the nearest parent
        Img a2(G);
        Rig rig2;
        rig2.emu.sd_card().mount(a2.p, false);
        sm::Remembered stale;
        stale.card_image = a2.p;
        stale.card_dir = sm::encode_card_dir("/GAMES/NOPE/DEEP");
        SdManagerDialog d2(rig2.emu, stale, QString::fromStdString(host.string()));
        wire(d2, b);
        check("SDMW-11", "remembered state that disagrees with the emulator: a card that is not mounted gives the mounted one at its ROOT, a vanished card folder gives the root (no nearest parent), a vanished host folder gives its nearest existing parent; no message box is shown",
              emulator_wins && host_parent && d2.slot() == 0 && d2.card_dir() == "/" && b.titles.empty(),
              std::to_string(emulator_wins) + std::to_string(host_parent) + d2.card_dir().toStdString());
    }
    // SDMW-12
    {
        Img a(G), c(G), e(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, sm::Remembered{a.p, sm::encode_card_dir("/GAMES"), {}}, QString::fromStdString(host.string()));
        wire(d, b);
        const bool opened_in = d.card_dir() == "/GAMES";
        const bool quiet = !d.check_card_change();   // nothing changed: nothing happens
        // another jnext thread (a remote debugger) puts a different card in the slot
        rig.emu.sd_card().unmount();
        rig.emu.sd_card().mount(c.p, false);
        const bool reset = d.check_card_change() && d.slot() == 0 && d.card_dir() == "/" && d.remembered().card_image == c.p && has(card_names(d), "MYDIR");
        // an operation before the poll fires also notices, shows the truth and does not act on the stale view
        rig.emu.sd_card().unmount();
        rig.emu.sd_card().mount(e.p, false);
        select_card(d, {"GAMES"});
        const std::string before = sha_file(e.p);
        d.findChild<QAction*>("card_delete")->trigger();
        const bool stale_refused = sha_file(e.p) == before && d.card_dir() == "/" && has(card_names(d), "MYDIR") && b.texts.back().find("changed") != std::string::npos;
        // the card is ejected
        rig.emu.sd_card().unmount();
        const bool ejected = d.check_card_change() && d.slot() == -1 && card_names(d).empty();
        check("SDMW-12", "a card change while the window is open resets the card view to the new card's ROOT; an operation aimed at a stale view notices first and acts on nothing; an ejected card leaves an empty pane",
              opened_in && quiet && reset && stale_refused && ejected,
              std::to_string(opened_in) + std::to_string(quiet) + std::to_string(reset) + std::to_string(stale_refused) + std::to_string(ejected));
    }
    // SDMW-13
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        const fs::path hd = fresh_dir("nf");
        SdManagerDialog d(rig.emu, sm::Remembered{{}, {}, hd.string()}, QString::fromStdString(host.string()));
        wire(d, b);
        b.say(QStringLiteral("NEWDIR"));
        d.findChild<QAction*>("card_new_folder")->trigger();
        const bool card_ok = on_card(a.p, "/NEWDIR") && has(card_names(d), "NEWDIR") && b.count("Change the SD card") == 0;
        b.say(QStringLiteral("hostnew"));
        d.findChild<QAction*>("host_new_folder")->trigger();
        const bool host_ok = fs::is_directory(hd / "hostnew");
        b.say(QStringLiteral("NEWDIR"));
        d.findChild<QAction*>("card_new_folder")->trigger();   // exists: refused, reported
        const bool refused = b.texts.back().find("already exists") != std::string::npos;
        check("SDMW-13", "New Folder in both panes, and an existing name is refused with the reason",
              card_ok && host_ok && refused, std::to_string(card_ok) + std::to_string(host_ok) + std::to_string(refused));
    }
    // SDMW-44 (replaces SDMW-14: there is no question before a change any more)
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        const fs::path out = fresh_dir("noq-out");
        write_host_file(out / "h1.bin", kHost1);
        SdManagerDialog d(rig.emu, sm::Remembered{{}, {}, out.string()}, QString::fromStdString(host.string()));
        wire(d, b);
        d.show();
        select_host(d, {(out / "h1.bin").string()});
        child<QPushButton>(d, "copy_to_card")->click();                                   // copy onto the card
        const bool copied = on_card(a.p, "/h1.bin");
        select_card(d, {"h1.bin"});
        b.say(QStringLiteral("h1-renamed.bin"));
        d.findChild<QAction*>("card_rename")->trigger();                                  // rename on the card
        const bool renamed = on_card(a.p, "/h1-renamed.bin") && !on_card(a.p, "/h1.bin");
        b.say(QStringLiteral("NEWD"));
        d.findChild<QAction*>("card_new_folder")->trigger();                              // New Folder on the card
        const bool made = on_card(a.p, "/NEWD");
        std::unique_ptr<QMimeData> mv(card_mime(a.p, {"/FILE.BIN"}));
        const bool moved = d.drop_on_host(*mv, true) && !on_card(a.p, "/FILE.BIN");       // move off the card
        select_card(d, {"h1-renamed.bin"});
        d.findChild<QAction*>("card_delete")->trigger();                                  // delete on the card (asks "Delete")
        const bool deleted = !on_card(a.p, "/h1-renamed.bin");
        const bool no_question = b.count("Change the SD card") == 0;
        const bool note = d.findChild<QLabel*>("card_note") && d.findChild<QLabel*>("card_note")->isVisible() &&
                          d.findChild<QLabel*>("card_note")->text() ==
                              QStringLiteral("The machine sees a change when it next reads the folder. Do not change files a running program is using.");
        // with a writes file bound the note names it
        Img w(G);
        const std::string jf = (fresh_dir("noq-j") / "w.sdw").string();
        sd_write_journal::Binding bd;
        bd.bytes = fs::file_size(w.p);
        bd.sha256.fill(0x1D);
        std::string why;
        sd_write_journal::bind(w.p, jf, bd, false, why);
        Rig rig2;
        rig2.emu.sd_card().mount(w.p, false);
        SdManagerDialog d2(rig2.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d2, b);
        const QString note2 = d2.findChild<QLabel*>("card_note")->text();
        const bool names_file = note2.contains(QStringLiteral("when it next reads the folder")) && note2.contains(QDir::toNativeSeparators(QString::fromStdString(jf)));
        sd_write_journal::forget_image(w.p);
        check("SDMW-44", "copy, rename, New Folder, move and delete on the card ask no 'Change the SD card?' question (only the delete's own confirmation); the permanent note is shown; with a writes file bound the note names the file",
              copied && renamed && made && moved && deleted && no_question && note && names_file,
              std::string(copied ? "1" : "0") + (renamed ? "1" : "0") + (made ? "1" : "0") + (moved ? "1" : "0") + (deleted ? "1" : "0") +
                  (no_question ? "1" : "0") + (note ? "1" : "0") + (names_file ? "1" : "0"));
    }
    // SDMW-15
    {
        // opening the window and changing the card leave the machine alone: it keeps running (frames advance while the
        // window is open), is never paused, and ends the visit with no cold boot and no reset request
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        rig.emu.run_frame();
        const uint32_t f0 = rig.dbg->state().frame;
        bool never_paused = !rig.dbg->state().paused;
        {
            SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
            wire(d, b);
            never_paused = never_paused && !rig.dbg->state().paused;
            enter_card(d, "GAMES");   // browsing
            rig.emu.run_frame();
            select_host(d, {(host / "h1.bin").string()});
            child<QPushButton>(d, "copy_to_card")->click();   // changing the card
            never_paused = never_paused && !rig.dbg->state().paused;
            for (int i = 0; i < 3; ++i) rig.emu.run_frame();
        }
        const bool advanced = rig.dbg->state().frame > f0;
        check("SDMW-15", "opening the window never pauses the machine: frames advance while it is open, a visit that browsed and then changed the card ends with zero cold boots and no reset requested, and the machine is never paused",
              never_paused && advanced && on_card(a.p, "/GAMES/h1.bin") && rig.boots == 0 && !rig.emu.take_hard_reset_request(),
              "boots=" + std::to_string(rig.boots));
    }
    // SDMW-16
    {
        // the held list is read at EACH operation: a recording that starts while the window is open is protected
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        const fs::path hd = fresh_dir("held");
        SdManagerDialog d(rig.emu, sm::Remembered{{}, {}, hd.string()}, QString::fromStdString(host.string()));
        wire(d, b);
        const std::string rzx = (hd / "late.rzx").string();
        write_host_file(hd / "late.rzx", kX);
        rig.emu.start_rzx_recording(rzx);   // started AFTER the window opened
        select_host(d, {rzx});
        d.findChild<QAction*>("host_delete")->trigger();
        const bool late = fs::exists(rzx) && b.trashed.empty() && b.texts.back().find("emulator is using") != std::string::npos;
        // the mounted image itself, and renaming a held file
        const fs::path imgdir = fs::path(a.p).parent_path();
        sm::Remembered at_img;
        at_img.host_dir = imgdir.string();
        SdManagerDialog d2(rig.emu, at_img, QString::fromStdString(host.string()));
        wire(d2, b);
        select_host(d2, {a.p});
        d2.findChild<QAction*>("host_delete")->trigger();
        b.say(QStringLiteral("renamed.img"));
        d2.findChild<QAction*>("host_rename")->trigger();
        const bool image = fs::exists(a.p) && b.trashed.empty() && !fs::exists(imgdir / "renamed.img");
        check("SDMW-16", "the held list is read at each operation: a recording started after the window opened is protected from Delete, and the mounted image can be neither deleted nor renamed",
              late && image, std::to_string(late) + std::to_string(image));
    }
    // SDMW-17
    {
        // a card entry that cannot be addressed is shown but never acted on; and a model's drag payload round-trips hostile names
        const std::string weird = "/ESC/a\nb%41";
        const QByteArray enc = SdCardModel::encode_items(QStringLiteral("/tmp/x y.img"), QStringList{QString::fromStdString(weird), QStringLiteral("/GAMES")});
        QString img;
        QStringList paths;
        const bool round = SdCardModel::decode_items(enc, img, paths) && img == QLatin1String("/tmp/x y.img") && paths.size() == 2 &&
                           paths[0].toStdString() == weird && enc.count('\n') == 2;
        QString i2;
        QStringList p2;
        const bool malformed = !SdCardModel::decode_items(QByteArray("%ZZ\n/a"), i2, p2) && !SdCardModel::decode_items(QByteArray("only-one-line"), i2, p2);
        const bool nav = SdCardModel::parent_path(QStringLiteral("/A/B")) == QLatin1String("/A") && SdCardModel::parent_path(QStringLiteral("/A")) == QLatin1String("/") &&
                         SdCardModel::parent_path(QStringLiteral("/")) == QLatin1String("/") && SdCardModel::child_path(QStringLiteral("/"), QStringLiteral("X")) == QLatin1String("/X");
        check("SDMW-17", "the drag payload is %XX-escaped line by line, so a name with a newline or a percent round-trips, a malformed payload is refused, and parent/child paths compose",
              round && malformed && nav, std::to_string(round) + std::to_string(malformed) + std::to_string(nav));
    }

    // SDMW-19
    {
        const std::string S = tmp_name("shadow") + ".img";
        const int st = make_card(S, kLba, kFat32Sectors, FM_FAT32, 512, 0, 0x0C, populate_shadow);
        Rig rig;
        rig.emu.sd_card().mount(S, false);
        Boxes b;
        const fs::path out = fresh_dir("shadow-out");
        const std::string sha = sha_file(S);
        SdManagerDialog d(rig.emu, sm::Remembered{S, sm::encode_card_dir("/SHD"), out.string()},
                          QString::fromStdString(host.string()));
        wire(d, b);
        auto* model = qobject_cast<SdCardModel*>(child<QListView>(d, "card_view")->model());
        int addressable = 0, shown = 0;
        for (int r = 0; r < model->rowCount(); ++r) {
            if (model->is_up_row(r)) continue;   // the up row is not an entry of the card
            ++shown;
            if (!model->path_of(r).isEmpty()) ++addressable;
        }
        select_card(d, {"FOO", "foo"});
        child<QPushButton>(d, "copy_to_host")->click();
        const Tree got = tree_of(out);
        const bool copy_one = shown == 2 && addressable == 1 && got.size() == 1 && got.count("foo") && got.at("foo") == kD1;
        // only the unaddressable entry selected: nothing to act on
        select_card(d, {"FOO"});
        d.findChild<QAction*>("card_delete")->trigger();
        d.findChild<QAction*>("card_rename")->trigger();
        const bool nothing = sha_file(S) == sha && b.count("Delete") == 0;
        check("SDMW-19", "an entry no spelling can open (a shadowed 8.3 FOO behind a long foo) is listed but has no path: a copy of both copies only the addressable one, and Delete or Rename aimed at it acts on nothing (the card is byte-identical)",
              st == FS_FAT32 && copy_one && nothing, std::to_string(shown) + std::to_string(addressable) + std::to_string(copy_one) + std::to_string(nothing));
    }
    // SDMW-20
    {
        // F1: a card entry whose name holds a code page 437 byte can be copied, renamed and deleted
        const std::string K = tmp_name("cp437") + ".img";
        const int kt = make_card(K, kLba, kFat32Sectors, FM_FAT32, 512, 0, 0x0C, populate_cp437);
        Rig rig;
        rig.emu.sd_card().mount(K, false);
        Boxes b;
        const fs::path out = fresh_dir("cp-out");
        SdManagerDialog d(rig.emu, sm::Remembered{{}, {}, out.string()}, QString::fromStdString(host.string()));
        wire(d, b);
        const bool shown = has(card_names(d), "caf%82.bin") && has(card_names(d), "D%82R");
        select_card(d, {"caf%82.bin"});
        child<QPushButton>(d, "copy_to_host")->click();
        const bool copied = read_host_file(out / "caf%82.bin") == kCaf && b.count("SD Card File Manager") == 0;
        b.say(QStringLiteral("plain2.bin"));
        select_card(d, {"caf%82.bin"});
        d.findChild<QAction*>("card_rename")->trigger();
        const bool renamed = on_card(K, "/plain2.bin") && !has(card_names(d), "caf%82.bin") && b.count("SD Card File Manager") == 0;
        select_card(d, {"D%82R"});
        d.findChild<QAction*>("card_delete")->trigger();
        const bool deleted = !has(card_names(d), "D%82R") && b.count("SD Card File Manager") == 0;
        check("SDMW-20", "a card entry named with a code page 437 byte (caf<e-acute>.bin, D<e-acute>R) is shown escaped and can be copied to the host, renamed and deleted (the path stays byte-exact through the window)",
              kt == FS_FAT32 && shown && copied && renamed && deleted,
              std::to_string(shown) + std::to_string(copied) + std::to_string(renamed) + std::to_string(deleted));
    }
    // SDMW-21
    {
        // F1: a folder with such a name can be entered, and is remembered and restored byte-exactly (the stored value stays ASCII)
        const std::string K = tmp_name("cp437") + ".img";
        make_card(K, kLba, kFat32Sectors, FM_FAT32, 512, 0, 0x0C, populate_cp437);
        Rig rig;
        rig.emu.sd_card().mount(K, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d, b);
        auto* card = child<QListView>(d, "card_view");
        auto* model = qobject_cast<SdCardModel*>(card->model());
        int row = -1;
        for (int r = 0; r < model->rowCount(); ++r) if (model->index(r, 0).data().toString() == "D%82R") row = r;
        Q_EMIT card->doubleClicked(model->index(row, 0));
        const bool entered = SdCardModel::card_bytes(d.card_dir()) == "/D\x82R" && has(card_names(d), "inner.bin");
        const sm::Remembered rem = d.remembered();
        bool ascii = true;
        for (unsigned char ch : rem.card_dir) if (ch < 0x20 || ch > 0x7E) ascii = false;
        const QString ini = QString::fromStdString((g_dir / "cp437.conf").string());
        {
            AppConfig w(ini);
            w.load();
            w.data().sdmanager_card = QString::fromStdString(rem.card_image);
            w.data().sdmanager_card_dir = QString::fromStdString(rem.card_dir);
            w.save();
        }
        AppConfig r(ini);
        r.load();
        sm::Remembered back;
        back.card_image = r.data().sdmanager_card.toStdString();
        back.card_dir = r.data().sdmanager_card_dir.toStdString();
        SdManagerDialog again(rig.emu, back, QString::fromStdString(host.string()));
        wire(again, b);
        check("SDMW-21", "a folder whose name holds a code page 437 byte can be entered; the remembered value is ASCII (%XX), survives the config file, and reopens the window in that same folder",
              entered && ascii && rem.card_dir == "/D%82R" && SdCardModel::card_bytes(again.card_dir()) == "/D\x82R" && has(card_names(again), "inner.bin"),
              rem.card_dir);
    }
    // SDMW-22
    {
        // F1: the drag payload carries such a name byte-exactly, and a drop of it copies the right entry
        const std::string K = tmp_name("cp437") + ".img";
        make_card(K, kLba, kFat32Sectors, FM_FAT32, 512, 0, 0x0C, populate_cp437);
        Rig rig;
        rig.emu.sd_card().mount(K, false);
        Boxes b;
        const fs::path out = fresh_dir("cp-drag");
        SdManagerDialog d(rig.emu, sm::Remembered{{}, {}, out.string()}, QString::fromStdString(host.string()));
        wire(d, b);
        auto* model = qobject_cast<SdCardModel*>(child<QListView>(d, "card_view")->model());
        int row = -1;
        for (int r = 0; r < model->rowCount(); ++r) if (model->index(r, 0).data().toString() == "caf%82.bin") row = r;
        std::unique_ptr<QMimeData> m(model->mimeData({model->index(row, 0)}));
        QString img;
        QStringList paths;
        const bool decoded = m && SdCardModel::decode_items(m->data(QString::fromLatin1(SdCardModel::kMime)), img, paths) &&
                             paths.size() == 1 && SdCardModel::card_bytes(paths[0]) == "/caf\x82.bin";
        const bool dropped = m && d.drop_on_host(*m, false) && read_host_file(out / "caf%82.bin") == kCaf;
        check("SDMW-22", "the drag payload of an entry named with a code page 437 byte carries the path byte-exactly, and dropping it on the host pane copies that entry",
              decoded && dropped, std::to_string(decoded) + std::to_string(dropped) + (b.texts.empty() ? std::string(" no box") : " " + b.texts.back()) + " host=" + [&] { std::string l; for (auto& e : fs::directory_iterator(out)) l += e.path().filename().string() + ","; return l; }());
    }
    // SDMW-23
    {
        // G1: Qt's own inline rename must not exist: the host model is read-only, its items are not editable, no view edits in place
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d, b);
        auto* hostv = child<QListView>(d, "host_view");
        auto* hmodel = qobject_cast<SdHostModel*>(hostv->model());
        pump_until([&] { return hmodel->rowCount() >= 3; });
        const QModelIndex first = hmodel->index(1, 0);   // row 0 is the up row
        const bool read_only = hmodel->source()->isReadOnly() && !(hmodel->flags(first) & Qt::ItemIsEditable);
        const bool no_edit = hostv->editTriggers() == QAbstractItemView::NoEditTriggers &&
                             child<QListView>(d, "card_view")->editTriggers() == QAbstractItemView::NoEditTriggers;
        check("SDMW-23", "the host pane's model is read-only with no editable item and neither view edits in place (Qt's inline rename would bypass the held-file check)",
              read_only && no_edit, std::to_string(read_only) + std::to_string(no_edit));
    }
    // SDMW-24
    {
        // G2: the context menu is the way to New Folder (and Copy, Rename, Delete) in BOTH panes: drive the real signal and read the popup
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d, b);
        auto menu_texts = [&](const char* view) {
            QStringList texts;
            bool seen = false;
            QTimer::singleShot(0, [&] {
                if (auto* m = qobject_cast<QMenu*>(QApplication::activePopupWidget())) {
                    seen = true;
                    for (QAction* act : m->actions()) texts << act->text();
                    m->close();
                }
            });
            Q_EMIT child<QListView>(d, view)->customContextMenuRequested(QPoint(3, 3));
            QCoreApplication::processEvents();
            return seen ? texts : QStringList{QStringLiteral("<no menu>")};
        };
        const QStringList card = menu_texts("card_view"), hostm = menu_texts("host_view");
        auto full = [](const QStringList& t, int n) {
            const QString j = t.join(QLatin1Char('|'));
            return t.size() == n && j.contains(QStringLiteral("Rename")) && j.contains(QStringLiteral("Delete")) &&
                   j.contains(QStringLiteral("New Folder")) && j.contains(QStringLiteral("Copy"));
        };
        check("SDMW-24", "the context menu of each pane lists Copy, Rename, Delete and New Folder, and the card pane's also Refresh (F5)",
              full(card, 5) && card.join(QLatin1Char('|')).contains(QStringLiteral("Refresh")) && full(hostm, 4), card.join(QLatin1Char('|')).toStdString() + " / " + hostm.join(QLatin1Char('|')).toStdString());
    }
    // SDMW-25
    {
        // G3: "Shift = move" through the REAL drop event, on both views
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        const fs::path out = fresh_dir("real-drop");
        SdManagerDialog d(rig.emu, sm::Remembered{{}, {}, out.string()}, QString::fromStdString(host.string()));
        wire(d, b);
        auto send_drop = [&](const char* view, const QMimeData& m, Qt::KeyboardModifiers mods) {
            auto* v = child<QListView>(d, view);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            QDropEvent ev(QPointF(4, 4), Qt::CopyAction | Qt::MoveAction, &m, Qt::LeftButton, mods);
#else
            QDropEvent ev(QPoint(4, 4), Qt::CopyAction | Qt::MoveAction, &m, Qt::LeftButton, mods);
#endif
            ev.ignore();
            d.deliver_event_for_test(v == child<QListView>(d, "card_view") ? SdManagerDialog::Side::Card : SdManagerDialog::Side::Host, ev);
            return ev.isAccepted();
        };
        std::unique_ptr<QMimeData> c1(card_mime(a.p, {"/MYDIR/A.BIN"}));
        const bool plain = send_drop("host_view", *c1, Qt::NoModifier) && read_host_file(out / "A.BIN") == kA && on_card(a.p, "/MYDIR/A.BIN");
        std::unique_ptr<QMimeData> c2(card_mime(a.p, {"/FILE.BIN"}));
        const bool shifted = send_drop("host_view", *c2, Qt::ShiftModifier) && read_host_file(out / "FILE.BIN") == kFileBin && !on_card(a.p, "/FILE.BIN");
        const fs::path src = fresh_dir("real-src");
        write_host_file(src / "s1.bin", kHost1);
        write_host_file(src / "s2.bin", kHost2);
        std::unique_ptr<QMimeData> u1(uri_list({(src / "s1.bin").string()}));
        const bool to_card = send_drop("card_view", *u1, Qt::NoModifier) && on_card(a.p, "/s1.bin") && fs::exists(src / "s1.bin");
        std::unique_ptr<QMimeData> u2(uri_list({(src / "s2.bin").string()}));
        const bool to_card_move = send_drop("card_view", *u2, Qt::ShiftModifier) && on_card(a.p, "/s2.bin") && !fs::exists(src / "s2.bin");
        std::unique_ptr<QMimeData> c3(card_mime(a.p, {"/GAMES"}));
        const bool ignored = !send_drop("card_view", *c3, Qt::NoModifier);
        check("SDMW-25", "through a real QDropEvent: a plain drop copies and Shift moves, in both directions; a drop of the card's own items on the card pane is ignored",
              plain && shifted && to_card && to_card_move && ignored,
              std::to_string(plain) + std::to_string(shifted) + std::to_string(to_card) + std::to_string(to_card_move) + std::to_string(ignored) +
                  (b.texts.empty() ? std::string(" no box") : " " + b.texts.back()));
    }
    // SDMW-26
    {
        // G4: the shown folder disappears while the window is open (a guest or a remote client removed it): the view falls back to the root
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, sm::Remembered{a.p, sm::encode_card_dir("/MYDIR"), {}}, QString::fromStdString(host.string()));
        wire(d, b);
        const bool in_folder = d.card_dir() == "/MYDIR";
        std::string err;
        sdcard::cardops::remove(a.p, "/MYDIR", err);
        d.refresh();
        check("SDMW-26", "the shown card folder removed while the window is open: refresh() shows the root, with the root's listing and no error",
              in_folder && d.card_dir() == "/" && has(card_names(d), "GAMES") && b.titles.empty(), d.card_dir().toStdString());
    }
    // SDMW-27
    {
        // G5: a card rename as the first change asks nothing and resets nothing
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        {
            SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
            wire(d, b);
            select_card(d, {"FILE.BIN"});
            b.say(QStringLiteral("R2.BIN"));
            d.findChild<QAction*>("card_rename")->trigger();
        }
        const bool no_box = b.count("Change the SD card") == 0 && b.boxes_shown_is_zero();
        check("SDMW-27", "a card rename as the first change shows no box at all, makes the change, and the machine is not reset (zero cold boots, no reset request)",
              no_box && on_card(a.p, "/R2.BIN") && rig.boots == 0 && !rig.emu.take_hard_reset_request(), "boots=" + std::to_string(rig.boots));
    }
    // SDMW-28
    {
        // G6: a card-to-host drop whose host name collides with a held file OTHER than the shown image is refused, never trashed
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        const fs::path out = fresh_dir("held-drop");
        write_host_file(out / "FILE.BIN", kX);
        held_files::Hold hold((out / "FILE.BIN").string());   // a recording, the other slot's image...
        SdManagerDialog d(rig.emu, sm::Remembered{{}, {}, out.string()}, QString::fromStdString(host.string()));
        wire(d, b);
        std::unique_ptr<QMimeData> m(card_mime(a.p, {"/FILE.BIN"}));
        d.drop_on_host(*m, false);
        check("SDMW-28", "a card-to-host drop whose name is a held host file (not the shown image) is refused: the file is never trashed or replaced, and the reason is shown",
              b.trashed.empty() && read_host_file(out / "FILE.BIN") == kX && !b.texts.empty() && b.texts.back().find("emulator is using") != std::string::npos,
              b.texts.empty() ? std::string("no text") : b.texts.back());
    }
    // SDMW-29
    {
        // G7: a held host file as the source of '< Copy' is refused and the card is untouched
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        const fs::path hd = fresh_dir("held-src");
        write_host_file(hd / "rec.bin", kX);
        held_files::Hold hold((hd / "rec.bin").string());
        SdManagerDialog d(rig.emu, sm::Remembered{{}, {}, hd.string()}, QString::fromStdString(host.string()));
        wire(d, b);
        select_host(d, {(hd / "rec.bin").string()});
        child<QPushButton>(d, "copy_to_card")->click();
        check("SDMW-29", "a held host file as the source of '< Copy' is refused with the reason and nothing is written to the card",
              !on_card(a.p, "/rec.bin") && !b.texts.empty() && b.texts.back().find("emulator is using") != std::string::npos,
              b.texts.empty() ? std::string("no text") : b.texts.back());
    }
    // SDMW-30
    {
        // '< Copy' INTO a folder named with a code page 437 byte (the destination site carries bytes too)
        const std::string K = tmp_name("cp437") + ".img";
        make_card(K, kLba, kFat32Sectors, FM_FAT32, 512, 0, 0x0C, populate_cp437);
        Rig rig;
        rig.emu.sd_card().mount(K, false);
        Boxes b;
        SdManagerDialog d(rig.emu, sm::Remembered{K, sm::encode_card_dir("/D\x82R"), (host).string()}, QString::fromStdString(host.string()));
        wire(d, b);
        const bool inside = SdCardModel::card_bytes(d.card_dir()) == "/D\x82R";
        select_host(d, {(host / "h1.bin").string()});
        child<QPushButton>(d, "copy_to_card")->click();
        check("SDMW-30", "'< Copy' into a folder named with a code page 437 byte puts the file in that folder",
              inside && on_card(K, "/D\x82R/h1.bin") && !on_card(K, "/h1.bin") && has(card_names(d), "h1.bin"),
              b.texts.empty() ? std::string("no box") : b.texts.back());
    }
    // SDMW-31
    {
        // New Folder INSIDE a folder named with a code page 437 byte
        const std::string K = tmp_name("cp437") + ".img";
        make_card(K, kLba, kFat32Sectors, FM_FAT32, 512, 0, 0x0C, populate_cp437);
        Rig rig;
        rig.emu.sd_card().mount(K, false);
        Boxes b;
        SdManagerDialog d(rig.emu, sm::Remembered{K, sm::encode_card_dir("/D\x82R"), {}}, QString::fromStdString(host.string()));
        wire(d, b);
        b.say(QStringLiteral("SUB"));
        d.findChild<QAction*>("card_new_folder")->trigger();
        check("SDMW-31", "New Folder inside a folder named with a code page 437 byte creates it there",
              on_card(K, "/D\x82R/SUB") && !on_card(K, "/SUB") && has(card_names(d), "SUB"),
              b.texts.empty() ? std::string("no box") : b.texts.back());
    }
    // SDMW-32
    {
        // a drop INTO a folder named with a code page 437 byte
        const std::string K = tmp_name("cp437") + ".img";
        make_card(K, kLba, kFat32Sectors, FM_FAT32, 512, 0, 0x0C, populate_cp437);
        Rig rig;
        rig.emu.sd_card().mount(K, false);
        Boxes b;
        SdManagerDialog d(rig.emu, sm::Remembered{K, sm::encode_card_dir("/D\x82R"), {}}, QString::fromStdString(host.string()));
        wire(d, b);
        std::unique_ptr<QMimeData> m(uri_list({(host / "h2.bin").string()}));
        const bool ok = d.drop_on_card(*m, false);
        check("SDMW-32", "a drop of host files into a folder named with a code page 437 byte copies them into that folder",
              ok && on_card(K, "/D\x82R/h2.bin") && !on_card(K, "/h2.bin"), b.texts.empty() ? std::string("no box") : b.texts.back());
    }
    // GH #558 (owner changes): the up row, the equal and aligned panes, the default size.
    auto press_enter = [](QListView* v) {
        QKeyEvent ev(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        QApplication::sendEvent(v, &ev);
    };
    // SDMW-37
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d, b);
        auto* view = child<QListView>(d, "card_view");
        auto* model = qobject_cast<SdCardModel*>(view->model());
        const bool root_none = !model->has_up_row() && card_names(d).front() == "EMPTYD";
        enter_card(d, "GAMES");
        const std::vector<std::string> in_games = card_names(d);
        const QModelIndex up = model->index(0, 0);
        const bool shown = d.card_dir() == "/GAMES" && model->has_up_row() && model->is_up_row(0) && in_games.front() == ".." &&
                           !up.data(Qt::DecorationRole).value<QIcon>().isNull() && in_games.size() == 3;
        // never a target: not selectable, not draggable, no path, and a forced selection stays empty
        view->selectionModel()->select(up, QItemSelectionModel::Select);
        const bool inert = !(model->flags(up) & Qt::ItemIsSelectable) && !(model->flags(up) & Qt::ItemIsDragEnabled) &&
                           model->path_of(0).isEmpty() && view->selectionModel()->selectedIndexes().isEmpty() &&
                           !d.findChild<QPushButton*>("copy_to_host")->isEnabled() && !d.findChild<QAction*>("card_delete")->isEnabled() &&
                           !d.findChild<QAction*>("card_rename")->isEnabled() && model->mimeData({up}) == nullptr;
        // keyboard: Enter on a folder enters it, Enter on the up row goes to the parent
        view->setCurrentIndex(model->index(1, 0));   // SUB
        press_enter(view);
        const bool enter_dir = d.card_dir() == "/GAMES/SUB";
        const bool sub_has_up = card_names(d).front() == ".." && card_names(d).size() == 1;
        view->setCurrentIndex(model->index(0, 0));
        press_enter(view);
        const bool enter_up = d.card_dir() == "/GAMES";
        up_card(d);   // a double-click on the up row
        const bool dbl_up = d.card_dir() == "/";
        check("SDMW-37", "the card pane: no up row at the root, an up row first (arrow icon, '..') in every other folder; it is not selectable, draggable or a target of any action; a double-click and Enter on it go to the parent, and Enter on a folder enters it",
              root_none && shown && inert && enter_dir && sub_has_up && enter_up && dbl_up,
              std::string("root=") + std::to_string(root_none) + " shown=" + std::to_string(shown) + " inert=" + std::to_string(inert) + " enter=" +
                  std::to_string(enter_dir) + std::to_string(sub_has_up) + std::to_string(enter_up) + std::to_string(dbl_up));
    }
    // SDMW-38
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        const fs::path hd = fresh_dir("up38");
        fs::create_directories(hd / "inner");
        write_host_file(hd / "x.bin", kX);
        SdManagerDialog d(rig.emu, sm::Remembered{{}, {}, (hd / "inner").string()}, QString::fromStdString(host.string()));
        wire(d, b);
        auto* view = child<QListView>(d, "host_view");
        auto* model = qobject_cast<SdHostModel*>(view->model());
        pump_until([&] { return model->has_up_row(); });
        const bool shown = model->has_up_row() && model->rowCount() == 1 && model->index(0, 0).data().toString() == ".." &&
                           !model->index(0, 0).data(Qt::DecorationRole).value<QIcon>().isNull();
        const QModelIndex up = model->index(0, 0);
        view->selectionModel()->select(up, QItemSelectionModel::Select);
        const bool inert = !(model->flags(up) & Qt::ItemIsSelectable) && !(model->flags(up) & Qt::ItemIsDragEnabled) &&
                           model->file_path(up).isEmpty() && view->selectionModel()->selectedIndexes().isEmpty() &&
                           !d.findChild<QAction*>("host_delete")->isEnabled() && !d.findChild<QAction*>("host_rename")->isEnabled() &&
                           !d.findChild<QAction*>("host_copy")->isEnabled() && model->mimeData({up}) == nullptr;
        view->setCurrentIndex(model->index(0, 0));
        press_enter(view);   // Enter on the up row: the parent, which lists inner and x.bin after the up row
        pump_until([&] { return model->rowCount() >= 3; });
        const bool kb_up = d.host_dir() == QString::fromStdString(hd.string()) && model->rowCount() == 3;
        // a double-click on the folder, then on the up row again
        const QModelIndex inner = model->index_of_path(QString::fromStdString((hd / "inner").string()));
        Q_EMIT view->doubleClicked(inner);
        const bool entered = d.host_dir() == QString::fromStdString((hd / "inner").string());
        up_host(d);
        const bool dbl_up = d.host_dir() == QString::fromStdString(hd.string());
        // the filesystem root has no up row
        SdManagerDialog dr(rig.emu, sm::Remembered{{}, {}, QDir::rootPath().toStdString()}, QString::fromStdString(host.string()));
        wire(dr, b);
        auto* rmodel = qobject_cast<SdHostModel*>(child<QListView>(dr, "host_view")->model());
        const bool root_none = dr.host_dir() == QDir::rootPath() && !rmodel->has_up_row();
        check("SDMW-38", "the host pane: an up row first in every folder but the filesystem root (none there); it is not selectable, draggable or a target of any action; Enter and a double-click on it go to the parent, a double-click on a folder enters it",
              shown && inert && kb_up && entered && dbl_up && root_none,
              std::string("shown=") + std::to_string(shown) + " inert=" + std::to_string(inert) + " kb=" + std::to_string(kb_up) + " enter=" + std::to_string(entered) +
                  " up=" + std::to_string(dbl_up) + " root=" + std::to_string(root_none));
    }
    // SDMW-39
    {
        Img a(G), c2(F16);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        rig.emu.sd_card2().mount(c2.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d, b);
        d.show();
        auto* card = child<QListView>(d, "card_view");
        auto* hostv = child<QListView>(d, "host_view");
        auto* combo = child<QComboBox>(d, "slot_combo");
        auto* ro = child<QCheckBox>(d, "read_only_box");
        auto* close = child<QPushButton>(d, "close_button");
        std::string detail;
        bool all = true;
        for (const QSize sz : {SdManagerDialog::default_size(), QSize(700, 400), QSize(1300, 800)}) {
            d.resize(sz);
            QCoreApplication::processEvents();
            const QPoint cp = card->mapTo(&d, QPoint(0, 0)), hp = hostv->mapTo(&d, QPoint(0, 0));
            const bool same_size = card->size() == hostv->size();
            const bool aligned = cp.y() == hp.y() && cp.y() + card->height() == hp.y() + hostv->height();
            // the selector and the Read-only box are in the bottom row, with Close (centres within 2 px), below the panes
            auto cy = [&](QWidget* w) { return w->mapTo(&d, QPoint(0, 0)).y() + w->height() / 2; };
            const bool bottom_row = std::abs(cy(combo) - cy(close)) <= 2 && std::abs(cy(ro) - cy(close)) <= 2 &&
                                    combo->mapTo(&d, QPoint(0, 0)).y() >= cp.y() + card->height();
            all = all && same_size && aligned && bottom_row;
            detail += std::to_string(sz.width()) + "x" + std::to_string(sz.height()) + ":" + std::to_string(same_size) + std::to_string(aligned) +
                      std::to_string(bottom_row) + " ";
        }
        check("SDMW-39", "the two panes are the same size with their top and bottom edges aligned at the default size and at a smaller and a larger one, and the slot selector and the Read-only box sit in the bottom row with Close",
              all, detail);
    }
    // SDMW-40
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d, b);
        const QSize def = SdManagerDialog::default_size();
        check("SDMW-40", "the default window size is the earlier 900x520 plus 20% in each direction (1080x624), and a new window opens at it",
              def == QSize(1080, 624) && def.width() * 5 == 900 * 6 && def.height() * 5 == 520 * 6 && d.size() == def,
              std::to_string(d.width()) + "x" + std::to_string(d.height()));
    }
    // The main window's integration (GH #558, amended 2026-11-25): File > SD Card File Manager... and the toolbar button
    // open a MODELESS window, one instance, over a machine that keeps running; it never pauses or resets anything; what it
    // closed on is saved to jnext.conf.
    auto find_dialog = []() -> SdManagerDialog* {
        for (QWidget* w : QApplication::topLevelWidgets())
            if (auto* d = qobject_cast<SdManagerDialog*>(w)) return d;
        return nullptr;
    };
    // SDMW-33
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        MainWindow win;
        win.set_debugger(rig.dbg.get());
        win.set_emulator(&rig.emu);
        Boxes b;
        const fs::path hd = fresh_dir("mw33");
        AppConfigData want;
        want.sdmanager_host_dir = QString::fromStdString(hd.string());   // as --set sdcard_manager.host_dir=... would
        want.sdmanager_card = QString::fromStdString(a.p);
        want.sdmanager_card_dir = QString::fromStdString(sm::encode_card_dir("/GAMES"));
        win.apply_startup_config(want, false);
        win.sd_manager_action()->trigger();
        SdManagerDialog* d = find_dialog();
        const bool opened = d && d->isVisible() && !d->isModal() && d->windowModality() == Qt::NonModal;
        const bool running = !rig.dbg->state().paused;
        const bool on_cmdline_dir = d && d->host_dir() == QString::fromStdString(hd.string()) && d->card_dir() == QStringLiteral("/GAMES");
        if (d) wire(*d, b);
        win.sd_manager_action()->trigger();   // a second trigger while it is up raises the same window
        int dialogs = 0;
        for (QWidget* w : QApplication::topLevelWidgets()) if (qobject_cast<SdManagerDialog*>(w)) ++dialogs;
        const bool same = find_dialog() == d;
        if (d) {
            up_host(*d);   // the folder it closes on is NOT the command line's: the GUI change takes over
            d->accept();
        }
        QCoreApplication::processEvents();
        AppConfig saved(AppConfig::default_config_path());
        saved.load();
        // a second visit opens on what the first closed on, not on the command line's value
        win.sd_manager_action()->trigger();
        SdManagerDialog* d2 = find_dialog();
        const bool reopened_on_parent = d2 && d2->host_dir() == QString::fromStdString(hd.parent_path().string());
        if (d2) { wire(*d2, b); d2->accept(); }
        QCoreApplication::processEvents();
        check("SDMW-33", "File > SD Card File Manager... opens a MODELESS window over a running machine, once (a second trigger raises the same window); closing it with no change does nothing to the machine (zero cold boots) and saves the card and host folder it closed on, which the next visit opens on instead of a command-line value",
              opened && running && on_cmdline_dir && dialogs == 1 && same && !rig.dbg->state().paused && rig.boots == 0 && !find_dialog() &&
                  saved.data().sdmanager_card == QString::fromStdString(a.p) && saved.data().sdmanager_host_dir == QString::fromStdString(hd.parent_path().string()) &&
                  reopened_on_parent &&
                  saved.data().sdmanager_card_dir == QString::fromStdString(sm::encode_card_dir("/GAMES")),
              std::string("opened=") + (opened ? "y" : "n") + " running=" + (running ? "y" : "n") + " boots=" + std::to_string(rig.boots) + " card=" +
                  saved.data().sdmanager_card.toStdString() + " host=" + saved.data().sdmanager_host_dir.toStdString());
    }
    {
        // the command line gave card 0 and /MYDIR; the user switches to the second card and enters /GAMES, then closes: the
        // next visit opens on THAT (the GUI change takes over from the command-line card and card folder)
        Img a(G), c2(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        rig.emu.sd_card2().mount(c2.p, false);
        MainWindow win;
        win.set_debugger(rig.dbg.get());
        win.set_emulator(&rig.emu);
        Boxes b;
        AppConfigData want;
        want.sdmanager_card = QString::fromStdString(a.p);
        want.sdmanager_card_dir = QString::fromStdString(sm::encode_card_dir("/MYDIR"));
        win.apply_startup_config(want, false);
        win.sd_manager_action()->trigger();
        SdManagerDialog* d = find_dialog();
        const bool first_on_cmdline = d && d->slot() == 0 && d->card_dir() == QStringLiteral("/MYDIR");
        if (d) {
            wire(*d, b);
            child<QComboBox>(*d, "slot_combo")->setCurrentIndex(1);
            auto* card = child<QListView>(*d, "card_view");
            auto* model = qobject_cast<SdCardModel*>(card->model());
            int games = -1;
            for (int r = 0; r < model->rowCount(); ++r) if (model->index(r, 0).data().toString() == "GAMES") games = r;
            if (games >= 0) Q_EMIT card->doubleClicked(model->index(games, 0));
            d->accept();
        }
        pump_until([&] { return !find_dialog() && !rig.dbg->state().paused; }, 3000);
        win.sd_manager_action()->trigger();
        SdManagerDialog* d2 = find_dialog();
        const bool reopened = d2 && d2->slot() == 1 && d2->card_dir() == QStringLiteral("/GAMES");
        if (d2) { wire(*d2, b); d2->accept(); }
        pump_until([&] { return !find_dialog() && !rig.dbg->state().paused; }, 3000);
        check("SDMW-36", "the card and card folder the window closed on replace the command-line ones for the next visit (second card, /GAMES instead of card 0, /MYDIR)",
              first_on_cmdline && reopened, std::string("first=") + (first_on_cmdline ? "y" : "n") + " slot=" + (d2 ? std::to_string(d2->slot()) : "none") +
                  " dir=" + (d2 ? d2->card_dir().toStdString() : ""));
    }
    // SDMW-49 (replaces SDMW-34 and SDMW-35: nothing resets or pauses any more)
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        MainWindow win;
        win.set_debugger(rig.dbg.get());
        win.set_emulator(&rig.emu);
        Boxes b;
        win.sd_manager_action()->trigger();
        SdManagerDialog* d = find_dialog();
        if (d) {
            wire(*d, b);
            b.say(QStringLiteral("NEWDIR"));
            d->findChild<QAction*>("card_new_folder")->trigger();   // a card change
            d->accept();
        }
        for (int i = 0; i < 3; ++i) rig.emu.run_frame();
        QCoreApplication::processEvents();
        const std::string msg = win.statusBar()->currentMessage().toStdString();
        check("SDMW-49", "a visit that changes the card and closes ends with zero cold boots, no reset requested, a machine that was never paused and no 'restarts' line on the status bar",
              d && on_card(a.p, "/NEWDIR") && rig.boots == 0 && !rig.emu.take_hard_reset_request() && !rig.dbg->state().paused &&
                  msg.find("restart") == std::string::npos,
              "boots=" + std::to_string(rig.boots) + " msg=" + msg);
    }
    // SDMW-47: modeless for real: the main window takes a key press while the file manager is open (the guest gets it) and the
    // machine's frames advance
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        MainWindow win;
        win.set_debugger(rig.dbg.get());
        win.set_emulator(&rig.emu);
        std::vector<int> guest_keys;
        win.set_key_callback([&](SDL_Scancode sc, bool pressed) { if (pressed) guest_keys.push_back(static_cast<int>(sc)); });
        win.show();
        QApplication::processEvents();
        Boxes b;
        win.sd_manager_action()->trigger();
        SdManagerDialog* d = find_dialog();
        if (d) wire(*d, b);
        const uint32_t f0 = rig.dbg->state().frame;
        QKeyEvent press(QEvent::KeyPress, Qt::Key_A, Qt::NoModifier, QStringLiteral("a"));
        QApplication::sendEvent(&win, &press);
        QKeyEvent release(QEvent::KeyRelease, Qt::Key_A, Qt::NoModifier, QStringLiteral("a"));
        QApplication::sendEvent(&win, &release);
        for (int i = 0; i < 3; ++i) rig.emu.run_frame();
        win.sd_manager_action()->trigger();
        int dialogs = 0;
        for (QWidget* w : QApplication::topLevelWidgets()) if (qobject_cast<SdManagerDialog*>(w)) ++dialogs;
        check("SDMW-47", "while the file manager is open the main window still takes key presses (the guest receives them), the machine's frames advance, and a second File > SD Card File Manager... raises the same window (one instance)",
              d && d->isVisible() && !d->isModal() && !guest_keys.empty() && rig.dbg->state().frame > f0 && dialogs == 1,
              "keys=" + std::to_string(guest_keys.size()) + " dialogs=" + std::to_string(dialogs));
        if (d) d->accept();
        QCoreApplication::processEvents();
    }
    // SDMW-45: the card pane FOLLOWS the card. Two arms: the guest writes (SPI CMD24 on the mounted device: the write
    // generation moves) and another program writes a plain image through its OWN file handle (size and time move, the
    // generation does not). A selected entry stays selected by name, and a poll that finds nothing changed lists nothing.
    {
        // the sectors a plain add of GUEST.BIN changes, taken from a scratch copy
        Img scratch(G);
        std::string perr;
        sdcard::add_to_image(scratch.p, (host / "h1.bin").string(), "/GUEST.BIN", false, perr, nullptr, true);
        std::vector<std::pair<uint32_t, Bytes>> changed;
        {
            std::ifstream f0(G, std::ios::binary), f1(scratch.p, std::ios::binary);
            std::vector<char> x(512), y(512);
            for (uint32_t sct = 0; f0.read(x.data(), 512) && f1.read(y.data(), 512); ++sct)
                if (x != y) changed.push_back({sct, Bytes(y.begin(), y.end())});
        }
        auto cmd = [](SdCardDevice& sd, uint8_t c, uint32_t arg) {
            (void)sd.receive(static_cast<uint8_t>(0x40 | c));
            for (int sh : {24, 16, 8, 0}) (void)sd.receive(static_cast<uint8_t>(arg >> sh));
            (void)sd.receive(0x95);
            for (int i = 0; i < 16; ++i) {
                const uint8_t r1 = sd.send();
                if (r1 != 0xFF) return r1;
            }
            return static_cast<uint8_t>(0xFF);
        };
        auto guest_write = [&](SdCardDevice& sd, uint32_t sector, const Bytes& data) {
            if (cmd(sd, 24, sector) != 0x00) return false;
            (void)sd.receive(0xFE);
            for (int i = 0; i < 512; ++i) (void)sd.receive(data[static_cast<size_t>(i)]);
            (void)sd.receive(0xFF);
            (void)sd.receive(0xFF);
            for (int i = 0; i < 32; ++i)
                if (sd.send() != 0xFF) break;
            sd.deselect();
            return true;
        };
        Img a(G);
        // a writes file is bound: the guest's writes go into it and the IMAGE does not change, so only the write generation
        // can tell the pane (a plain image's time would move with every guest write)
        const std::string jf45 = (fresh_dir("sw45") / "w.sdw").string();
        {
            sd_write_journal::Binding bd;
            bd.bytes = fs::file_size(a.p);
            bd.sha256.fill(0x45);
            std::string why;
            sd_write_journal::bind(a.p, jf45, bd, false, why);
        }
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        SdCardDevice& dev = rig.emu.sd_card();
        (void)cmd(dev, 0, 0); (void)cmd(dev, 8, 0x1AA); (void)cmd(dev, 55, 0); (void)cmd(dev, 41, 0x40000000); (void)cmd(dev, 58, 0);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d, b);
        select_card(d, {"FILE.BIN"});
        const int r0 = d.card_reloads_for_test();
        d.check_card_change();
        d.check_card_change();
        const bool quiet = d.card_reloads_for_test() == r0;                                   // nothing changed: nothing listed
        bool wrote = !changed.empty();
        for (const auto& ch : changed) wrote = wrote && guest_write(dev, ch.first, ch.second);
        d.check_card_change();
        const bool guest_arm = wrote && has(card_names(d), "GUEST.BIN") && d.card_reloads_for_test() == r0 + 1 && sha_file(a.p) == sha_g;
        auto* view = child<QListView>(d, "card_view");
        const QModelIndexList sel = view->selectionModel()->selectedIndexes();
        const bool kept = sel.size() == 1 && sel.first().data().toString() == "FILE.BIN";    // still selected, by name
        d.check_card_change();
        const bool settled = d.card_reloads_for_test() == r0 + 1;
        // the outside arm: a SEPARATE file handle rewrites the directory sectors of a copy that has the file removed
        Img b2(G);
        Rig rig2;
        rig2.emu.sd_card().mount(b2.p, false);
        SdManagerDialog d2(rig2.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d2, b);
        const bool before_has = has(card_names(d2), "GUEST.BIN");
        const auto gen0 = SdCardDevice::host_write_generation();
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(30));   // the image's time must be able to move
            std::fstream f(b2.p, std::ios::in | std::ios::out | std::ios::binary);
            for (const auto& ch : changed) {
                f.seekp(static_cast<std::streamoff>(ch.first) * 512);
                f.write(reinterpret_cast<const char*>(ch.second.data()), 512);
            }
        }
        const bool gen_still = SdCardDevice::host_write_generation() == gen0;
        const int r2 = d2.card_reloads_for_test();
        d2.check_card_change();
        sd_write_journal::forget_image(a.p);
        const bool outside_arm = !before_has && gen_still && has(card_names(d2), "GUEST.BIN") && d2.card_reloads_for_test() == r2 + 1;
        check("SDMW-45", "the card pane re-lists by itself when the guest writes (write generation) and when another program rewrites a plain image (size and time, no generation), keeps a selected entry selected by name, and a poll that finds nothing changed lists nothing",
              quiet && guest_arm && kept && settled && outside_arm,
              std::string(quiet ? "1" : "0") + (guest_arm ? "1" : "0") + (kept ? "1" : "0") + (settled ? "1" : "0") + (outside_arm ? "1" : "0") +
                  " reloads=" + std::to_string(d.card_reloads_for_test()));
    }
    // SDMW-46: no action on a stale listing (the window twin of SDMT-37)
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d, b);
        select_card(d, {"FILE.BIN"});
        // the guest renames it away and creates another FILE.BIN of another size, after the pane listed
        std::string err;
        const bool renamed = sdcard::cardops::rename(a.p, "/FILE.BIN", "OLD.BIN", err) == sdcard::FileAddStatus::Ok;
        const bool made = sdcard::add_to_image(a.p, (host / "h2.bin").string(), "/FILE.BIN", false, err, nullptr, true) == sdcard::FileAddStatus::Ok;
        const std::string sha = sha_file(a.p);
        b.answer = [](const QString&) { return QMessageBox::Yes; };
        d.findChild<QAction*>("card_delete")->trigger();
        const bool message = !b.texts.empty() && b.texts.back().find("changed on the card since it was listed") != std::string::npos;
        const bool nothing = sha_file(a.p) == sha && on_card(a.p, "/FILE.BIN") && on_card(a.p, "/OLD.BIN");
        const bool refreshed = has(card_names(d), "OLD.BIN") && has(card_names(d), "FILE.BIN");   // the pane shows the current listing
        check("SDMW-46", "a Delete on an entry that changed since it was listed (renamed away and re-created under its name) refuses with 'changed on the card since it was listed', removes nothing, and the pane then shows the current listing",
              renamed && made && message && nothing && refreshed, b.texts.empty() ? std::string("no box") : b.texts.back());
    }
    // SDMW-48: inert while a card operation owns the card
    {
        Img a(G), c2(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, sm::Remembered{a.p, sm::encode_card_dir("/GAMES"), {}}, QString::fromStdString(host.string()));
        wire(d, b);
        bool busy = true;
        d.set_card_busy([&] { return busy; });
        const auto at0 = fatfs_glue::attach_count_for_test();
        for (int i = 0; i < 3; ++i) d.check_card_change();                // three poll intervals
        d.refresh();
        d.findChild<QAction*>("card_rename")->trigger();
        d.findChild<QAction*>("card_delete")->trigger();
        d.findChild<QAction*>("card_new_folder")->trigger();
        d.findChild<QAction*>("card_refresh")->trigger();
        d.copy_to_host();
        d.copy_to_card();
        const bool no_calls = fatfs_glue::attach_count_for_test() == at0 && b.titles.empty();
        bool off = true;
        for (const char* n : {"card_copy", "card_rename", "card_delete", "card_new_folder", "card_refresh"})
            off = off && !d.findChild<QAction*>(QString::fromLatin1(n))->isEnabled();
        off = off && !child<QPushButton>(d, "copy_to_host")->isEnabled() && !child<QPushButton>(d, "copy_to_card")->isEnabled() &&
              !child<QComboBox>(d, "slot_combo")->isEnabled();
        const bool says = child<QLabel>(d, "card_note")->text().contains(QStringLiteral("being changed by another action"));
        // the card is swapped meanwhile; when the operation ends the pane resolves again, at the new card's root
        rig.emu.sd_card().unmount();
        rig.emu.sd_card().mount(c2.p, false);
        busy = false;
        d.check_card_change();
        const bool resolved = fatfs_glue::attach_count_for_test() > at0 && d.card_dir() == QStringLiteral("/") && d.slot() == 0 &&
                              d.findChild<QAction*>("card_new_folder")->isEnabled();
        check("SDMW-48", "while a card operation owns the card the window makes no card call over three poll intervals and every action, whatever it is aimed at, does nothing (no FatFs attach, no box), the card actions and the selector are disabled and the note says so; when it ends the pane resolves again, at the root if the card changed",
              no_calls && off && says && resolved,
              std::string(no_calls ? "1" : "0") + (off ? "1" : "0") + (says ? "1" : "0") + (resolved ? "1" : "0"));
    }
    // SDMW-53: a drag carries the stamps of what was listed, so a drop of a stale entry is refused (the drag twin of SDMW-46)
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        const fs::path out = fresh_dir("drag-stale");
        SdManagerDialog d(rig.emu, sm::Remembered{{}, {}, out.string()}, QString::fromStdString(host.string()));
        wire(d, b);
        auto* model = qobject_cast<SdCardModel*>(child<QListView>(d, "card_view")->model());
        int row = -1;
        for (int r = 0; r < model->rowCount(); ++r) if (model->index(r, 0).data().toString() == "FILE.BIN") row = r;
        std::unique_ptr<QMimeData> m(row >= 0 ? model->mimeData({model->index(row, 0)}) : nullptr);
        QString img;
        QStringList paths, stamps;
        const bool carries = m && SdCardModel::decode_items(m->data(QString::fromLatin1(SdCardModel::kMime)), img, paths, &stamps) &&
                             stamps.size() == 1 && !stamps[0].isEmpty();
        // after the drag started, the guest renames it away and creates another FILE.BIN of another size
        std::string err;
        const bool renamed = sdcard::cardops::rename(a.p, "/FILE.BIN", "OLD.BIN", err) == sdcard::FileAddStatus::Ok;
        const bool made = sdcard::add_to_image(a.p, (host / "h2.bin").string(), "/FILE.BIN", false, err, nullptr, true) == sdcard::FileAddStatus::Ok;
        const std::string sha = sha_file(a.p);
        const bool copy_refused = m && !d.drop_on_host(*m, false);
        const bool move_refused = m && !d.drop_on_host(*m, true);
        const bool message = !b.texts.empty() && b.texts.back().find("changed on the card since it was listed") != std::string::npos;
        const bool nothing = tree_of(out).empty() && sha_file(a.p) == sha && on_card(a.p, "/FILE.BIN") && on_card(a.p, "/OLD.BIN");
        check("SDMW-53", "a drag payload carries the stamp of each listed entry; dropping it on the host pane after the entry changed (renamed away and re-created under its name) is refused with 'changed on the card since it was listed', copy and move, and nothing is extracted or removed",
              carries && renamed && made && copy_refused && move_refused && message && nothing, b.texts.empty() ? std::string("no box") : b.texts.back());
    }
    // SDMW-54 / 55 / 56: the pane keeps its scroll position on a re-list, re-lists when the window is activated, and Refresh is F5
    {
        Img a(G);
        std::string err;
        for (int i = 0; i < 70; ++i) {
            char nm[32];
            std::snprintf(nm, sizeof nm, "/F%02d.BIN", i);
            sdcard::add_to_image(a.p, (host / "h2.bin").string(), nm, false, err, nullptr, true);
        }
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d, b);
        d.resize(700, 400);
        d.show();
        QCoreApplication::processEvents();
        auto* sb = child<QListView>(d, "card_view")->verticalScrollBar();
        sb->setValue(sb->maximum() / 2);
        const int scrolled = sb->value();
        // another program changes the image (size and time move, no write generation): the poll re-lists it
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        const bool added = sdcard::add_to_image(a.p, (host / "h2.bin").string(), "/NEW.BIN", false, err, nullptr, true) == sdcard::FileAddStatus::Ok;
        const int r0 = d.card_reloads_for_test();
        d.check_card_change();
        QCoreApplication::processEvents();   // the view lays the new rows out (its scroll range is settled there)
        const bool relisted = d.card_reloads_for_test() == r0 + 1 && has(card_names(d), "NEW.BIN");
        check("SDMW-54", "a re-list of a long folder keeps the card pane's scroll position",
              scrolled > 0 && added && relisted && sb->value() == scrolled,
              "scrolled=" + std::to_string(scrolled) + " now=" + std::to_string(sb->value()) + " max=" + std::to_string(sb->maximum()));
        // bringing the window to the front lists the folder again, whatever the poll saw
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        const bool added2 = sdcard::add_to_image(a.p, (host / "h2.bin").string(), "/LATE.BIN", false, err, nullptr, true) == sdcard::FileAddStatus::Ok;
        const int r1 = d.card_reloads_for_test();
        d.activateWindow();
        QEvent ev(QEvent::ActivationChange);
        QCoreApplication::sendEvent(&d, &ev);
        const bool active = d.isActiveWindow();
        check("SDMW-55", "bringing the window to the front lists the card folder again at once (the activation re-list)",
              added2 && active && d.card_reloads_for_test() > r1 && has(card_names(d), "LATE.BIN"),
              std::string(active ? "active " : "inactive ") + "reloads " + std::to_string(r1) + "->" + std::to_string(d.card_reloads_for_test()));
        // Refresh is F5 in both panes, and it lists the folder again
        QAction* cr = d.findChild<QAction*>("card_refresh");
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        sdcard::add_to_image(a.p, (host / "h2.bin").string(), "/F5.BIN", false, err, nullptr, true);
        const int r2 = d.card_reloads_for_test();
        if (cr) cr->trigger();
        check("SDMW-56", "the card pane's Refresh action is bound to F5 and lists the folder again",
              cr && cr->shortcut() == QKeySequence(Qt::Key_F5) && d.card_reloads_for_test() > r2 && has(card_names(d), "F5.BIN"),
              cr ? cr->shortcut().toString().toStdString() : "no action");
    }
    // SDMW-52: a title over each pane says what it is, and the panes stay equal and aligned
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d, b);
        d.show();
        QCoreApplication::processEvents();
        auto* ct = child<QLabel>(d, "card_title");
        auto* ht = child<QLabel>(d, "host_title");
        auto* cv = child<QListView>(d, "card_view");
        auto* hv = child<QListView>(d, "host_view");
        auto* cp = child<QLabel>(d, "card_path");
        auto* hp = child<QLabel>(d, "host_path");
        auto top = [&](QWidget* w) { return w->mapTo(&d, QPoint(0, 0)).y(); };
        auto left = [&](QWidget* w) { return w->mapTo(&d, QPoint(0, 0)).x(); };
        const bool text = ct && ht && ct->text().contains(QStringLiteral("SD Card")) && ht->text().contains(QStringLiteral("Host filesystem")) &&
                          !ct->text().contains(QStringLiteral("Host")) && !ht->text().contains(QStringLiteral("SD"));
        // each title is above its own pane (title, then the path line, then the list), in its own column
        const bool order = ct && ht && top(ct) < top(cp) && top(cp) < top(cv) && top(ht) < top(hp) && top(hp) < top(hv) &&
                           left(ct) < left(ht) && std::abs(left(ct) - left(cv)) <= 4 && std::abs(left(ht) - left(hv)) <= 4;
        const bool aligned = ct && ht && top(ct) == top(ht) && top(cv) == top(hv) && cv->size() == hv->size() &&
                             top(cv) + cv->height() == top(hv) + hv->height();
        check("SDMW-52", "the card pane is titled 'SD Card' and the host pane 'Host filesystem', each title above its own pane's path line and list, and the two panes (titles, lists) stay the same size and aligned top and bottom",
              text && order && aligned,
              std::string("text=") + (text ? "1" : "0") + " order=" + (order ? "1" : "0") + " aligned=" + (aligned ? "1" : "0"));
    }
    // SDMW-51: the Read-only box forced on for a card jnext cannot write gives the user's own choice back when a writable card is shown again
    {
        Img a(G), f16(F16);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        rig.emu.sd_card2().mount(f16.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d, b);
        auto* ro = child<QCheckBox>(d, "read_only_box");
        auto* combo = child<QComboBox>(d, "slot_combo");
        const bool start = !ro->isChecked() && ro->isEnabled();                 // a writable card: unticked, usable
        combo->setCurrentIndex(1);                                              // the FAT16 card: forced on and greyed
        const bool forced = ro->isChecked() && !ro->isEnabled();
        combo->setCurrentIndex(0);                                              // back: the user's choice (unticked)
        const bool unticked = !ro->isChecked() && ro->isEnabled();
        ro->setChecked(true);                                                   // the user ticks it,
        combo->setCurrentIndex(1);
        combo->setCurrentIndex(0);                                              // and it is still ticked after a visit to the other card
        const bool still_ticked = ro->isChecked() && ro->isEnabled();
        check("SDMW-51", "the Read-only box is forced on and greyed for a card jnext cannot write and gives the user's own choice back (unticked, or ticked) when a writable card is shown again",
              start && forced && unticked && still_ticked,
              std::string(start ? "1" : "0") + (forced ? "1" : "0") + (unticked ? "1" : "0") + (still_ticked ? "1" : "0"));
    }
    // SDMW-50: the host pane matches the card pane: the same icon for a file and for a folder, and the same row height
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        const fs::path hd = fresh_dir("look");
        fs::create_directories(hd / "dirx");
        write_host_file(hd / "filex.bin", kX);
        SdManagerDialog d(rig.emu, sm::Remembered{a.p, sm::encode_card_dir("/GAMES"), hd.string()}, QString::fromStdString(host.string()));
        wire(d, b);
        d.show();
        auto* cv = child<QListView>(d, "card_view");
        auto* hv = child<QListView>(d, "host_view");
        auto* hm = qobject_cast<SdHostModel*>(hv->model());
        pump_until([&] { return hm->rowCount() >= 3; });
        QCoreApplication::processEvents();
        auto row_of = [](QAbstractItemView* v, const char* text) {
            for (int r = 0; r < v->model()->rowCount(); ++r)
                if (v->model()->index(r, 0).data().toString() == text) return v->model()->index(r, 0);
            return QModelIndex();
        };
        const QModelIndex cf = row_of(cv, "WOTEF.NEX"), cd = row_of(cv, "SUB"), hf = row_of(hv, "filex.bin"), hdir = row_of(hv, "dirx");
        auto icon_ok = [](const QModelIndex& i) { return i.isValid() && !i.data(Qt::DecorationRole).value<QIcon>().isNull(); };
        const int h = cv->visualRect(cf).height();
        const bool heights = h > 0 && cv->visualRect(cd).height() == h && hv->visualRect(hf).height() == h && hv->visualRect(hdir).height() == h &&
                             cv->visualRect(cv->model()->index(0, 0)).height() == h && hv->visualRect(hv->model()->index(0, 0)).height() == h;
        const bool icons = icon_ok(cf) && icon_ok(cd) && icon_ok(hf) && icon_ok(hdir);
        check("SDMW-50", "both panes show an icon on a file row and on a folder row and every row (the up row included) has the same height in both panes",
              heights && icons, "h=" + std::to_string(h) + " heights=" + std::to_string(heights) + " icons=" + std::to_string(icons));
    }
    // SDMW-57: the New Folder buttons sit between the panes, below the Copy buttons
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d, b);
        d.show();
        QCoreApplication::processEvents();
        auto* nh = child<QPushButton>(d, "new_folder_on_host");
        auto* nc = child<QPushButton>(d, "new_folder_on_card");
        auto* ch = child<QPushButton>(d, "copy_to_host");
        auto* cc = child<QPushButton>(d, "copy_to_card");
        auto* cv = child<QListView>(d, "card_view");
        auto* hv = child<QListView>(d, "host_view");
        const bool there = nh && nc && ch && cc;
        auto x = [&](QWidget* w) { return w->mapTo(&d, QPoint(0, 0)).x(); };
        auto y = [&](QWidget* w) { return w->mapTo(&d, QPoint(0, 0)).y(); };
        const bool texts = there && nh->text() == QStringLiteral("New Folder >") && nc->text() == QStringLiteral("< New Folder");
        const bool between = there && x(nh) >= x(cv) + cv->width() && x(nh) + nh->width() <= x(hv) &&
                             x(nc) >= x(cv) + cv->width() && x(nc) + nc->width() <= x(hv);
        const bool order = there && y(ch) < y(cc) && y(cc) < y(nh) && y(nh) < y(nc);
        const bool tips = there && nh->toolTip().contains(QStringLiteral("host")) && nh->toolTip().contains(QStringLiteral("F7")) &&
                          nc->toolTip().contains(QStringLiteral("SD card")) && nc->toolTip().contains(QStringLiteral("F7"));
        check("SDMW-57", "between the panes, below the two Copy buttons, a 'New Folder >' button for the host pane and a '< New Folder' button for the card pane, each with a tooltip that names its pane and F7",
              texts && between && order && tips,
              there ? std::to_string(y(ch)) + "," + std::to_string(y(cc)) + "," + std::to_string(y(nh)) + "," + std::to_string(y(nc)) + " " +
                          nh->text().toStdString() + " " + nc->text().toStdString()
                    : std::string("missing button"));
    }
    // SDMW-58: each button makes the folder in its own pane's current folder
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        const fs::path hd = fresh_dir("nfb");
        SdManagerDialog d(rig.emu, sm::Remembered{a.p, sm::encode_card_dir("/MYDIR"), hd.string()}, QString::fromStdString(host.string()));
        wire(d, b);
        auto* nh = child<QPushButton>(d, "new_folder_on_host");
        auto* nc = child<QPushButton>(d, "new_folder_on_card");
        b.say(QStringLiteral("BTNDIR"));
        if (nc) nc->click();
        const bool card_ok = on_card(a.p, "/MYDIR/BTNDIR") && !on_card(a.p, "/BTNDIR") && !fs::exists(hd / "BTNDIR") &&
                             has(card_names(d), "BTNDIR");
        const std::string sha1 = sha_file(a.p);
        b.say(QStringLiteral("btnhost"));
        if (nh) nh->click();
        const bool host_ok = fs::is_directory(hd / "btnhost") && sha_file(a.p) == sha1;
        b.say(QStringLiteral("BTNDIR"));
        if (nc) nc->click();   // exists: refused, reported
        const bool refused = !b.texts.empty() && b.texts.back().find("already exists") != std::string::npos;
        check("SDMW-58", "'< New Folder' makes the folder in the card pane's current folder and 'New Folder >' in the host pane's, each touching only its own side; an existing name is refused with the reason, as from the context menu",
              card_ok && host_ok && refused, std::to_string(card_ok) + std::to_string(host_ok) + std::to_string(refused));
    }
    // SDMW-59: each button is enabled exactly when its pane's New Folder action is
    {
        std::string detail;
        bool all = true;
        auto state = [&](SdManagerDialog& d, const char* what, int want_card, int want_host) {
            auto* nc = child<QPushButton>(d, "new_folder_on_card");
            auto* nh = child<QPushButton>(d, "new_folder_on_host");
            auto* ac = d.findChild<QAction*>("card_new_folder");
            auto* ah = d.findChild<QAction*>("host_new_folder");
            const bool ok = nc && nh && ac && ah && nc->isEnabled() == ac->isEnabled() && nh->isEnabled() == ah->isEnabled() &&
                            (want_card < 0 || nc->isEnabled() == (want_card != 0)) && (want_host < 0 || nh->isEnabled() == (want_host != 0));
            all = all && ok;
            detail += std::string(what) + "=" + (nc && nc->isEnabled() ? "1" : "0") + (nh && nh->isEnabled() ? "1" : "0") + (ok ? "" : "!") + " ";
        };
        const fs::path hd = fresh_dir("nfe");
        {   // a writable card
            Img a(G);
            Rig rig;
            rig.emu.sd_card().mount(a.p, false);
            Boxes b;
            SdManagerDialog d(rig.emu, sm::Remembered{{}, {}, hd.string()}, QString::fromStdString(host.string()));
            wire(d, b);
            state(d, "writable", 1, 1);
            child<QCheckBox>(d, "read_only_box")->setChecked(true);   // Read-only ticked
            state(d, "readonly", 0, 1);
        }
        {   // a FAT16 card
            Img a(F16);
            Rig rig;
            rig.emu.sd_card().mount(a.p, false);
            Boxes b;
            SdManagerDialog d(rig.emu, sm::Remembered{{}, {}, hd.string()}, QString::fromStdString(host.string()));
            wire(d, b);
            state(d, "fat16", 0, 1);
        }
        {   // no card in the slot
            Rig rig;
            Boxes b;
            SdManagerDialog d(rig.emu, sm::Remembered{{}, {}, hd.string()}, QString::fromStdString(host.string()));
            wire(d, b);
            state(d, "nocard", 0, 1);
        }
        {   // a card operation owns the card
            Img a(G);
            Rig rig;
            rig.emu.sd_card().mount(a.p, false);
            Boxes b;
            SdManagerDialog d(rig.emu, sm::Remembered{{}, {}, hd.string()}, QString::fromStdString(host.string()));
            wire(d, b);
            d.set_card_busy([] { return true; });
            d.check_card_change();
            state(d, "busy", 0, -1);
        }
        {   // the host pane has no folder at all: nothing remembered, no fallback, HOME missing
            const QByteArray home = qgetenv("HOME");
            qputenv("HOME", QByteArray((hd / "no-such-home").string().c_str()));
            Img a(G);
            Rig rig;
            rig.emu.sd_card().mount(a.p, false);
            Boxes b;
            SdManagerDialog d(rig.emu, sm::Remembered{{}, {}, {}}, QString());
            wire(d, b);
            state(d, "nohost", 1, 0);
            qputenv("HOME", home);
        }
        check("SDMW-59", "each New Folder button is enabled exactly when its pane's New Folder action is: both on a writable card; the card button off (the host one on) with Read-only ticked, on a FAT16 card, with no card in the slot and while a card operation owns the card; the host button off, the card one on, when the host pane has no folder at all",
              all, detail);
    }
    // SDMW-60: F7 makes a new folder in the pane that has keyboard focus (QTest::keyClick delivers the key like a
    // real press, through the shortcut map; the row depends on the shortcut: with F7 absent or mis-scoped it fails)
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        const fs::path hd = fresh_dir("f7");
        SdManagerDialog d(rig.emu, sm::Remembered{{}, {}, hd.string()}, QString::fromStdString(host.string()));
        wire(d, b);
        d.show();
        d.activateWindow();
        QCoreApplication::processEvents();
        const bool active = d.isActiveWindow();
        auto f7 = [&](QWidget* w) {
            w->setFocus();
            QTest::keyClick(w, Qt::Key_F7);
            QCoreApplication::processEvents();
        };
        auto* cv = child<QListView>(d, "card_view");
        auto* hv = child<QListView>(d, "host_view");
        auto* close = child<QPushButton>(d, "close_button");
        b.say(QStringLiteral("F7CARD"));
        f7(cv);
        const bool card_leg = b.next_name == 1 && on_card(a.p, "/F7CARD") && !fs::exists(hd / "F7CARD");
        const std::string sha1 = sha_file(a.p);
        b.say(QStringLiteral("f7host"));
        f7(hv);
        const bool host_leg = b.next_name == 1 && fs::is_directory(hd / "f7host") && sha_file(a.p) == sha1;
        b.say(QStringLiteral("NOPE"));
        f7(close);
        const bool outside = b.next_name == 0 && sha_file(a.p) == sha1 && !fs::exists(hd / "NOPE") && !on_card(a.p, "/NOPE");
        child<QCheckBox>(d, "read_only_box")->setChecked(true);
        const size_t boxes0 = b.titles.size();
        b.say(QStringLiteral("ROF7"));
        f7(cv);
        const bool readonly = b.next_name == 0 && sha_file(a.p) == sha1 && b.titles.size() == boxes0 && !on_card(a.p, "/ROF7");
        bool keys = true;
        for (const char* n : {"card_new_folder", "host_new_folder"}) {
            auto* act = d.findChild<QAction*>(QString::fromLatin1(n));
            keys = keys && act && act->shortcut() == QKeySequence(Qt::Key_F7) && act->shortcutContext() == Qt::WidgetShortcut;
        }
        check("SDMW-60", "F7 makes a new folder in the pane that has keyboard focus, through the real key path: in the card pane on the card, in the host pane on the host, nothing with focus outside the panes, nothing on a read-only card",
              active && card_leg && host_leg && outside && readonly && keys,
              std::string(active ? "active " : "INACTIVE ") + std::to_string(card_leg) + std::to_string(host_leg) + std::to_string(outside) +
                  std::to_string(readonly) + std::to_string(keys));
    }
    // ---- GH #586: the SD card file manager style (Dual / Single pane), drag and drop to and from the file browser ----
    // Oracle: the owner's decision on the issue: a Single style that hides the host pane (files are managed by drag and
    // drop from and to the SD pane), a Dual style that is today's window, both accepting drops into the SD pane.
    auto send_event = [](SdManagerDialog& d, const QMimeData& m, Qt::KeyboardModifiers mods, bool enter_only) {
        auto* v = child<QListView>(d, "card_view");
        (void)v;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        QDragEnterEvent en(DRAG_POS(4, 4), Qt::CopyAction | Qt::MoveAction, &m, Qt::LeftButton, mods);
        QDropEvent dr(QPointF(4, 4), Qt::CopyAction | Qt::MoveAction, &m, Qt::LeftButton, mods);
#else
        QDragEnterEvent en(QPoint(4, 4), Qt::CopyAction | Qt::MoveAction, &m, Qt::LeftButton, mods);
        QDropEvent dr(QPoint(4, 4), Qt::CopyAction | Qt::MoveAction, &m, Qt::LeftButton, mods);
#endif
        en.ignore();
        d.deliver_event_for_test(SdManagerDialog::Side::Card, en);
        const bool entered = en.isAccepted();
        if (enter_only) return entered;
        dr.ignore();
        d.deliver_event_for_test(SdManagerDialog::Side::Card, dr);
        return entered && dr.isAccepted();
    };
    const fs::path drag_out_root = fs::path(cfg_dir.path().toStdString()) / "drag-out";
    auto drag_dirs = [&]() {   // every drag-<n> directory of every session under the store
        std::vector<fs::path> v;
        std::error_code e;
        if (!fs::exists(drag_out_root, e)) return v;
        for (const auto& s : fs::directory_iterator(drag_out_root, e))
            for (const auto& g : fs::directory_iterator(s.path(), e))
                if (g.path().filename().string().rfind("drag-", 0) == 0) v.push_back(g.path());
        return v;
    };
    auto visible = [](SdManagerDialog& d, const char* n) { auto* w = d.findChild<QWidget*>(QString::fromLatin1(n)); return w && w->isVisible(); };
    auto present = [](SdManagerDialog& d, const char* n) { return d.findChild<QWidget*>(QString::fromLatin1(n)) != nullptr; };
    // SDMW-61
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()), nullptr, sm::Style::Single);
        wire(d, b);
        d.show();
        QCoreApplication::processEvents();
        bool gone = true, found = true;
        for (const char* n : {"host_title", "host_path", "host_view", "copy_to_host", "copy_to_card", "new_folder_on_host"}) {
            found = found && present(d, n);
            gone = gone && !visible(d, n);
        }
        auto* hint = child<QLabel>(d, "drop_hint");
        auto* nf = child<QPushButton>(d, "new_folder_on_card");
        const bool shown = visible(d, "card_view") && visible(d, "card_title") && hint && hint->isVisible() && !hint->text().isEmpty() &&
                           nf && nf->isVisible() && nf->text() == QStringLiteral("New Folder") && nf->isEnabled();
        auto* copy = d.findChild<QAction*>("card_copy");
        const bool no_copy = copy && !copy->isVisible();
        const bool sized = d.size() == SdManagerDialog::default_size(sm::Style::Single) && d.size() == QSize(540, 624) && d.style() == sm::Style::Single;
        check("SDMW-61", "Single style: the host pane (title, path, list), both Copy buttons and the host's New Folder are hidden; the card pane, the hint and a 'New Folder' button (enabled on a writable card) are shown; the card menu has no 'Copy to the host folder'; the window is 540x624",
              found && gone && shown && no_copy && sized,
              std::string(found ? "found " : "MISSING ") + std::to_string(gone) + std::to_string(shown) + std::to_string(no_copy) + std::to_string(sized) +
                  " " + std::to_string(d.width()) + "x" + std::to_string(d.height()));
    }
    // SDMW-62
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));   // the default style
        wire(d, b);
        d.show();
        QCoreApplication::processEvents();
        const char* all[] = {"host_title", "host_path", "host_view", "copy_to_host", "copy_to_card", "new_folder_on_host", "card_view", "new_folder_on_card"};
        auto all_shown = [&]() { bool ok = true; for (const char* n : all) ok = ok && visible(d, n); return ok; };
        auto* hint = child<QLabel>(d, "drop_hint");
        auto* nf = child<QPushButton>(d, "new_folder_on_card");
        auto* copy = d.findChild<QAction*>("card_copy");
        const bool dual0 = d.style() == sm::Style::Dual && all_shown() && hint && !hint->isVisible() && nf->text() == QStringLiteral("< New Folder") &&
                           copy->isVisible() && d.size() == SdManagerDialog::default_size() && d.size() == QSize(1080, 624);
        const QString host_before = d.host_dir();
        const std::string rem_before = d.remembered().host_dir;
        const int h0 = d.height();
        d.set_style(sm::Style::Single);
        QCoreApplication::processEvents();
        const bool single = !visible(d, "host_view") && hint->isVisible() && !copy->isVisible() && d.width() == 540 && d.height() == h0;
        const bool kept_in_single = d.host_dir() == host_before && d.remembered().host_dir == rem_before;
        d.set_style(sm::Style::Dual);
        QCoreApplication::processEvents();
        const bool back = all_shown() && !hint->isVisible() && nf->text() == QStringLiteral("< New Folder") && copy->isVisible() && d.width() == 1080 && d.height() == h0;
        const bool kept = kept_in_single && d.host_dir() == host_before && d.remembered().host_dir == rem_before && !host_before.isEmpty();
        check("SDMW-62", "A default-constructed window is the dual layout (everything shown, no hint, '< New Folder', 1080x624); set_style(Single) then set_style(Dual) switches live, restores every widget, the card menu's Copy and the dual width with the height kept, and never touches the host folder",
              dual0 && single && back && kept,
              std::to_string(dual0) + std::to_string(single) + std::to_string(back) + std::to_string(kept));
    }
    // SDMW-63
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()), nullptr, sm::Style::Single);
        wire(d, b);
        d.show();
        d.activateWindow();
        QCoreApplication::processEvents();
        auto* cv = child<QListView>(d, "card_view");
        cv->setFocus();
        b.say(QStringLiteral("F7ONE"));
        QTest::keyClick(cv, Qt::Key_F7);
        QCoreApplication::processEvents();
        const bool f7 = b.next_name == 1 && on_card(a.p, "/F7ONE");
        b.say(QStringLiteral("BTNTWO"));
        child<QPushButton>(d, "new_folder_on_card")->click();
        QCoreApplication::processEvents();
        const bool button = b.next_name == 1 && on_card(a.p, "/BTNTWO");
        check("SDMW-63", "Single style: F7 in the card pane and the 'New Folder' button each make a folder in the card's current folder (read back from the card)",
              f7 && button, std::to_string(f7) + std::to_string(button));
    }
    // SDMW-64
    {
        auto drop_tree = [&](sm::Style st) {
            Img a(G);
            Rig rig;
            rig.emu.sd_card().mount(a.p, false);
            Boxes b;
            const fs::path src = fresh_dir(st == sm::Style::Dual ? "fdrop-d" : "fdrop-s");
            fs::create_directories(src / "dirx" / "nested");
            fs::create_directories(src / "dirx" / "empty");
            write_host_file(src / "top.bin", kHost2);
            write_host_file(src / "dirx" / "f1.bin", kX);
            write_host_file(src / "dirx" / "nested" / "f2.bin", kHost1);
            SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()), nullptr, st);
            wire(d, b);
            std::unique_ptr<QMimeData> m(uri_list({(src / "top.bin").string(), (src / "dirx").string()}));
            const bool taken = send_event(d, *m, Qt::NoModifier, false);
            const Tree want_dir{{"dirx/", {}}, {"dirx/f1.bin", kX}, {"dirx/nested/", {}}, {"dirx/nested/f2.bin", kHost1}, {"dirx/empty/", {}}};
            const bool copied = extracted(a.p, "/dirx") == want_dir && extracted(a.p, "/top.bin") == Tree{{"top.bin", kHost2}};
            const bool kept = tree_of(src).size() == 6 && read_host_file(src / "top.bin") == kHost2;
            return taken && copied && kept && b.titles.empty();
        };
        const bool dual = drop_tree(sm::Style::Dual), single = drop_tree(sm::Style::Single);
        check("SDMW-64", "a real QDropEvent with a file and a folder (a nested subfolder holding a file, and an empty subfolder) copies all of it onto the card, recursively, byte for byte with the empty folder, in BOTH styles; the sources stay (a plain drop is a copy)",
              dual && single, std::to_string(dual) + std::to_string(single));
    }
    // SDMW-66, Dual leg: the host pane takes the model's own payload and extracts nothing into the store
    bool dual66 = false;
    {
        SdManagerDialog::reset_drag_out_session_for_test();
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        const fs::path out = fresh_dir("dual-int");
        SdManagerDialog d(rig.emu, sm::Remembered{{}, {}, out.string()}, QString::fromStdString(host.string()));
        wire(d, b);
        auto* model = qobject_cast<SdCardModel*>(child<QListView>(d, "card_view")->model());
        int row = -1;
        for (int r = 0; r < model->rowCount(); ++r) if (model->index(r, 0).data().toString() == "FILE.BIN") row = r;
        std::unique_ptr<QMimeData> m(row >= 0 ? model->mimeData({model->index(row, 0)}) : nullptr);
        const bool plain = m && !m->hasUrls() && m->hasFormat(QString::fromLatin1(SdCardModel::kMime));
        auto* hv = child<QListView>(d, "host_view");
        (void)hv;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        QDropEvent ev(QPointF(4, 4), Qt::CopyAction, m.get(), Qt::LeftButton, Qt::NoModifier);
#else
        QDropEvent ev(QPoint(4, 4), Qt::CopyAction, m.get(), Qt::LeftButton, Qt::NoModifier);
#endif
        ev.ignore();
        d.deliver_event_for_test(SdManagerDialog::Side::Host, ev);
        const bool copied = ev.isAccepted() && read_host_file(out / "FILE.BIN") == kFileBin;
        const bool no_store = drag_dirs().empty() && !d.drag_out_active_for_test();
        dual66 = plain && copied && no_store;
    }
    // SDMW-65 / 66: the drag-out payload, and the card pane refusing it
    std::unique_ptr<QMimeData> payload65;
    {
        SdManagerDialog::reset_drag_out_session_for_test();
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()), nullptr, sm::Style::Single);
        wire(d, b);
        const std::string sha0 = sha_file(a.p);
        select_card(d, {"FILE.BIN", "MYDIR"});
        const size_t before = drag_dirs().size();
        payload65.reset(d.prepare_drag_out_for_test());
        bool ok = payload65 != nullptr;
        std::string detail = ok ? "" : "no payload";
        fs::path drag;
        if (ok) {
            const QList<QUrl> urls = payload65->urls();
            std::set<std::string> names;
            bool under = urls.size() == 2, one_dir = true;
            for (const QUrl& u : urls) {
                const fs::path f = u.toLocalFile().toStdString();
                if (drag.empty()) drag = f.parent_path();
                one_dir = one_dir && f.parent_path() == drag;
                names.insert(f.filename().string());
            }
            // the store is jnext's own state directory, never the system temp
            std::error_code e;
            const fs::path root = fs::weakly_canonical(drag_out_root, e), got = fs::weakly_canonical(drag.parent_path().parent_path(), e);
            under = under && got == root && drag.filename().string().rfind("drag-", 0) == 0 && drag.parent_path().filename().string().rfind("session-", 0) == 0;
            const QByteArray uri_list_data = payload65->data(QStringLiteral("text/uri-list"));
            bool in_data = true;
            for (const QUrl& u : urls) in_data = in_data && uri_list_data.contains(u.toEncoded());
            const bool entries = names == std::set<std::string>{"FILE.BIN", "MYDIR"} && one_dir && tree_of(drag).size() == 4;
            const Tree t = tree_of(drag);
            const bool bytes = t.count("FILE.BIN") && t.at("FILE.BIN") == kFileBin && t.count("MYDIR/A.BIN") && t.at("MYDIR/A.BIN") == kA &&
                               t.count("MYDIR/B.BIN") && t.at("MYDIR/B.BIN") == kB && t.count("MYDIR/");
            const bool carries = payload65->hasFormat(QString::fromLatin1(SdCardModel::kMime));
            ok = under && in_data && entries && bytes && carries && drag_dirs().size() == before + 1 && sha_file(a.p) == sha0 && b.titles.empty();
            detail = std::to_string(under) + std::to_string(in_data) + std::to_string(entries) + std::to_string(bytes) + std::to_string(carries) +
                     std::to_string(sha_file(a.p) == sha0) + " " + drag.string();
        }
        check("SDMW-65", "Single style: a drag out of the card pane (file + folder selected) makes one new drag-<n> directory under <state dir>/drag-out/session-*, whose top-level entries are exactly the selection, with the card's bytes (the folder recursive); the payload's URLs and text/uri-list name them and it also carries the card payload; the card image is unchanged (a drag-out only reads)",
              ok, detail);
        // SDMW-66
        const size_t boxes0 = b.titles.size();
        const std::string sha2 = sha_file(a.p);
        const bool accepted = payload65 && send_event(d, *payload65, Qt::NoModifier, false);
        const bool enter_refused = payload65 && !send_event(d, *payload65, Qt::NoModifier, true);
        const bool card_same = sha_file(a.p) == sha2 && b.titles.size() == boxes0;
        check("SDMW-66", "the card pane refuses the drag-out payload (a drag over it and a drop on it are not accepted: its URLs would copy the files back), the card is unchanged and no box shows; in Dual the host pane still takes the model's own payload (no URLs) and extracts nothing into the drag-out store",
              payload65 && !accepted && enter_refused && card_same && dual66,
              std::to_string(accepted) + std::to_string(enter_refused) + std::to_string(card_same) + std::to_string(dual66));
    }
    // SDMW-67: a stale entry is refused before the drag, with a report and no leftovers
    {
        SdManagerDialog::reset_drag_out_session_for_test();
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()), nullptr, sm::Style::Single);
        wire(d, b);
        select_card(d, {"FILE.BIN"});
        std::string err;
        const bool renamed = sdcard::cardops::rename(a.p, "/FILE.BIN", "OLD.BIN", err) == sdcard::FileAddStatus::Ok;
        const bool made = sdcard::add_to_image(a.p, (host / "h2.bin").string(), "/FILE.BIN", false, err, nullptr, true) == sdcard::FileAddStatus::Ok;
        const std::string sha = sha_file(a.p);
        // the selection was made on the listing before the entry changed; the stamps are those of that listing
        std::unique_ptr<QMimeData> m(d.prepare_drag_out_for_test());
        const bool refused = m == nullptr;
        const bool message = b.titles.size() >= 1 && b.texts.back().find("changed on the card since it was listed") != std::string::npos;
        const bool nothing = drag_dirs().empty() && sha_file(a.p) == sha && on_card(a.p, "/FILE.BIN") && on_card(a.p, "/OLD.BIN");
        check("SDMW-67", "a drag-out of an entry that changed on the card since it was listed (renamed away and re-created) starts no drag: one box says 'changed on the card since it was listed', no drag-<n> directory is left and the card is untouched",
              renamed && made && refused && message && nothing && b.titles.size() == 1,
              std::to_string(refused) + std::to_string(message) + std::to_string(nothing) + " " + (b.texts.empty() ? std::string("no box") : b.texts.back()));
    }
    // SDMW-68: busy card = no card call; Dual has no drag-out wired
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()), nullptr, sm::Style::Single);
        wire(d, b);
        bool busy = false;
        d.set_card_busy([&] { return busy; });
        select_card(d, {"FILE.BIN"});
        const int reloads0 = d.card_reloads_for_test();
        const auto attaches0 = fatfs_glue::attach_count_for_test();
        const size_t dirs0 = drag_dirs().size();
        busy = true;
        std::unique_ptr<QMimeData> m(d.prepare_drag_out_for_test());
        const bool inert = m == nullptr && b.titles.empty() && d.card_reloads_for_test() == reloads0 && fatfs_glue::attach_count_for_test() == attaches0 &&
                           drag_dirs().size() == dirs0;
        busy = false;
        const bool single_wired = d.drag_out_active_for_test();
        d.set_style(sm::Style::Dual);
        const bool dual_off = !d.drag_out_active_for_test();
        d.set_style(sm::Style::Single);
        const bool back_on = d.drag_out_active_for_test();
        SdManagerDialog dual(rig.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(dual, b);
        check("SDMW-68", "a drag-out while a card operation owns the card does nothing: no payload, no box, no card call (no FatFs attach, no re-list); the drag-out is wired in Single, not in Dual, and follows a live style switch",
              inert && single_wired && dual_off && back_on && !dual.drag_out_active_for_test(),
              std::to_string(inert) + std::to_string(single_wired) + std::to_string(dual_off) + std::to_string(back_on));
    }
    // SDMW-69: only local files are accepted, at drag-enter and at drop
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d, b);
        const std::string sha = sha_file(a.p);
        auto make = [&](std::vector<QUrl> urls) {
            auto* m = new QMimeData;
            m->setUrls(QList<QUrl>(urls.begin(), urls.end()));
            return std::unique_ptr<QMimeData>(m);
        };
        const QUrl web(QStringLiteral("http://example.invalid/a.nex"));
        const QUrl local = QUrl::fromLocalFile(QString::fromStdString((host / "h1.bin").string()));
        auto only_web = make({web}), mixed = make({local, web}), ok = make({local});
        const bool web_refused = !send_event(d, *only_web, Qt::NoModifier, true) && !send_event(d, *only_web, Qt::NoModifier, false);
        const bool mixed_refused = !send_event(d, *mixed, Qt::NoModifier, true) && !send_event(d, *mixed, Qt::NoModifier, false);
        const bool untouched = sha_file(a.p) == sha && b.titles.empty();
        const bool control = send_event(d, *ok, Qt::NoModifier, true);
        check("SDMW-69", "a drag that carries a non-local URL (http) alone or mixed with a local file is not accepted at drag-enter or at drop, nothing is written to the card and no box shows; a local-only list is accepted",
              web_refused && mixed_refused && untouched && control,
              std::to_string(web_refused) + std::to_string(mixed_refused) + std::to_string(untouched) + std::to_string(control));
    }
    // SDMW-70: the drag-out store: crash leftovers older than a day go, newer stay, one session serves every drag
    {
        SdManagerDialog::reset_drag_out_session_for_test();
        std::error_code e;
        fs::remove_all(drag_out_root, e);
        fs::create_directories(drag_out_root / "session-OLD");
        fs::create_directories(drag_out_root / "session-RECENT");
        // a symlink named session-*, to an old directory outside the store: the sweep must never empty its target
        const fs::path victim = fresh_dir("sweep-victim");
        write_host_file(victim / "keep.bin", kA);
        std::error_code lec;
        fs::create_directory_symlink(victim, drag_out_root / "session-LINK", lec);
        fs::last_write_time(victim, fs::file_time_type::clock::now() - std::chrono::hours(25));
        fs::last_write_time(drag_out_root / "session-OLD", fs::file_time_type::clock::now() - std::chrono::hours(25));
        fs::last_write_time(drag_out_root / "session-RECENT", fs::file_time_type::clock::now() - std::chrono::hours(1));
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()), nullptr, sm::Style::Single);
        wire(d, b);
        select_card(d, {"FILE.BIN"});
        std::unique_ptr<QMimeData> m1(d.prepare_drag_out_for_test());
        const bool swept = !fs::exists(drag_out_root / "session-OLD") && fs::exists(drag_out_root / "session-RECENT") &&
                           !lec && read_host_file(victim / "keep.bin") == kA;
        std::unique_ptr<QMimeData> m2(d.prepare_drag_out_for_test());
        fs::path p1, p2;
        if (m1 && !m1->urls().isEmpty()) p1 = fs::path(m1->urls().first().toLocalFile().toStdString()).parent_path();
        if (m2 && !m2->urls().isEmpty()) p2 = fs::path(m2->urls().first().toLocalFile().toStdString()).parent_path();
        const bool shared = !p1.empty() && !p2.empty() && p1 != p2 && p1.parent_path() == p2.parent_path() && fs::exists(p1) && fs::exists(p2);
        const fs::path session = p1.parent_path();
        SdManagerDialog::reset_drag_out_session_for_test();
        const bool gone = !session.empty() && !fs::exists(session) && fs::exists(drag_out_root / "session-RECENT");
        check("SDMW-70", "the drag-out store: a session directory older than 24 h is removed (a symlink named session-* is never followed) when the process's first drag-out makes its own, a one-hour-old one stays; two drags share one session directory (two drag-<n>); the session directory goes when the process ends (the reset stands for it)",
              m1 && m2 && swept && shared && gone, std::to_string(swept) + std::to_string(shared) + std::to_string(gone));
    }
    // SDMW-71: MainWindow passes the style, and an Apply reaches the open window
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        MainWindow win;
        win.set_unattended(true);
        win.set_debugger(rig.dbg.get());
        win.set_emulator(&rig.emu);
        Boxes b;
        AppConfigData want;
        want.machine_type = MachineType::ZX48K;
        want.sdmanager_card = QString::fromStdString(a.p);
        want.sdmanager_host_dir = QString::fromStdString(host.string());
        want.sdmanager_style = sm::Style::Single;   // as --set sdcard_manager.style=single gives it
        win.apply_startup_config(want, false);
        win.sd_manager_action()->trigger();
        SdManagerDialog* d = find_dialog();
        const bool opened_single = d && d->style() == sm::Style::Single && !visible(*d, "host_view") && visible(*d, "drop_hint");
        AppConfigData dual = want;
        dual.sdmanager_style = sm::Style::Dual;
        win.apply_preferences(dual);
        const bool live_dual = d && d->style() == sm::Style::Dual && visible(*d, "host_view") && !visible(*d, "drop_hint");
        win.apply_preferences(want);
        const bool live_single = d && d->style() == sm::Style::Single && !visible(*d, "host_view");
        if (d) { wire(*d, b); d->accept(); }
        QCoreApplication::processEvents();
        win.apply_startup_config(dual, false);
        win.sd_manager_action()->trigger();
        SdManagerDialog* d2 = find_dialog();
        const bool reopened_dual = d2 && d2->style() == sm::Style::Dual && visible(*d2, "host_view");
        if (d2) { wire(*d2, b); d2->accept(); }
        QCoreApplication::processEvents();
        check("SDMW-71", "through the main window: the style in effect (as --set gives it) opens the SD card file manager in Single (host pane hidden); an Apply with Dual switches the open window live and an Apply with Single switches it back; a window opened later uses the style then in effect",
              opened_single && live_dual && live_single && reopened_dual,
              std::to_string(opened_single) + std::to_string(live_dual) + std::to_string(live_single) + std::to_string(reopened_dual));
    }
    // GH #590: files dropped on the MAIN window offer Run It / Copy to the SD Card. Oracle: the issue text (a drop of
    // local files shows the choice after the drop; Run only for one file JNEXT loads; the card is written only after the
    // user confirms the destination) and the behaviour of the paths reused (File > Load, a drop on the card pane).
    const fs::path d590 = fresh_dir("mw590");
    write_host_file(d590 / "a.tap", kHost1);
    write_host_file(d590 / "b.tap", kHost2);
    write_host_file(d590 / "UP.NEX", kX);
    write_host_file(d590 / "z.zip", kX);
    write_host_file(d590 / "t.pok", kX);
    write_host_file(d590 / "x.bas", kX);
    write_host_file(d590 / "u.xyz", kX);
    write_host_file(d590 / "<b>x.tap", kX);
    fs::create_directories(d590 / "dir.tap");
    write_host_file(d590 / "dir.tap" / "inner.bin", kA);
    fs::create_directories(d590 / "folder");
    write_host_file(d590 / "folder" / "f1.bin", kB);
    fs::create_directories(d590 / "folder" / "nested");
    write_host_file(d590 / "folder" / "nested" / "f2.bin", kA);
    std::error_code lec590;
    fs::create_directory_symlink(d590 / "folder", d590 / "linkdir", lec590);
    const bool fifo590 = ::mkfifo((d590 / "fifo.tap").c_str(), 0600) == 0;
    auto p590 = [&](const char* n) { return QString::fromStdString((d590 / n).string()); };
    // 0 enter, 1 move, 2 drop: was it accepted? The source proposes a MOVE with Shift held, as a file manager does;
    // `reported` is the action the window answered with.
    // Any message box that opens is closed and counted: a row that expects none asserts the count is 0, so a
    // mutant that opens one fails the row instead of hanging the suite.
    struct BoxWatch {
        int seen = 0;
        QTimer t;
        BoxWatch()
        {
            QObject::connect(&t, &QTimer::timeout, [this] {
                for (QWidget* w : QApplication::topLevelWidgets())
                    if (auto* mb = qobject_cast<QMessageBox*>(w))
                        if (mb->isVisible()) { ++seen; mb->reject(); }
            });
            t.start(20);
        }
    };
    auto mw_drag = [](MainWindow& w, const QMimeData& m, int kind, Qt::DropAction* reported = nullptr) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        QDragEnterEvent en(DRAG_POS(4, 4), Qt::CopyAction | Qt::MoveAction, &m, Qt::LeftButton, Qt::ShiftModifier);
        QDragMoveEvent mv(DRAG_POS(4, 4), Qt::CopyAction | Qt::MoveAction, &m, Qt::LeftButton, Qt::ShiftModifier);
        QDropEvent dr(QPointF(4, 4), Qt::CopyAction | Qt::MoveAction, &m, Qt::LeftButton, Qt::ShiftModifier);
#else
        QDragEnterEvent en(QPoint(4, 4), Qt::CopyAction | Qt::MoveAction, &m, Qt::LeftButton, Qt::ShiftModifier);
        QDragMoveEvent mv(QPoint(4, 4), Qt::CopyAction | Qt::MoveAction, &m, Qt::LeftButton, Qt::ShiftModifier);
        QDropEvent dr(QPoint(4, 4), Qt::CopyAction | Qt::MoveAction, &m, Qt::LeftButton, Qt::ShiftModifier);
#endif
        QDropEvent* ev = &dr;
        if (kind == 0) ev = &en;
        else if (kind == 1) ev = &mv;
        ev->ignore();
        ev->setDropAction(Qt::MoveAction);
        QCoreApplication::sendEvent(&w, ev);
        if (reported) *reported = ev->dropAction();
        return ev->isAccepted();
    };
    // SDMW-72
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        MainWindow win;
        win.set_debugger(rig.dbg.get());
        win.set_emulator(&rig.emu);
        int calls = 0;
        QStringList got;
        win.set_drop_choice_callback([&](const QStringList& p, bool, bool) { ++calls; got = p; return MainWindow::DropChoice::Cancel; });
        const std::string sha = sha_file(a.p);
        std::unique_ptr<QMimeData> ok(uri_list({(d590 / "a.tap").string()}));
        std::unique_ptr<QMimeData> web(new QMimeData), mixed(new QMimeData), text(new QMimeData);
        web->setUrls({QUrl(QStringLiteral("http://example.invalid/a.nex"))});
        mixed->setUrls({QUrl::fromLocalFile(p590("a.tap")), QUrl(QStringLiteral("http://example.invalid/a.nex"))});
        text->setText(QStringLiteral("hello"));
        std::unique_ptr<QMimeData> own(card_mime(a.p, {"/FILE.BIN"}));
        own->setUrls({QUrl::fromLocalFile(p590("a.tap"))});   // the card's own drag-out carries URLs too
        Qt::DropAction act_en = Qt::MoveAction, act_mv = Qt::MoveAction, act_dr = Qt::MoveAction;
        const bool accepts = win.acceptDrops() && mw_drag(win, *ok, 0, &act_en) && mw_drag(win, *ok, 1, &act_mv);
        bool refused = true;
        for (const QMimeData* m : {web.get(), mixed.get(), text.get(), own.get()})
            refused = refused && !mw_drag(win, *m, 0) && !mw_drag(win, *m, 1) && !mw_drag(win, *m, 2);
        QCoreApplication::processEvents();
        const bool none_yet = calls == 0;
        // a drop reaches the window only after an accepted drag-enter, as in a real drag
        const bool dropped = mw_drag(win, *ok, 0) && mw_drag(win, *ok, 2, &act_dr);
        // never a move: a drop here must not make the source delete the user's files
        const bool copy_only = act_en == Qt::CopyAction && act_mv == Qt::CopyAction && act_dr == Qt::CopyAction;
        const bool deferred = calls == 0;   // a modal question inside the drop handler would stall the drag source
        QCoreApplication::processEvents();
        check("SDMW-72", "real drag-enter, drag-move and drop events on the main window: a local file list is accepted, http alone or mixed with a local file, a mime with no URLs and the card's own drag-out payload are not; an accepted drop asks nothing before it completes, then asks once with exactly the dropped paths; nothing is written to the card; with a Move proposed (Shift held) the window answers Copy at enter, move and drop",
              accepts && refused && none_yet && dropped && copy_only && deferred && calls == 1 && got == QStringList{p590("a.tap")} && sha_file(a.p) == sha,
              std::to_string(accepts) + std::to_string(refused) + std::to_string(none_yet) + std::to_string(dropped) + std::to_string(copy_only) + std::to_string(deferred) + std::to_string(calls));
    }
    // SDMW-73
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        MainWindow win;
        win.set_debugger(rig.dbg.get());
        win.set_emulator(&rig.emu);
        int calls = 0, loads = 0;
        bool can_run = false, can_copy = false;
        win.set_drop_choice_callback([&](const QStringList&, bool r, bool c) { ++calls; can_run = r; can_copy = c; return MainWindow::DropChoice::Cancel; });
        win.set_load_file_callback([&](const std::string&, bool) { ++loads; });
        const std::string sha = sha_file(a.p);
        struct Case { QStringList paths; bool run; const char* what; };
        std::vector<Case> cases = {
            {{p590("a.tap")}, true, "tap"},      {{p590("UP.NEX")}, true, "NEX upper case"}, {{p590("z.zip")}, true, "zip"},
            {{p590("t.pok")}, true, "pok"},      {{p590("x.bas")}, false, "bas"},            {{QString::fromStdString(a.p)}, false, "img"},
            {{p590("u.xyz")}, false, "xyz"},     {{p590("dir.tap")}, false, "folder named .tap"},
            {{p590("a.tap"), p590("b.tap")}, false, "two taps"}, {{p590("linkdir")}, false, "link to a folder"}};
        if (fifo590) cases.push_back({{p590("fifo.tap")}, false, "fifo"});
        std::string bad;
        for (const Case& c : cases) {
            calls = 0;
            win.offer_drop(c.paths);
            if (calls != 1 || can_run != c.run || !can_copy) bad += std::string(c.what) + " ";
        }
        // no card: Run only, or nothing at all (a message in the status bar, no question)
        Rig rig2(true);
        MainWindow win2;
        win2.set_debugger(rig2.dbg.get());
        win2.set_emulator(&rig2.emu);
        int calls2 = 0;
        bool run2 = false, copy2 = true;
        win2.set_drop_choice_callback([&](const QStringList&, bool r, bool c) { ++calls2; run2 = r; copy2 = c; return MainWindow::DropChoice::Cancel; });
        win2.offer_drop({p590("a.tap")});
        const bool run_only = calls2 == 1 && run2 && !copy2;
        win2.statusBar()->clearMessage();
        win2.offer_drop({p590("u.xyz")});
        const bool nothing = calls2 == 1 && !win2.statusBar()->currentMessage().isEmpty();
        check("SDMW-73", "what a drop offers, as passed to the question: Run It for exactly one regular file of a type JNEXT loads (.tap, upper-case .NEX, .zip, .pok), never for .bas, a card image, an unknown extension, a folder (even one named .tap), several files, a FIFO or a link to a folder; Copy exactly when a card is mounted; with no card and nothing to run no question is asked and the status bar says so; nothing is loaded",
              bad.empty() && cases.size() >= 10 && run_only && nothing && loads == 0 && sha_file(a.p) == sha && !find_dialog(),
              bad + std::to_string(run_only) + std::to_string(nothing) + std::to_string(loads));
    }
    // SDMW-74: the REAL question
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        MainWindow win;
        win.set_debugger(rig.dbg.get());
        win.set_emulator(&rig.emu);
        int loads = 0;
        win.set_load_file_callback([&](const std::string&, bool) { ++loads; });
        const std::string sha = sha_file(a.p);
        struct Seen { std::string text, info, buttons, def, esc; bool plain = false, found = false; };
        auto ask = [&](const QStringList& paths, bool can_run, bool can_copy, const char* click, Seen& s) {
            auto* t = new QTimer;
            QObject::connect(t, &QTimer::timeout, [&s, t, click] {
                for (QWidget* w : QApplication::topLevelWidgets()) {
                    auto* mb = qobject_cast<QMessageBox*>(w);
                    if (!mb || !mb->isVisible()) continue;
                    s.found = true;
                    s.text = mb->text().toStdString();
                    s.info = mb->informativeText().toStdString();
                    s.plain = mb->textFormat() == Qt::PlainText;
                    auto clean = [](QAbstractButton* b) { return b ? b->text().remove(QLatin1Char('&')).toStdString() : std::string("-"); };
                    std::vector<std::string> names;   // the style lays the buttons out by role: compare the set
                    for (QAbstractButton* b : mb->buttons()) names.push_back(clean(b));
                    std::sort(names.begin(), names.end());
                    for (const std::string& n : names) s.buttons += n + "|";
                    s.def = clean(mb->defaultButton());
                    s.esc = clean(mb->escapeButton());
                    QAbstractButton* target = nullptr;
                    for (QAbstractButton* b : mb->buttons())
                        if (clean(b).find(click) != std::string::npos) target = b;
                    if (target) target->click(); else mb->reject();
                    t->stop();
                    t->deleteLater();
                    return;
                }
            });
            t->start(20);
            return win.drop_choice_dialog(paths, can_run, can_copy);
        };
        Seen s1, s2, s3, s4, s5;
        const auto c1 = ask({p590("a.tap")}, true, true, "Cancel", s1);
        const auto c2 = ask({p590("folder")}, false, true, "Cancel", s2);
        const auto c3 = ask({p590("<b>x.tap")}, true, true, "Cancel", s3);
        const auto c4 = ask({p590("a.tap")}, true, true, "Run It", s4);
        const auto c5 = ask({p590("a.tap"), p590("b.tap")}, false, true, "Copy", s5);
        const bool three = s1.buttons == "Cancel|Copy to the SD Card...|Run It|" && s1.def == "Cancel" && s1.esc == "Cancel" && s1.plain &&
                           c1 == MainWindow::DropChoice::Cancel && s1.info.find("replaces") != std::string::npos;
        const bool no_run = s2.found && s2.buttons == "Cancel|Copy to the SD Card...|" && s2.info.empty() && c2 == MainWindow::DropChoice::Cancel;
        const bool literal = c3 == MainWindow::DropChoice::Cancel && s3.found && s3.plain && s3.text.find("<b>x.tap") != std::string::npos;
        const bool picks = c4 == MainWindow::DropChoice::Run && c5 == MainWindow::DropChoice::Copy && s5.text.find("2 items") != std::string::npos;
        Seen s6;
        ask({p590("t.pok")}, true, true, "Cancel", s6);
        // a .pok opens its trainers for the running program and resets nothing: no "replaces" warning
        check("SDMW-83", "the real drop question for one .pok still offers Run It but does not say it replaces what is running (it opens the trainers and resets nothing)",
              s6.found && s6.buttons == "Cancel|Copy to the SD Card...|Run It|" && s6.info.empty(), s6.info + " [" + s6.buttons + "]");
        check("SDMW-74", "the real drop question: one file with a card shows Run It, Copy to the SD Card... and Cancel, Cancel is the default and the Escape button, the text is plain; a folder shows no Run It; a name like <b>x.tap shows literally; the buttons return their own choice and several files say how many; nothing is loaded, no manager opens and the card is unchanged",
              three && no_run && literal && picks && loads == 0 && !find_dialog() && sha_file(a.p) == sha,
              std::to_string(three) + std::to_string(no_run) + std::to_string(literal) + std::to_string(picks) + " [" + s1.buttons + "] " + s1.def);
    }
    // SDMW-75
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        MainWindow win;
        win.set_debugger(rig.dbg.get());
        win.set_emulator(&rig.emu);
        std::vector<std::string> loaded;
        win.set_load_file_callback([&](const std::string& f, bool) { loaded.push_back(f); });
        const std::string sha = sha_file(a.p);
        auto choice = MainWindow::DropChoice::Run;
        win.set_drop_choice_callback([&](const QStringList&, bool, bool) { return choice; });
        win.offer_drop({p590("a.tap")});
        const bool once = loaded == std::vector<std::string>{(d590 / "a.tap").string()};
        win.load_finished((d590 / "a.tap").string(), true);
        QCoreApplication::processEvents();
        AppConfig saved(AppConfig::default_config_path());
        saved.load();
        const bool recent = saved.data().recent_files.contains(p590("a.tap"));
        loaded.clear();
        BoxWatch watch;
        win.offer_drop({p590("folder")});   // a lying callback: Run for a folder
        win.offer_drop({p590("x.bas"), p590("a.tap")});   // and for two files
        win.offer_drop({p590("a.tap"), p590("b.tap")});   // and for two files that would each load
        const bool lying = loaded.empty() && watch.seen == 0;
        check("SDMW-75", "Run It on one .tap hands exactly that path to the load, once, as File > Load does, and it joins Recent Files when the load finishes; a Run answer for a folder or for two files (not offered) loads nothing; no manager opens and the card is unchanged",
              once && recent && lying && !find_dialog() && sha_file(a.p) == sha,
              std::to_string(once) + std::to_string(recent) + std::to_string(lying));
    }
    // SDMW-76
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        MainWindow win;
        win.set_debugger(rig.dbg.get());
        win.set_emulator(&rig.emu);
        int loads = 0;
        win.set_load_file_callback([&](const std::string&, bool) { ++loads; });
        win.set_drop_choice_callback([&](const QStringList&, bool, bool) { return MainWindow::DropChoice::Copy; });
        const std::string sha = sha_file(a.p);
        const QStringList paths{p590("u.xyz"), p590("folder")};
        BoxWatch watch;
        win.offer_drop(paths);
        SdManagerDialog* d = find_dialog();
        const bool opened = d && d->pending_copy() == paths;
        auto* bar = d ? d->findChild<QWidget*>(QStringLiteral("pending_bar")) : nullptr;
        const bool bar_shown = bar && bar->isVisible();
        const bool untouched = sha_file(a.p) == sha;   // nothing is written before Copy Here
        win.offer_drop(paths);   // a second drop raises the SAME window
        int dialogs = 0;
        for (QWidget* w : QApplication::topLevelWidgets()) if (qobject_cast<SdManagerDialog*>(w)) ++dialogs;
        bool copied = false, cleared = false, hidden = false, source = false;
        Boxes b;
        if (d) {
            wire(*d, b);
            enter_card(*d, "GAMES");
            copied = d->copy_pending();
            const std::string tail = "/GAMES";
            cleared = d->pending_copy().isEmpty();
            hidden = bar && !bar->isVisible();
            copied = copied && on_card(a.p, tail + "/u.xyz") && on_card(a.p, tail + "/folder/f1.bin") && on_card(a.p, tail + "/folder/nested/f2.bin");
            source = fs::exists(d590 / "u.xyz") && fs::exists(d590 / "folder" / "f1.bin");   // a copy, never a move
            d->accept();
        }
        QCoreApplication::processEvents();
        check("SDMW-76", "Copy to the SD Card...: the ONE file manager opens (a second drop raises the same window) holding the dropped paths with its bar shown and writes nothing; after the user opens a card folder, Copy Here puts the file and the folder (recursively) there, clears the pending copy and hides the bar; the sources stay; no cold boot, no pause, nothing loaded",
              opened && bar_shown && untouched && watch.seen == 0 && dialogs == 1 && copied && cleared && hidden && source && rig.boots == 0 && !rig.dbg->state().paused && loads == 0,
              std::to_string(opened) + std::to_string(bar_shown) + std::to_string(untouched) + std::to_string(dialogs) + std::to_string(copied) +
                  std::to_string(cleared) + std::to_string(hidden) + std::to_string(source));
    }
    // SDMW-77
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d, b);
        bool busy = false;
        d.set_card_busy([&] { return busy; });
        const std::string sha = sha_file(a.p);
        auto* here = child<QPushButton>(d, "pending_copy_here");
        auto* bar = child<QWidget>(d, "pending_bar");
        auto* ro = child<QCheckBox>(d, "read_only_box");
        const QStringList one{p590("u.xyz")};
        // (a) Cancel
        d.set_pending_copy(one);
        const bool shown = bar->isVisible() && here->isEnabled();
        child<QPushButton>(d, "pending_cancel")->click();
        const bool a_ok = shown && d.pending_copy().isEmpty() && !bar->isVisible() && !d.copy_pending() && sha_file(a.p) == sha && !on_card(a.p, "/u.xyz");
        // (b) closing the window
        {
            SdManagerDialog d2(rig.emu, none_remembered(), QString::fromStdString(host.string()));
            wire(d2, b);
            d2.set_pending_copy(one);
            d2.accept();
        }
        const bool b_ok = sha_file(a.p) == sha;
        // (c) Read-only ticked: disabled, refused with the reason, kept; unticked, it copies
        d.set_pending_copy(one);
        ro->setChecked(true);
        const size_t boxes0 = b.titles.size();
        const bool c_dis = !here->isEnabled() && !d.copy_pending();
        const bool c_said = b.titles.size() == boxes0 + 1 && b.texts.back().find("Read-only box is ticked") != std::string::npos;
        const bool c_kept = d.pending_copy() == one && bar->isVisible() && sha_file(a.p) == sha;
        ro->setChecked(false);
        const bool c_en = here->isEnabled();
        // (d) busy: disabled, no card call, no box, kept
        busy = true;
        d.refresh();
        const size_t boxes1 = b.titles.size();
        const bool d_dis = !here->isEnabled() && !d.copy_pending() && b.titles.size() == boxes1 && d.pending_copy() == one && sha_file(a.p) == sha;
        busy = false;
        d.refresh();
        const bool d_back = here->isEnabled() && d.copy_pending() && on_card(a.p, "/u.xyz") && d.pending_copy().isEmpty();
        check("SDMW-77", "no card write without the confirmation: Cancel clears the pending copy and hides the bar, closing the window writes nothing; with the Read-only box ticked Copy Here is disabled and a copy is refused with the reason while the pending copy is kept, and it copies once unticked; while a card operation is busy Copy Here is disabled and nothing is asked or written",
              a_ok && b_ok && c_dis && c_said && c_kept && c_en && d_dis && d_back,
              std::to_string(a_ok) + std::to_string(b_ok) + std::to_string(c_dis) + std::to_string(c_said) + std::to_string(c_kept) + std::to_string(c_en) +
                  std::to_string(d_dis) + std::to_string(d_back));
    }
    // SDMW-78
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        const fs::path hd = fresh_dir("p78");
        write_host_file(hd / "FILE.BIN", kX);   // the card's root already holds a FILE.BIN with other bytes
        write_host_file(hd / "rec.bin", kX);
        held_files::Hold hold((hd / "rec.bin").string());
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d, b);
        b.answer = [](const QString&) { return QMessageBox::No; };
        d.set_pending_copy({QString::fromStdString((hd / "FILE.BIN").string())});
        d.copy_pending();
        const bool asked = b.count("Already exists") == 1;
        const bool kept_old = extracted(a.p, "/FILE.BIN") == Tree{{"FILE.BIN", kFileBin}};
        b.titles.clear();
        b.texts.clear();
        const std::string sha = sha_file(a.p);
        d.set_pending_copy({QString::fromStdString((hd / "rec.bin").string()), QString::fromStdString(a.p)});
        d.copy_pending();
        const bool refused = !on_card(a.p, "/rec.bin") && !b.texts.empty() && b.texts.back().find("emulator is using") != std::string::npos;
        check("SDMW-78", "the reused questions: a pending file whose name exists in the folder asks 'Already exists' and No leaves the card's file as it was; a held host file (the mounted image, a file the emulator is using) in the pending copy is refused with the reason and nothing is written",
              asked && kept_old && refused && sha_file(a.p) == sha, std::to_string(asked) + std::to_string(kept_old) + std::to_string(refused));
    }
    // SDMW-84..86 (GH #595): Single pane's New Folder sits on the card path row; no drive selector off Windows.
    // Oracle: the issue's spec (the button on the card's folder line, right-aligned, the list the whole width).
    {
        auto single_geometry = [&](SdManagerDialog& d, std::string& why) {
            auto* nf = child<QPushButton>(d, "new_folder_on_card");
            auto* cp = child<QLabel>(d, "card_path");
            auto* cv = child<QListView>(d, "card_view");
            if (!nf || !cp || !cv) { why = "missing widget"; return false; }
            auto x = [&](QWidget* w) { return w->mapTo(&d, QPoint(0, 0)).x(); };
            auto y = [&](QWidget* w) { return w->mapTo(&d, QPoint(0, 0)).y(); };
            const bool vis = nf->isVisible();
            const bool row = std::abs((y(nf) + nf->height() / 2) - (y(cp) + cp->height() / 2)) <= 1 && y(nf) + nf->height() <= y(cv);
            const bool left_of = x(cp) + cp->width() <= x(nf);
            const bool right_aligned = x(nf) + nf->width() == x(cv) + cv->width();
            const bool natural = nf->width() == nf->sizeHint().width();
            const bool edge = x(cv) + cv->width() == d.width() - d.layout()->contentsMargins().right();
            why = std::string("vis=") + (vis ? "1" : "0") + " row=" + (row ? "1" : "0") + " left=" + (left_of ? "1" : "0") +
                  " ralign=" + (right_aligned ? "1" : "0") + " natural=" + (natural ? "1" : "0") + " edge=" + (edge ? "1" : "0") +
                  " nf.x=" + std::to_string(x(nf)) + " nf.w=" + std::to_string(nf->width()) + " cv.x=" + std::to_string(x(cv)) +
                  " cv.w=" + std::to_string(cv->width()) + " d.w=" + std::to_string(d.width());
            return vis && row && left_of && right_aligned && natural && edge;
        };
        auto dual_geometry = [&](SdManagerDialog& d, std::string& why) {
            auto* nf = child<QPushButton>(d, "new_folder_on_card");
            auto* nh = child<QPushButton>(d, "new_folder_on_host");
            auto* ch = child<QPushButton>(d, "copy_to_host");
            auto* cc = child<QPushButton>(d, "copy_to_card");
            auto* cp = child<QLabel>(d, "card_path");
            auto* cv = child<QListView>(d, "card_view");
            auto* hv = child<QListView>(d, "host_view");
            if (!nf || !nh || !ch || !cc || !cp || !cv || !hv) { why = "missing widget"; return false; }
            auto x = [&](QWidget* w) { return w->mapTo(&d, QPoint(0, 0)).x(); };
            auto y = [&](QWidget* w) { return w->mapTo(&d, QPoint(0, 0)).y(); };
            const bool between = x(nf) >= x(cv) + cv->width() && x(nf) + nf->width() <= x(hv);
            const bool order = y(ch) < y(cc) && y(cc) < y(nh) && y(nh) < y(nf);
            const bool off_row = !(y(nf) < y(cv));   // not on the path row above the list
            const bool aligned = y(cv) == y(hv) && cv->size() == hv->size();
            const bool text = nf->text() == QStringLiteral("< New Folder");
            why = std::string("between=") + (between ? "1" : "0") + " order=" + (order ? "1" : "0") + " off_row=" + (off_row ? "1" : "0") +
                  " aligned=" + (aligned ? "1" : "0") + " text=" + (text ? "1" : "0");
            (void)cp;
            return between && order && off_row && aligned && text;
        };
        {
            Img a(G);
            Rig rig;
            rig.emu.sd_card().mount(a.p, false);
            Boxes b;
            SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()), nullptr, sm::Style::Single);
            wire(d, b);
            d.show();
            QCoreApplication::processEvents();
            std::string why;
            const bool ok = single_geometry(d, why);
            check("SDMW-84", "in Single pane the New Folder button is on the card path line, right of the path, right-aligned with the list at its natural width, and the list reaches the window's right content edge",
                  ok, why);
        }
        {
            Img a(G);
            Rig rig;
            rig.emu.sd_card().mount(a.p, false);
            Boxes b;
            SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
            wire(d, b);
            d.show();
            QCoreApplication::processEvents();
            std::string w1, w2, w3, w4;
            const bool d0 = dual_geometry(d, w1);
            d.set_style(sm::Style::Single);
            QCoreApplication::processEvents();
            const bool s1 = single_geometry(d, w2);
            d.set_style(sm::Style::Dual);
            QCoreApplication::processEvents();
            const bool d1 = dual_geometry(d, w3);
            SdManagerDialog e(rig.emu, none_remembered(), QString::fromStdString(host.string()), nullptr, sm::Style::Single);
            wire(e, b);
            e.show();
            QCoreApplication::processEvents();
            e.set_style(sm::Style::Dual);
            QCoreApplication::processEvents();
            const bool d2 = dual_geometry(e, w4);
            check("SDMW-85", "switching the style live moves the one New Folder button both ways: Dual (between the panes under the host button, nothing on the path line, panes aligned) to Single (on the card path line) and back, and a window built in Single and switched to Dual has the Dual layout",
                  d0 && s1 && d1 && d2, w1 + " | " + w2 + " | " + w3 + " | " + w4);
        }
        {
            Img a(G);
            Rig rig;
            rig.emu.sd_card().mount(a.p, false);
            Boxes b;
            SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
            wire(d, b);
            const auto combos = d.findChildren<QComboBox*>();
            const bool only_slot = combos.size() == 1 && combos[0]->objectName() == QStringLiteral("slot_combo");
            check("SDMW-86", "off Windows the window has no drive selector: no child named host_drive_combo, and the slot combo is its only combo box",
                  !d.findChild<QObject*>(QStringLiteral("host_drive_combo")) && only_slot, std::to_string(combos.size()) + " combos");
        }
    }
    // Oracle: the issue's final mockup (Copy Here and Cancel at the bottom right, horizontal, in that order, no Close) and
    // QDialog's rule that Return presses the visible, enabled default button.
    {
        // SDMW-87
        auto geometry = [&](SdManagerDialog& d, std::string& why) {
            auto* here = child<QPushButton>(d, "pending_copy_here");
            auto* cancel = child<QPushButton>(d, "pending_cancel");
            auto* close = child<QPushButton>(d, "close_button");
            auto* bar = child<QWidget>(d, "pending_bar");
            auto* label = child<QLabel>(d, "pending_label");
            auto* cv = child<QListView>(d, "card_view");
            auto* slot = child<QComboBox>(d, "slot_combo");
            if (!here || !cancel || !close || !bar || !label || !cv || !slot) { why = "missing widget"; return false; }
            auto pt = [&](QWidget* w) { return w->mapTo(&d, QPoint(0, 0)); };
            auto cy = [&](QWidget* w) { return pt(w).y() + w->height() / 2; };
            const bool shown = here->isVisible() && cancel->isVisible() && !close->isVisible();
            const bool below = pt(here).y() >= pt(cv).y() + cv->height() && pt(cancel).y() >= pt(cv).y() + cv->height();
            const bool row = std::abs(cy(here) - cy(slot)) <= 2 && std::abs(cy(cancel) - cy(slot)) <= 2;
            const bool order = pt(here).x() + here->width() <= pt(cancel).x();
            const bool right = pt(cancel).x() + cancel->width() == d.width() - d.layout()->contentsMargins().right();
            const bool out_of_bar = !bar->isAncestorOf(here) && !bar->isAncestorOf(cancel);
            const bool line = label->isVisible() && pt(label).y() + label->height() <= pt(cv).y();
            why = std::string("shown=") + (shown ? "1" : "0") + " below=" + (below ? "1" : "0") + " row=" + (row ? "1" : "0") +
                  " order=" + (order ? "1" : "0") + " right=" + (right ? "1" : "0") + " out_of_bar=" + (out_of_bar ? "1" : "0") +
                  " line=" + (line ? "1" : "0");
            return shown && below && row && order && right && out_of_bar && line;
        };
        bool all = true;
        std::string whys;
        for (int k = 0; k < 4; ++k) {
            Img a(G);
            Rig rig;
            rig.emu.sd_card().mount(a.p, false);
            Boxes b;
            const sm::Style built = (k == 0 || k == 3) ? sm::Style::Single : sm::Style::Dual;
            SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()), nullptr, built);
            wire(d, b);
            d.show();
            QCoreApplication::processEvents();
            const int w0 = d.width();
            const bool idle = !child<QPushButton>(d, "pending_copy_here")->isVisible() && !child<QPushButton>(d, "pending_cancel")->isVisible() &&
                              child<QPushButton>(d, "close_button")->isVisible();   // before any copy waits: Close only
            d.set_pending_copy({p590("u.xyz")});
            QCoreApplication::processEvents();
            if (k >= 2) {   // a live style switch with the copy pending
                d.set_style(built == sm::Style::Single ? sm::Style::Dual : sm::Style::Single);
                QCoreApplication::processEvents();
            }
            std::string why;
            const bool ok = geometry(d, why);
            const bool same_w = k >= 2 || d.width() == w0;
            all = all && ok && same_w && idle;
            whys += std::to_string(k) + ":" + why + (same_w ? "" : " width_changed") + (idle ? "" : " idle_wrong") + " | ";
        }
        check("SDMW-87", "with a copy waiting, Copy Here and Cancel are in the bottom row on the slot selector's row, Copy Here left of Cancel, Cancel at the window's right content edge where Close was, outside the pending line's bar, and Close is not shown; the line naming the files stays over the card list; in Single, in Dual and after a live style switch either way; the window keeps its width; before any copy waits, in both styles, Copy Here and Cancel are hidden and Close is shown",
              all, whys);
    }
    {
        // SDMW-88
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d, b);
        d.show();
        QCoreApplication::processEvents();
        auto* here = child<QPushButton>(d, "pending_copy_here");
        auto* cancel = child<QPushButton>(d, "pending_cancel");
        auto* close = child<QPushButton>(d, "close_button");
        auto* ro = child<QCheckBox>(d, "read_only_box");
        const QRect close0(close->mapTo(&d, QPoint(0, 0)), close->size());
        auto back = [&] {
            QCoreApplication::processEvents();
            return !here->isVisible() && !cancel->isVisible() && close->isVisible() &&
                   QRect(close->mapTo(&d, QPoint(0, 0)), close->size()) == close0;
        };
        const std::string sha = sha_file(a.p);
        const QStringList one{p590("u.xyz")};
        const bool idle = !here->isVisible() && !cancel->isVisible() && close->isVisible();   // a fresh window: Close only
        d.set_pending_copy(one);
        cancel->click();
        const bool a_ok = back() && d.pending_copy().isEmpty() && sha_file(a.p) == sha;
        d.set_pending_copy(one);
        enter_card(d, "GAMES");
        here->click();
        const bool b_ok = back() && d.pending_copy().isEmpty() && on_card(a.p, "/GAMES/u.xyz");
        const std::string sha2 = sha_file(a.p);
        d.set_pending_copy({p590("x.bas")});
        ro->setChecked(true);
        const bool refused = !d.copy_pending();
        QCoreApplication::processEvents();
        const bool c_kept = refused && here->isVisible() && cancel->isVisible() && !close->isVisible() && !here->isEnabled() &&
                            d.pending_copy() == QStringList{p590("x.bas")} && sha_file(a.p) == sha2;
        ro->setChecked(false);
        const bool c_en = here->isEnabled();
        check("SDMW-88", "Close is alone in a fresh window and comes back, in its old place, when the copy ends and only then: after Cancel and after a successful Copy Here the two buttons are hidden; a refused Copy Here (Read-only ticked) keeps both buttons, Close hidden and the card untouched, and Copy Here is enabled again once unticked",
              idle && a_ok && b_ok && c_kept && c_en,
              std::to_string(idle) + std::to_string(a_ok) + std::to_string(b_ok) + std::to_string(c_kept) + std::to_string(c_en));
    }
    {
        // SDMW-89
        auto run = [&](sm::Style style, bool pending, bool read_only, bool& copied_to_host, bool& written, bool& kept, bool& no_box) {
            Img a(G);
            Rig rig;
            rig.emu.sd_card().mount(a.p, false);
            Boxes b;
            SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()), nullptr, style);
            wire(d, b);
            d.show();
            QCoreApplication::processEvents();
            const std::string sha = sha_file(a.p);
            const Tree host0 = tree_of(host);
            if (pending) d.set_pending_copy({p590("u.xyz")});
            else select_card(d, {"FILE.BIN"});
            child<QCheckBox>(d, "read_only_box")->setChecked(read_only);
            QCoreApplication::processEvents();
            const size_t boxes0 = b.titles.size();
            QTest::keyClick(child<QCheckBox>(d, "read_only_box"), Qt::Key_Return);
            QCoreApplication::processEvents();
            copied_to_host = tree_of(host) != host0;
            written = sha_file(a.p) != sha;
            kept = !d.pending_copy().isEmpty();
            no_box = b.titles.size() == boxes0;
            return on_card(a.p, "/u.xyz");
        };
        bool h1, w1, k1, n1, h2, w2, k2, n2, h3, w3, k3, n3, h4, w4, k4, n4;
        (void)w2; (void)w3; (void)k1;
        const bool a_ok = !run(sm::Style::Dual, false, false, h1, w1, k1, n1) && !h1 && !w1 && n1;
        const bool b_on = run(sm::Style::Dual, true, false, h2, w2, k2, n2);
        const bool b_ok = b_on && !k2 && !h2 && n2;
        const bool c_on = run(sm::Style::Single, true, false, h3, w3, k3, n3);
        const bool c_ok = c_on && !k3 && !h3 && n3;
        const bool d_on = run(sm::Style::Dual, true, true, h4, w4, k4, n4);
        const bool d_ok = !d_on && !w4 && k4 && !h4 && n4;
        check("SDMW-89", "Return presses Copy Here only while a copy waits and it is enabled: with nothing pending it does nothing in Dual (no copy of the card selection to the host, card unchanged); with a copy pending it copies in Dual and in Single and clears the pending copy; with Read-only ticked it writes nothing and keeps the copy",
              a_ok && b_ok && c_ok && d_ok,
              std::to_string(a_ok) + std::to_string(b_ok) + std::to_string(c_ok) + std::to_string(d_ok));
    }
    // GH #640: New Card Image... (SDMW-90..95). Oracle: the plan and sdcard_manager.h: the button sits in the bottom row of both
    // styles, writes no slot's card (so a read-only card or an empty slot does not disable it) and is off while a card
    // operation runs; two questions (size, file), nothing made on a cancel, an existing file refused and left as it is.
    {
        auto setup = [&](SdManagerDialog& d, Boxes& b, std::optional<QString> size, std::optional<QString> path) {
            wire(d, b);
            d.set_text_hook_for_test([size](const QString&, const QString&, const QString&) { return size; });
            d.set_save_hook_for_test([path](const QString&, const QString&) { return path; });
        };
        {
            bool all = true;
            std::string detail;
            for (sm::Style style : {sm::Style::Dual, sm::Style::Single}) {
                Img a(G);
                Rig rig;
                rig.emu.sd_card().mount(a.p, false);
                SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()), nullptr, style);
                d.stop_polling_for_test();
                d.show();
                QCoreApplication::processEvents();
                auto* btn = child<QPushButton>(d, "new_card_image");
                const bool ok = btn && btn->text() == QStringLiteral("New Card Image...") && btn->isVisible() &&
                                btn->parentWidget() == child<QPushButton>(d, "close_button")->parentWidget();
                all = all && ok;
                detail += std::to_string(ok);
            }
            check("SDMW-90", "the New Card Image... button exists in Dual and in Single, visible, in the same row as Close",
                  all, detail);
        }
        {
            Img a(G);
            Rig rig;
            rig.emu.sd_card().mount(a.p, false);
            SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
            d.stop_polling_for_test();
            d.show();
            QCoreApplication::processEvents();
            auto* btn = child<QPushButton>(d, "new_card_image");
            child<QCheckBox>(d, "read_only_box")->setChecked(true);
            QCoreApplication::processEvents();
            const bool ro_en = btn->isEnabled();
            bool busy = true;
            d.set_card_busy([&busy] { return busy; });
            d.refresh();
            QCoreApplication::processEvents();
            const bool busy_off = !btn->isEnabled();
            busy = false;
            d.refresh();
            QCoreApplication::processEvents();
            const bool back = btn->isEnabled();
            Rig rig2;
            SdManagerDialog e(rig2.emu, none_remembered(), QString::fromStdString(host.string()));
            e.stop_polling_for_test();
            e.show();
            QCoreApplication::processEvents();
            const bool empty_en = child<QPushButton>(e, "new_card_image")->isEnabled();
            check("SDMW-91", "New Card Image... is enabled with a read-only card and with both slots empty, disabled while a card operation runs and enabled again after",
                  ro_en && busy_off && back && empty_en,
                  std::to_string(ro_en) + std::to_string(busy_off) + std::to_string(back) + std::to_string(empty_en));
        }
        const std::string newp = (host / "newcard-640.img").string();
        std::error_code rmec;
        fs::remove(newp, rmec);
        {
            Img a(G);
            Rig rig;
            rig.emu.sd_card().mount(a.p, false);
            Boxes b;
            SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
            setup(d, b, QStringLiteral("256 MB"), QString::fromStdString(newp));
            d.show();
            QCoreApplication::processEvents();
            const std::string sha = sha_file(a.p);
            const size_t boxes0 = b.titles.size();
            d.new_card_image();
            QCoreApplication::processEvents();
            std::error_code ec;
            uint32_t lba = 0;
            const bool made = fs::exists(newp) && fs::file_size(newp, ec) == (256ull << 20) && fat32_find_partition(newp, lba) && lba == 63;
            const bool one_box = b.titles.size() == boxes0 + 1 && b.texts.back().find("empty FAT32") != std::string::npos;
            check("SDMW-92", "size '256 MB' and a free path through the hooks: the file exists, 256 MiB, a FAT32 card, and one success box says it is empty",
                  made && one_box && sha_file(a.p) == sha, std::to_string(made) + std::to_string(one_box));
        }
        {
            Img a(G);
            Rig rig;
            rig.emu.sd_card().mount(a.p, false);
            const std::string never = (host / "never-640.img").string();
            bool all = true;
            for (int which = 0; which < 2; ++which) {
                Boxes b;
                SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
                setup(d, b, which == 0 ? std::nullopt : std::optional<QString>(QStringLiteral("64 MB")),
                      std::optional<QString>());
                d.show();
                QCoreApplication::processEvents();
                const size_t boxes0 = b.titles.size();
                d.new_card_image();
                all = all && b.titles.size() == boxes0 && !fs::exists(never) && !fs::exists(host / "sdcard.img");
            }
            check("SDMW-93", "cancel at the size question and cancel at the file question: no file, no box", all);
        }
        {
            Img a(G);
            Rig rig;
            rig.emu.sd_card().mount(a.p, false);
            Boxes b;
            SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
            setup(d, b, QStringLiteral("64 MB"), QString::fromStdString(newp));   // newp exists since SDMW-92
            d.show();
            QCoreApplication::processEvents();
            const std::string before = sha_file(newp);
            const size_t boxes0 = b.titles.size();
            d.new_card_image();
            check("SDMW-94", "a path that exists: one refusal box naming the cause, the file's bytes unchanged",
                  b.titles.size() == boxes0 + 1 && b.texts.back().find("exists") != std::string::npos && sha_file(newp) == before,
                  b.texts.empty() ? std::string() : b.texts.back());
        }
        {
            Img a(G);
            Rig rig;
            rig.emu.sd_card().mount(a.p, false);
            Boxes b;
            SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
            setup(d, b, QStringLiteral("64 MB"), QString::fromStdString((host / "other-640.img").string()));
            d.show();
            QCoreApplication::processEvents();
            const std::string sha = sha_file(a.p);
            const int slot = d.slot();
            d.new_card_image();
            const bool same = sha_file(a.p) == sha && d.slot() == slot && !fs::is_empty(host);
            std::error_code ec;
            fs::remove(host / "other-640.img", ec);
            fs::remove(newp, ec);
            check("SDMW-95", "the mounted slot card is byte-identical across a creation and the shown slot did not change", same);
        }
    }
    // GH #640 review round 1: the button across a pending copy, the size-cancel alone, the busy guard, the held files.
    {
        // SDMW-96
        bool all = true;
        std::string detail;
        for (sm::Style style : {sm::Style::Dual, sm::Style::Single}) {
            Img a(G);
            Rig rig;
            rig.emu.sd_card().mount(a.p, false);
            Boxes b;
            SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()), nullptr, style);
            wire(d, b);
            d.stop_polling_for_test();
            d.show();
            QCoreApplication::processEvents();
            auto* btn = child<QPushButton>(d, "new_card_image");
            const bool idle = btn->isVisible();
            d.set_pending_copy({p590("u.xyz")});
            QCoreApplication::processEvents();
            const bool hidden = !btn->isVisible();
            child<QPushButton>(d, "pending_cancel")->click();
            QCoreApplication::processEvents();
            const bool after_cancel = btn->isVisible();
            d.set_pending_copy({p590("u.xyz")});
            QCoreApplication::processEvents();
            const bool hidden2 = !btn->isVisible();
            enter_card(d, "GAMES");
            const bool copied = d.copy_pending();
            QCoreApplication::processEvents();
            const bool after_copy = copied && btn->isVisible() && btn->isEnabled();
            const bool ok = idle && hidden && after_cancel && hidden2 && after_copy;
            all = all && ok;
            detail += std::to_string(idle) + std::to_string(hidden) + std::to_string(after_cancel) + std::to_string(hidden2) +
                      std::to_string(after_copy) + " ";
        }
        check("SDMW-96", "New Card Image... is hidden while a copy waits and visible and enabled again after Cancel and after a successful Copy Here, in Dual and in Single",
              all, detail);
    }
    {
        // SDMW-97
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d, b);
        const std::string free_path = (host / "size-cancel-640.img").string();
        std::error_code ec;
        fs::remove(free_path, ec);
        int save_calls = 0;
        d.set_text_hook_for_test([](const QString&, const QString&, const QString&) { return std::optional<QString>(); });
        d.set_save_hook_for_test([&](const QString&, const QString&) { ++save_calls; return std::optional<QString>(QString::fromStdString(free_path)); });
        d.show();
        QCoreApplication::processEvents();
        const size_t boxes0 = b.titles.size();
        d.new_card_image();
        check("SDMW-97", "cancel at the size question alone (the file hook would give a free path): the file question is never asked, no file, no box",
              save_calls == 0 && !fs::exists(free_path) && b.titles.size() == boxes0,
              std::to_string(save_calls) + std::to_string(fs::exists(free_path)));
    }
    {
        // SDMW-98
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        const std::string p1 = (host / "busy1-640.img").string();
        const std::string p2 = (host / "busy2-640.img").string();
        std::error_code ec;
        fs::remove(p1, ec);
        fs::remove(p2, ec);
        // (a) busy from the start: no question, no file, no box
        int asked = 0;
        bool busy = true;
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d, b);
        d.set_card_busy([&busy] { return busy; });
        d.set_text_hook_for_test([&](const QString&, const QString&, const QString&) { ++asked; return std::optional<QString>(QStringLiteral("64 MB")); });
        d.set_save_hook_for_test([&](const QString&, const QString&) { ++asked; return std::optional<QString>(QString::fromStdString(p1)); });
        d.show();
        QCoreApplication::processEvents();
        const size_t boxes0 = b.titles.size();
        d.new_card_image();
        const bool a_ok = asked == 0 && !fs::exists(p1) && b.titles.size() == boxes0;
        // (b) a card operation starts while the questions are open: nothing is made
        busy = false;
        d.set_save_hook_for_test([&](const QString&, const QString&) { busy = true; return std::optional<QString>(QString::fromStdString(p2)); });
        d.new_card_image();
        const bool b_ok = !fs::exists(p2) && b.titles.size() == boxes0;
        check("SDMW-98", "new_card_image() while a card operation runs asks nothing and makes nothing, and one that starts during the questions makes nothing either",
              a_ok && b_ok, std::to_string(a_ok) + std::to_string(b_ok));
    }
    {
        // SDMW-99
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        const std::string held = (host / "held-640.img").string();   // held but not made yet, as a slot's writes file before its first commit
        std::error_code ec;
        fs::remove(held, ec);
        held_files::Hold hold(held);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d, b);
        d.set_text_hook_for_test([](const QString&, const QString&, const QString&) { return std::optional<QString>(QStringLiteral("64 MB")); });
        d.set_save_hook_for_test([&](const QString&, const QString&) { return std::optional<QString>(QString::fromStdString(held)); });
        d.show();
        QCoreApplication::processEvents();
        const size_t boxes0 = b.titles.size();
        d.new_card_image();
        check("SDMW-99", "a path the machine holds but that does not exist yet: one refusal box and no file",
              b.titles.size() == boxes0 + 1 && !fs::exists(held), std::to_string(b.titles.size() - boxes0) + std::to_string(fs::exists(held)));
    }
    // SDMW-81 / 82: what the Copy Here bar says
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d, b);
        auto* label = child<QLabel>(d, "pending_label");
        d.set_pending_copy({p590("<b>x.tap")});
        const bool plain = label && label->textFormat() == Qt::PlainText && label->text().contains(QStringLiteral("<b>x.tap"));
        check("SDMW-81", "the Copy Here bar shows a dropped name that looks like markup (<b>x.tap) literally, as plain text",
              plain, label ? label->text().toStdString() : std::string("no label"));
        d.set_pending_copy({p590("n1.bin"), p590("n2.bin"), p590("n3.bin"), p590("n4.bin"), p590("n5.bin")});
        const QString t = label ? label->text() : QString();
        check("SDMW-82", "the Copy Here bar names the first 3 dropped items and says 'and 2 more' for five",
              t.contains(QStringLiteral("n1.bin, n2.bin, n3.bin")) && !t.contains(QStringLiteral("n4.bin")) && !t.contains(QStringLiteral("n5.bin")) &&
                  t.contains(QStringLiteral("and 2 more")),
              t.toStdString());
    }
    // SDMW-79
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        Boxes b;
        SdManagerDialog d(rig.emu, none_remembered(), QString::fromStdString(host.string()));
        wire(d, b);
        d.set_pending_copy({p590("u.xyz")});
        d.set_pending_copy({p590("x.bas"), p590("t.pok")});
        const bool replaced = d.pending_copy() == QStringList{p590("x.bas"), p590("t.pok")};
        d.copy_pending();
        check("SDMW-79", "a second drop while a copy is pending replaces it: Copy Here copies only the newest paths",
              replaced && on_card(a.p, "/x.bas") && on_card(a.p, "/t.pok") && !on_card(a.p, "/u.xyz"),
              std::to_string(replaced));
    }
    // SDMW-80
    {
        Img a(G);
        Rig rig;
        rig.emu.sd_card().mount(a.p, false);
        MainWindow win;
        win.set_debugger(rig.dbg.get());
        win.set_emulator(&rig.emu);
        int calls = 0, loads = 0;
        win.set_load_file_callback([&](const std::string&, bool) { ++loads; });
        win.set_drop_choice_callback([&](const QStringList&, bool, bool) { ++calls; return MainWindow::DropChoice::Copy; });
        const std::string sha = sha_file(a.p);
        win.set_unattended(true);
        win.offer_drop({p590("a.tap")});
        const bool unattended_ok = calls == 0 && loads == 0 && !find_dialog();
        win.set_unattended(false);
        // re-entrancy: a drop that arrives while the question is open is ignored
        int entered = 0;
        win.set_drop_choice_callback([&](const QStringList&, bool, bool) {
            if (++entered == 1) win.offer_drop({p590("b.tap")});   // once, so an unguarded window cannot recurse
            return MainWindow::DropChoice::Cancel;
        });
        win.offer_drop({p590("a.tap")});
        check("SDMW-80", "an unattended run ignores a drop (no question, nothing loaded, no manager); a drop that arrives while the question is open is ignored, so the question is entered once; the card is unchanged",
              unattended_ok && entered == 1 && sha_file(a.p) == sha && !find_dialog(), std::to_string(unattended_ok) + std::to_string(entered));
    }
    check("SDMW-18", "the fixture cards are real volumes of the types the rows claim (FAT32 partitioned, FAT16 partitioned)", gt == FS_FAT32 && t16 == FS_FAT16);
    sd_write_journal::forget_all_for_test();
    std::error_code ec;
    fs::remove_all(g_dir, ec);
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n", g_total, g_pass, g_fail, 0);
    return g_fail ? 1 : 0;
}
