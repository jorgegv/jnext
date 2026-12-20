#pragma once

#include <QDialog>
#include <QString>

class Emulator;
class QLabel;
class QModelIndex;
class QPushButton;
class QShowEvent;
class QTableView;
class TapeBlockModel;

/// GH #617 - Tape > Browse Tape...: the blocks of the attached TAP or TZX tape,
/// the one the deck plays next marked, and Go to Block (or a double-click) to
/// position the tape there so the next load reads it.
///
/// A view of the Emulator's tape block API (tape_block_count(), tape_block_info(),
/// tape_current_block(), tape_select_block()) and nothing more: what a block is
/// called, which one is current and what positioning does are the core's. The
/// table is lazy, so a tape of a million blocks costs nothing up front, and every
/// row that is not on screen is never described.
///
/// The emulator is not owned. The dialog follows the tape from any path (another
/// file opened, an eject): refresh() runs on every status tick while it shows.
class TapeBrowserDialog : public QDialog {
    Q_OBJECT
public:
    explicit TapeBrowserDialog(QWidget* parent = nullptr);
    ~TapeBrowserDialog() override;

    /// Bind another machine (a cold boot makes a new one); null = none.
    void set_emulator(Emulator* emu);

    /// Re-read the tape: a different tape (kind, content, path) resets the list
    /// and shows the current block; the same tape only moves the marker.
    /// Returns true when the tape was a different one.
    bool refresh();

protected:
    void showEvent(QShowEvent* event) override;

private:
    QString current_key() const;
    void update_label();
    void update_buttons();
    void go_to(int row);

    Emulator*       emu_ = nullptr;
    QString         key_;           ///< the tape the list shows: kind, sha256, path
    TapeBlockModel* model_ = nullptr;
    QLabel*         label_ = nullptr;
    QTableView*     table_ = nullptr;
    QPushButton*    go_button_ = nullptr;
};
