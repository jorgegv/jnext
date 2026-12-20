// GH #617 - Tape > Browse Tape..., driven for real: the real MainWindow, its real
// Tape menu action, the real dialog, a real (48K) Emulator and its debugger backend.
//
// ORACLE. The user's flow on the issue: open a tape of several games, see its blocks,
// choose the block the next load reads. What each row asserts is observable: the cells
// the table shows, which row carries the current-block marker, which button is enabled,
// which block the deck stands at (the emulator's own tape API, whose behaviour against
// the real 48K ROM is tzx_loader_test's TZXB-* and tap_loader_test's TAPB-*), the text
// of the status bar. No VHDL: a tape browser is host UI. The block names and details
// are the ones the TZX specification and the ROM tape header layout give (see
// tzx_loader_test); the marker glyph and the numbering (1-based) are this dialog's own
// design (FUSE's tape browser lists blocks the same way).
//
// Qt is required, a display is not: main() forces the offscreen QPA platform.
// Run: ./build/test/tape_browser_dialog_test

#include "core/emulator.h"
#include "core/emulator_config.h"
#include "debug/debugger.h"
#include "gui/main_window.h"

#include <QAbstractItemModel>
#include <QAction>
#include <QApplication>
#include <QDialog>
#include <QLabel>
#include <QPushButton>
#include <QString>
#include <QTableView>
#include <QTemporaryDir>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "../row_id.h"
#include "../test_portable.h"

namespace {

int g_total = 0, g_pass = 0, g_fail = 0;

void check(const char* id, const char* desc, bool cond, const std::string& detail = {}) {
    report_row_id(id);
    ++g_total;
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("  FAIL %s: %s", id, desc);
        if (!detail.empty()) std::printf(" [%s]", detail.c_str());
        std::printf("\n");
    }
}

using Bytes = std::vector<uint8_t>;

Bytes concat(std::initializer_list<Bytes> parts) {
    Bytes out;
    for (const auto& p : parts) out.insert(out.end(), p.begin(), p.end());
    return out;
}
Bytes le16(uint32_t v) { return {static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8)}; }
Bytes pstr(const char* s) {
    Bytes out = {static_cast<uint8_t>(std::strlen(s))};
    out.insert(out.end(), s, s + std::strlen(s));
    return out;
}
Bytes tap_body(uint8_t flag, const Bytes& payload) {
    uint8_t sum = flag;
    for (uint8_t b : payload) sum ^= b;
    Bytes out = {flag};
    out.insert(out.end(), payload.begin(), payload.end());
    out.push_back(sum);
    return out;
}
Bytes hdr_body(uint8_t type, const char* name) {
    Bytes p = {type};
    Bytes n(name, name + std::strlen(name));
    n.resize(10, ' ');
    p.insert(p.end(), n.begin(), n.end());
    p.insert(p.end(), size_t(6), uint8_t(0));
    return tap_body(0x00, p);
}
Bytes b10(const Bytes& body) {
    return concat({{0x10}, le16(1000), le16(static_cast<uint32_t>(body.size())), body});
}
Bytes tap_block(const Bytes& body) { return concat({le16(static_cast<uint32_t>(body.size())), body}); }

std::string g_dir;

std::string write_file(const char* name, const Bytes& bytes) {
    const std::string path = g_dir + "/" + name;
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return path;
}

const Bytes kTzxHeader = {'Z', 'X', 'T', 'a', 'p', 'e', '!', 0x1A, 1, 20};

/// Nine blocks: an archive title, two groups of a header and a data block each.
std::string tape_a() {
    return write_file("a.tzx", concat({kTzxHeader,
        concat({{0x32}, le16(14), {1}, {0x00}, pstr("Three Games")}),     // 0
        concat({{0x21}, pstr("Game 1")}),                                 // 1
        b10(hdr_body(0, "GAME1")),                                        // 2
        b10(tap_body(0xFF, Bytes(100, 0))),                               // 3
        Bytes{0x22},                                                      // 4
        concat({{0x21}, pstr("Game 2")}),                                 // 5
        b10(hdr_body(3, "SCR")),                                          // 6
        b10(tap_body(0xFF, Bytes(6912, 0))),                              // 7
        Bytes{0x22}}));                                                   // 8
}
std::string tape_b() {   // a TZX of three blocks
    return write_file("b.tzx", concat({kTzxHeader, b10(hdr_body(0, "OTHER")),
                                       b10(tap_body(0xFF, Bytes(10, 0))), Bytes{0x22}}));
}
std::string tape_c() {   // a TAP of six blocks
    Bytes t;
    for (int i = 0; i < 3; ++i) {
        const Bytes h = tap_block(hdr_body(0, "TAPGAME")), d = tap_block(tap_body(0xFF, Bytes(5, 1)));
        t.insert(t.end(), h.begin(), h.end());
        t.insert(t.end(), d.begin(), d.end());
    }
    return write_file("c.tap", t);
}
std::string wav_file() {
    Bytes wav = {'R', 'I', 'F', 'F', 100, 0, 0, 0, 'W', 'A', 'V', 'E',
                 'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 1, 0,
                 0x44, 0xAC, 0, 0, 0x44, 0xAC, 0, 0, 1, 0, 8, 0,
                 'd', 'a', 't', 'a', 64, 0, 0, 0};
    wav.resize(wav.size() + 64, 0x80);
    return write_file("t.wav", wav);
}

/// A real MainWindow over a real 48K machine.
struct Fixture {
    Emulator emu;
    std::unique_ptr<jnext::dbg::Debugger> backend;
    MainWindow win;
    bool ok = false;

    Fixture() {
        EmulatorConfig cfg;
        cfg.type = MachineType::ZX48K;
        cfg.rewind_buffer_frames = 0;
        if (!emu.init(cfg)) return;
        backend = std::make_unique<jnext::dbg::Debugger>(emu);
        win.set_debugger(backend.get());
        win.set_emulator(&emu);
        QApplication::processEvents();
        ok = true;
    }

    QAction* browse() {
        for (QAction* a : win.findChildren<QAction*>())
            if (a->text() == QStringLiteral("&Browse Tape...")) return a;
        return nullptr;
    }
    QDialog* dialog() { return win.findChild<QDialog*>(QStringLiteral("tape_browser_dialog")); }
    QTableView* table() {
        QDialog* d = dialog();
        return d ? d->findChild<QTableView*>(QStringLiteral("tape_browser_table")) : nullptr;
    }
    QLabel* label() {
        QDialog* d = dialog();
        return d ? d->findChild<QLabel*>(QStringLiteral("tape_browser_label")) : nullptr;
    }
    QPushButton* go() {
        QDialog* d = dialog();
        return d ? d->findChild<QPushButton*>(QStringLiteral("tape_browser_go")) : nullptr;
    }
    QString cell(int r, int c) {
        QTableView* t = table();
        return t ? t->model()->index(r, c).data().toString() : QStringLiteral("<none>");
    }
    int rows() { QTableView* t = table(); return t ? t->model()->rowCount() : -1; }
    /// The status tick: it refreshes an open dialog and the status bar.
    void tick() { win.update_status(50.0, 50.0, 0); QApplication::processEvents(); }
    QString status_tape() {
        for (QLabel* l : win.findChildren<QLabel*>())
            if (l->text().startsWith(QStringLiteral("Tape: "))) return l->text();
        return QStringLiteral("<none>");
    }
    void open_dialog() {
        if (QAction* a = browse()) a->trigger();
        QApplication::processEvents();
    }
    /// Row index carrying the marker glyph, or -1 if none or several.
    int marked() {
        int found = -1, n = 0;
        for (int r = 0; r < rows(); ++r)
            if (cell(r, 0).startsWith(QStringLiteral("\u25B6 "))) { found = r; ++n; }
        return n == 1 ? found : -1;
    }
};

}  // namespace

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QTemporaryDir config_dir;
    qputenv("JNEXT_CONFIG_DIR", config_dir.path().toUtf8());
    QApplication app(argc, argv);

    g_dir = jtp::make_temp_dir("jnext_tapebrw_");
    std::printf("Tape browser dialog (GH #617)\n\n");

    {   // TBRW-01
        Fixture f;
        QAction* a = f.browse();
        const bool none = a && !a->isEnabled();
        f.win.handle_tape_path(QString::fromStdString(wav_file()));
        const bool wav = a && !a->isEnabled();
        f.win.handle_tape_path(QString::fromStdString(tape_c()));
        const bool tap = a && a->isEnabled();
        f.win.handle_tape_path(QString::fromStdString(wav_file()));
        const bool wav2 = a && !a->isEnabled();
        f.win.handle_tape_path(QString::fromStdString(tape_a()));
        const bool tzx = a && a->isEnabled();
        check("TBRW-01", "Tape > Browse Tape... is disabled with no tape and with a WAV, enabled with a TAP or a TZX",
              f.ok && none && wav && tap && wav2 && tzx,
              std::to_string(none) + std::to_string(wav) + std::to_string(tap) + std::to_string(wav2) + std::to_string(tzx));
    }
    {   // TBRW-02
        Fixture f;
        f.win.handle_tape_path(QString::fromStdString(tape_a()));
        f.open_dialog();
        struct Row { const char* kind; const char* detail; };
        const Row want[] = {
            {"Archive info", "Three Games"}, {"Group start", "Game 1"}, {"Standard data", "Program: GAME1"},
            {"Standard data", "100 bytes"}, {"Group end", ""}, {"Group start", "Game 2"},
            {"Standard data", "Bytes: SCR"}, {"Standard data", "6912 bytes"}, {"Group end", ""}};
        std::string bad;
        for (int r = 0; r < 9; ++r) {
            const QString num = (r == 0 ? QStringLiteral("\u25B6 ") : QString()) + QString::number(r + 1);
            if (f.cell(r, 0) != num || f.cell(r, 1) != want[r].kind || f.cell(r, 2) != want[r].detail)
                bad += " row" + std::to_string(r) + ":" + f.cell(r, 0).toStdString() + "|" +
                       f.cell(r, 1).toStdString() + "|" + f.cell(r, 2).toStdString();
        }
        check("TBRW-02", "the dialog lists every block of a TZX tape: number, kind and detail of each row",
              f.ok && f.dialog() && f.dialog()->isVisible() && f.rows() == 9 && bad.empty() &&
              f.label() && f.label()->text() == QStringLiteral("a.tzx"),
              bad + " rows=" + std::to_string(f.rows()));
    }
    {   // TBRW-03
        Fixture f;
        f.win.handle_tape_path(QString::fromStdString(tape_a()));
        f.open_dialog();
        QTableView* t = f.table();
        const bool visible = t && !t->visualRect(t->model()->index(0, 0)).isEmpty() &&
                             t->viewport()->rect().intersects(t->visualRect(t->model()->index(0, 0)));
        const int on_open = f.marked();
        const bool sel = f.emu.tape_select_block(2);
        f.tick();
        check("TBRW-03", "the current block's row carries the marker and is on screen when the dialog opens; the marker follows the deck on the next status tick and is on one row only",
              f.ok && visible && on_open == 0 && sel && f.marked() == 2 && f.cell(2, 0) == QStringLiteral("\u25B6 3"),
              "open=" + std::to_string(on_open) + " now=" + std::to_string(f.marked()));
    }
    {   // TBRW-04
        Fixture f;
        f.win.handle_tape_path(QString::fromStdString(tape_a()));
        f.open_dialog();
        QTableView* t = f.table();
        if (t) Q_EMIT t->doubleClicked(t->model()->index(3, 0));
        f.tick();
        check("TBRW-04", "a double-click on row 4 positions the tape at that block: the deck is at block 3 and the status bar shows [3/9]",
              f.ok && t && f.emu.tape_current_block() == 3 && f.status_tape().endsWith(QStringLiteral("[3/9]")) &&
              f.marked() == 3,
              f.status_tape().toStdString() + " cur=" + std::to_string(f.emu.tape_current_block()));
    }
    {   // TBRW-05
        Fixture f;
        f.win.handle_tape_path(QString::fromStdString(tape_a()));
        f.open_dialog();
        QPushButton* go = f.go();
        const bool off_without_selection = go && !go->isEnabled();
        if (QTableView* t = f.table()) t->selectRow(1);
        QApplication::processEvents();
        const bool on_with_selection = go && go->isEnabled();
        if (go) go->click();
        f.tick();
        check("TBRW-05", "Go to Block is disabled without a selected row; with row 2 selected it positions the tape at block 1",
              f.ok && off_without_selection && on_with_selection && f.emu.tape_current_block() == 1 && f.marked() == 1,
              "cur=" + std::to_string(f.emu.tape_current_block()));
    }
    {   // TBRW-06
        Fixture f;
        f.win.handle_tape_path(QString::fromStdString(tape_a()));
        f.open_dialog();
        f.win.handle_tape_path(QString::fromStdString(tape_b()));
        QApplication::processEvents();
        check("TBRW-06", "another tape opened while the dialog is open replaces the list and the file name",
              f.ok && f.rows() == 3 && f.cell(0, 2) == QStringLiteral("Program: OTHER") &&
              f.label() && f.label()->text() == QStringLiteral("b.tzx"),
              "rows=" + std::to_string(f.rows()));
    }
    {   // TBRW-07
        Fixture f;
        f.win.handle_tape_path(QString::fromStdString(tape_a()));
        f.open_dialog();
        if (QTableView* t = f.table()) t->selectRow(4);
        QApplication::processEvents();
        // Another tape attached behind the dialog's back: no status tick has run.
        const bool loaded = f.emu.load_tap(tape_c(), true);
        if (QPushButton* go = f.go()) go->click();
        QApplication::processEvents();
        check("TBRW-07", "a row chosen on one tape never seeks another: with the tape replaced behind the dialog, Go leaves the new tape at block 0 and the list shows it",
              f.ok && loaded && f.emu.tape_current_block() == 0 && f.rows() == 6 &&
              f.label() && f.label()->text() == QStringLiteral("c.tap"),
              "cur=" + std::to_string(f.emu.tape_current_block()) + " rows=" + std::to_string(f.rows()));
    }
    {   // TBRW-08
        Fixture f;
        f.win.handle_tape_path(QString::fromStdString(tape_a()));
        f.open_dialog();
        if (QTableView* t = f.table()) t->selectRow(2);
        f.emu.eject_tape();
        f.tick();
        const bool ejected = f.rows() == 0 && f.go() && !f.go()->isEnabled() && f.label() &&
                             f.label()->text() == QStringLiteral("No tape");
        f.win.handle_tape_path(QString::fromStdString(wav_file()));
        QApplication::processEvents();
        const bool wav = f.rows() == 0 && f.go() && !f.go()->isEnabled() && f.label() &&
                         f.label()->text() == QStringLiteral("A WAV tape has no blocks");
        check("TBRW-08", "after Eject the list is empty, Go to Block is disabled and the label says No tape; a WAV gives an empty list and says it has no blocks",
              f.ok && ejected && wav, std::to_string(ejected) + std::to_string(wav));
    }
    {   // TBRW-09
        Fixture f;
        f.win.handle_tape_path(QString::fromStdString(tape_a()));
        f.open_dialog();
        Emulator other;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZX48K;
        cfg.rewind_buffer_frames = 0;
        const bool up = other.init(cfg) && other.load_tzx(tape_b(), true);
        f.win.set_emulator(&other);
        QApplication::processEvents();
        const bool follows = f.rows() == 3 && f.label() && f.label()->text() == QStringLiteral("b.tzx");
        f.win.set_emulator(&f.emu);   // the window must not outlive a dangling machine
        QApplication::processEvents();
        check("TBRW-09", "binding another machine (set_emulator) makes the open dialog list that machine's tape",
              f.ok && up && follows && f.rows() == 9,
              "rows=" + std::to_string(f.rows()));
    }

    {   // TBRW-10
        Fixture f;
        f.win.handle_tape_path(QString::fromStdString(tape_a()));
        f.open_dialog();
        QTableView* t = f.table();
        bool old_row = false, new_row = false;
        QMetaObject::Connection conn;
        if (t) conn = QObject::connect(t->model(), &QAbstractItemModel::dataChanged, t,
            [&](const QModelIndex& tl, const QModelIndex& br) {
                if (tl.row() <= 0 && br.row() >= 0) old_row = true;
                if (tl.row() <= 2 && br.row() >= 2) new_row = true;
            });
        const bool sel = f.emu.tape_select_block(2);
        f.tick();
        QObject::disconnect(conn);
        check("TBRW-10", "when the deck moves from block 0 to block 2 the open list is told to repaint both the old and the new marker row",
              f.ok && t && sel && old_row && new_row && f.marked() == 2,
              "old=" + std::to_string(old_row) + " new=" + std::to_string(new_row));
    }

    std::error_code ec;
    std::filesystem::remove_all(g_dir, ec);
    std::printf("\nTotal: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n", g_total, g_pass, g_fail, 0);
    return g_fail > 0 ? 1 : 0;
}
