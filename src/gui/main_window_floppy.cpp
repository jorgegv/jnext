// MainWindow's side of the +3 floppy interface (GH #657): the File > Floppy Drives menu, a .dsk
// given to File > Open, and the Save / Discard / Cancel question before a changed disk is lost.
// Host files are written only when the user says so.

#include "gui/main_window.h"

#include <QAction>
#include <QFileDialog>
#include <QFileInfo>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QStatusBar>

#include "core/emulator.h"
#include "core/log.h"
#include "peripheral/plus3_floppy.h"

namespace {

char letter(int d) { return d ? 'B' : 'A'; }

QString medium_name(const FloppyMedium& m) {
    if (!m.member.empty()) return QString::fromStdString(m.member);
    return QFileInfo(QString::fromStdString(m.path)).fileName();
}

/// Can Save write the disk back where it came from?
bool has_own_file(const FloppyMedium& m) { return m.archive.empty() && !m.path.empty(); }

}  // namespace

void MainWindow::build_floppy_menu(QMenu* file_menu) {
    // No mnemonics: the File popup has none to spare, and these follow it.
    QMenu* menu = file_menu->addMenu(tr("Floppy Drives"));
    menu->setObjectName(QStringLiteral("floppyMenu"));
    for (int d = 0; d < 2; ++d) {
        if (d) menu->addSeparator();
        FloppyActions& a = floppy_actions_[d];
        const QString drive = QString(QLatin1Char(letter(d)));
        const auto add = [&](const QString& text, const char* object_name) {
            QAction* act = menu->addAction(text.arg(drive));
            act->setObjectName(QString::fromLatin1(object_name) + drive);
            return act;
        };
        a.insert = add(tr("Insert Disk in Drive %1..."), "floppyInsert");
        a.save = add(tr("Save Disk %1"), "floppySave");
        a.save_as = add(tr("Save Disk %1 As..."), "floppySaveAs");
        a.protect = add(tr("Write Protect Disk %1"), "floppyProtect");
        a.protect->setCheckable(true);
        a.eject = add(tr("Eject Disk %1"), "floppyEject");
        connect(a.insert, &QAction::triggered, this, [this, d]() {
            const QString path = QFileDialog::getOpenFileName(
                this, tr("Insert Disk in Drive %1").arg(QLatin1Char(letter(d))), load_dialog_seed(),
                tr("+3 Disk Images (*.dsk);;All Files (*)"));
            if (path.isEmpty()) return;
            remember_load_dir(QFileInfo(path).absolutePath());
            insert_floppy(d, path);
        });
        connect(a.save, &QAction::triggered, this, [this, d]() { save_floppy(d); });
        connect(a.save_as, &QAction::triggered, this, [this, d]() {
            const QString path = QFileDialog::getSaveFileName(
                this, tr("Save Disk %1 As").arg(QLatin1Char(letter(d))), load_dialog_seed(),
                tr("+3 Disk Images (*.dsk);;All Files (*)"));
            if (!path.isEmpty()) save_floppy_as(d, path);
        });
        connect(a.protect, &QAction::triggered, this, [this, d](bool on) {
            if (emulator_) emulator_->floppy_set_write_protect(d, on);
            refresh_floppy_actions();
        });
        connect(a.eject, &QAction::triggered, this, [this, d]() { eject_floppy(d); });
    }
    connect(menu, &QMenu::aboutToShow, this, &MainWindow::refresh_floppy_actions);
    refresh_floppy_actions();
}

void MainWindow::refresh_floppy_actions() {
    const Plus3Floppy* floppy = emulator_ ? emulator_->floppy() : nullptr;
    for (int d = 0; d < 2; ++d) {
        FloppyActions& a = floppy_actions_[d];
        const bool present = floppy && floppy->present(d);
        a.insert->setEnabled(floppy != nullptr);
        a.save->setEnabled(present && floppy->modified(d) && has_own_file(floppy->medium(d)));
        a.save_as->setEnabled(present);
        a.protect->setEnabled(present);
        a.protect->setChecked(present && floppy->write_protected(d));
        a.eject->setEnabled(present);
        const QString drive = QString(QLatin1Char(letter(d)));
        a.eject->setText(present ? tr("Eject Disk %1 (%2)").arg(drive, medium_name(floppy->medium(d)))
                                 : tr("Eject Disk %1").arg(drive));
    }
}

bool MainWindow::insert_floppy(int d, const QString& path) {
    if (!emulator_ || !emulator_->floppy()) return false;
    if (!confirm_floppy_loss(d)) return false;
    std::string why;
    if (!emulator_->floppy_insert(d, path.toStdString(), false, why)) {
        refuse_jns(path, QString::fromStdString(why));
        return false;
    }
    statusBar()->showMessage(tr("Disk inserted in drive %1: %2")
                                 .arg(QLatin1Char(letter(d)))
                                 .arg(QFileInfo(path).fileName()), 5000);
    return true;
}

bool MainWindow::eject_floppy(int d) {
    if (!emulator_ || !emulator_->floppy() || !confirm_floppy_loss(d)) return false;
    emulator_->floppy_eject(d);
    return true;
}

bool MainWindow::save_floppy(int d) {
    if (!emulator_ || !emulator_->floppy()) return false;
    // Another program's work is overwritten only when the user says so.
    if (!unattended_ && emulator_->floppy_file_changed(d)) {
        const QString own = QString::fromStdString(emulator_->floppy()->medium(d).path);
        switch (ask_floppy_file_changed(d)) {
        case FloppyFileAnswer::Overwrite: return save_floppy_as(d, own);
        case FloppyFileAnswer::SaveAs:    return save_floppy_dialog(d);
        case FloppyFileAnswer::Cancel:    return false;
        }
    }
    std::string why;
    if (!emulator_->floppy_save(d, why)) {
        const QString msg = tr("Disk %1 was not saved: %2.")
                                .arg(QLatin1Char(letter(d)))
                                .arg(QString::fromStdString(why));
        statusBar()->showMessage(msg, 8000);
        Log::platform()->error("status bar: {}", msg.toStdString());
        if (!unattended_) QMessageBox::warning(this, tr("Floppy Disk"), msg);
        return false;
    }
    const QString path = QString::fromStdString(emulator_->floppy()->medium(d).path);
    reload_note_own_write(path);   // our own write, not a change to reload
    statusBar()->showMessage(tr("Disk %1 saved: %2").arg(QLatin1Char(letter(d))).arg(path), 5000);
    return true;
}

bool MainWindow::save_floppy_as(int d, const QString& path) {
    if (!emulator_ || !emulator_->floppy()) return false;
    std::string why;
    if (!emulator_->floppy_save_as(d, path.toStdString(), why)) {
        const QString msg = tr("Disk %1 was not saved: %2.")
                                .arg(QLatin1Char(letter(d)))
                                .arg(QString::fromStdString(why));
        statusBar()->showMessage(msg, 8000);
        Log::platform()->error("status bar: {}", msg.toStdString());
        if (!unattended_) QMessageBox::warning(this, tr("Floppy Disk"), msg);
        return false;
    }
    reload_note_own_write(path);
    statusBar()->showMessage(tr("Disk %1 saved: %2").arg(QLatin1Char(letter(d))).arg(path), 5000);
    return true;
}

MainWindow::FloppyFileAnswer MainWindow::ask_floppy_file_changed(int d) {
    if (floppy_file_callback_) return floppy_file_callback_(d);
    QMessageBox box(QMessageBox::Warning, tr("Floppy Disk"),
                    tr("The file of the disk in drive %1 (%2) was changed by another program since "
                       "JNEXT read it.")
                        .arg(QLatin1Char(letter(d)))
                        .arg(medium_name(emulator_->floppy()->medium(d))),
                    QMessageBox::Cancel, this);
    QPushButton* save_as = box.addButton(tr("Save As..."), QMessageBox::AcceptRole);
    QPushButton* overwrite = box.addButton(tr("Overwrite"), QMessageBox::DestructiveRole);
    box.setDefaultButton(save_as);
    box.exec();
    if (box.clickedButton() == overwrite) return FloppyFileAnswer::Overwrite;
    return box.clickedButton() == save_as ? FloppyFileAnswer::SaveAs : FloppyFileAnswer::Cancel;
}

bool MainWindow::save_floppy_dialog(int d) {
    const QString path = QFileDialog::getSaveFileName(
        this, tr("Save Disk %1 As").arg(QLatin1Char(letter(d))), load_dialog_seed(),
        tr("+3 Disk Images (*.dsk);;All Files (*)"));
    return !path.isEmpty() && save_floppy_as(d, path);
}

bool MainWindow::confirm_floppy_loss(int d, bool need_new_file) {
    const Plus3Floppy* floppy = emulator_ ? emulator_->floppy() : nullptr;
    if (!floppy || !floppy->modified(d)) return true;
    if (unattended_) return true;   // nobody to ask; the drop is logged where it happens
    const FloppyMedium medium = floppy->medium(d);
    const QMessageBox::StandardButton answer =
        floppy_loss_callback_
            ? floppy_loss_callback_(d)
            : QMessageBox::question(
                  this, tr("Floppy Disk"),
                  tr("The disk in drive %1 (%2) has changes that are not saved. Save them?")
                      .arg(QLatin1Char(letter(d)))
                      .arg(medium_name(medium)),
                  QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Save);
    if (answer == QMessageBox::Discard) return true;
    if (answer != QMessageBox::Save) return false;
    // A disk from a .zip (or one that no file holds), or whose file cannot be written, needs
    // another one.
    if (!need_new_file && has_own_file(medium)) return save_floppy(d);
    return save_floppy_dialog(d);
}

bool MainWindow::confirm_floppy_close() {
    if (!emulator_ || !emulator_->floppy()) return true;
    // "Write changed disks when JNEXT closes": write them now, while a failure can still be
    // answered.
    const bool auto_save = emulator_->config().floppy_save_on_exit;
    bool discarded[2] = {false, false};
    for (int d = 0; d < 2; ++d) {
        if (!emulator_->floppy()->modified(d)) continue;
        if (auto_save && save_floppy(d)) continue;
        if (!confirm_floppy_loss(d, auto_save)) return false;
        discarded[d] = emulator_->floppy()->modified(d);
    }
    // What the user gave up must not be written by floppy_at_exit() after all.
    for (int d = 0; d < 2; ++d)
        if (auto_save && discarded[d]) emulator_->floppy_eject(d);
    return true;
}

bool MainWindow::open_floppy_image(const QString& path, const QString& name) {
    if (!emulator_) return false;
    const std::string file = path.toStdString();
    if (!emulator_->floppy()) {
        refuse_jns(name, tr("it is a +3 floppy disk image, and no +3 floppy interface is attached "
                            "(Preferences > Startup, with the KS3 board)"));
        return true;
    }
    // Refused before anything is lost: an unreadable image, or the file of the other drive.
    std::vector<uint8_t> bytes;
    std::vector<std::string> notes;
    std::string why;
    Plus3Floppy probe;
    if (emulator_->floppy()->holds_file(1, file)) why = "that file is in the other drive";
    else if (Plus3Floppy::read_image_file(file, bytes, why))
        probe.insert_image(0, bytes, FloppyMedium{}, 0, why, notes);
    if (!why.empty()) {
        refuse_jns(name, QString::fromStdString(why));
        return true;
    }
    if (!confirm_floppy_loss(0)) return true;
    if (emulator_->config().type == MachineType::ZX_PLUS3) return false;   // cold boot: Loader
    if (!emulator_->floppy_insert(0, file, emulator_->config().floppy_readonly[0], why)) {
        refuse_jns(name, QString::fromStdString(why));
        return true;
    }
    if (!recent_candidate_.empty()) record_recent_file(QString::fromStdString(recent_candidate_));
    statusBar()->showMessage(tr("Disk inserted in drive %1: %2").arg(QLatin1Char('A')).arg(name), 5000);
    return true;
}
