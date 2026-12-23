#pragma once

#include <QDialog>
#include <QMessageBox>
#include <QSize>
#include <QString>
#include <QStringList>

#include <array>
#include <functional>
#include <cstdint>
#include <optional>

#include "platform/sdcard_manager.h"

class Emulator;
class QCheckBox;
class QComboBox;
class QFileSystemModel;
class QHBoxLayout;
class QLabel;
class QListView;
class QMimeData;
class QModelIndex;
class QPushButton;
class QTimer;
class QToolButton;
class QVBoxLayout;
class SdCardModel;
class SdHostModel;

/// GH #558 - the SD card file manager window: two panes, the card in a slot on the left and a host folder on the
/// right, with Copy, Rename, Delete and New Folder between and inside them, and drag and drop (Shift = move).
///
/// A VIEW. Every decision is in src/platform/sdcard_manager.* (what a copy or a move does, what is held and must
/// not be touched, what the window opens on), and every card operation is sdcard::cardops, add_to_image or
/// extract_from_image. This class only draws, asks the questions and refreshes.
/// What it adds to the contract:
///   * it does NOT touch the machine: no pause, no reset, no question before a change. The card has no copy in jnext
///     (the device reads every block from the file or the writes file), so a change is on the card at once and the
///     guest sees it when it next reads the folder. A permanent note says so;
///   * the card pane FOLLOWS the card: its poll re-lists the folder when the guest wrote (the write generation), or
///     another program changed the image (size, time); F5 and window activation re-list too; the selection and the
///     scroll position stay;
///   * while a card operation owns the card (an upgrade or a go back runs FatFs on a worker thread) the window is
///     INERT: no card call at all, every card action disabled (set_card_busy());
///   * EVERY operation re-reads sdmanager::card_slots() and sdmanager::held_host_files() at the moment it runs: the card in
///     the slot may have changed under the window (a remote debugger), a recording may have started;
///   * the emulator wins: the card pane shows what the machine has mounted. When the card in the shown slot changes
///     while the window is open the pane resets to the new card's ROOT (check_card_change(), polled by a timer).
///
/// Native widgets only: QListView on SdCardModel and QFileSystemModel, QFileIconProvider icons, QMessageBox and
/// QInputDialog. Read-only cards (card_slots(): a card jnext cannot write, --sdcard-readonly, an RZX recording, ...) and the
/// "Read-only" box disable every card-writing action.
class SdManagerDialog : public QDialog {
    Q_OBJECT
public:
    /// `host_fallback` is the Load directory (the host pane's second choice).
    SdManagerDialog(Emulator& emu, const sdmanager::Remembered& remembered, const QString& host_fallback,
                    QWidget* parent = nullptr, sdmanager::Style style = sdmanager::Style::Dual);

    /// GH #586 - the layout. Dual = today's two panes. Single = the card pane only (the host pane and the Copy buttons
    /// are hidden), a hint, and drag and drop to and from the system's file browser. Live: an open window follows a
    /// change at once (the width goes to the style's default, the height is kept); the host folder is kept either way.
    void set_style(sdmanager::Style style);
    sdmanager::Style style() const { return style_; }

    /// "A card operation owns the card right now" (MainWindow: card_op_ != None). While it returns true the window
    /// makes no card call and disables every card action. Absent = never busy.
    void set_card_busy(std::function<bool()> busy) { card_busy_ = std::move(busy); }
    bool card_busy() const { return card_busy_ && card_busy_(); }
    ~SdManagerDialog() override;

    /// What to remember: the shown card, its folder (stored form) and the host folder.
    sdmanager::Remembered remembered() const;

    /// The shown slot (-1 = none) and folders.
    int slot() const { return slot_; }
    const QString& card_dir() const { return card_dir_; }
    const QString& host_dir() const { return host_dir_; }

    /// Reload both panes.
    void refresh();

    /// The window's default size: the earlier 900x520 plus 20% in each direction.
    static QSize default_size();
    /// The size for a style: Single is half the dual width.
    static QSize default_size(sdmanager::Style style);

    /// Has the card in the shown slot changed under the window? If so, show the first mounted card's root. Called by a
    /// timer while the window is open, and by every operation before it acts. True when the view was reset.
    bool check_card_change();

    enum class Side { Card, Host };

    // ---- the actions (also behind the buttons, menus and keys) ----
    void copy_to_host();                     ///< the card pane's selection to the host folder
    void copy_to_card();                     ///< the host pane's selection to the card folder
    void rename_selected(Side side);
    void delete_selected(Side side);
    void new_folder(Side side);
    /// New Card Image...: asks the size, then the file, and makes an empty card (sdmanager::create_card_image). It writes no
    /// slot's card; cancelling either question creates nothing.
    void new_card_image();
    /// A drop: the card MIME on the host pane (a copy off the card), local files on the card pane (a copy onto it);
    /// `move` = Shift was held. False = refused (the reason was shown).
    bool drop_on_host(const QMimeData& data, bool move);
    bool drop_on_card(const QMimeData& data, bool move);

    /// The one rule for a drop of host files onto the card side, shared by the card pane and the main window: URLs, all
    /// of them local files, and not the card's own drag-out payload (which carries URLs too).
    static bool accepts_host_drop(const QMimeData& data);
    /// The local paths of a drop's URLs.
    static QStringList local_paths(const QMimeData& data);
    /// Files dropped on the main window and meant for the card: kept, with a line over the card pane and Copy Here / Cancel in place of Close, until the user
    /// opens the folder they want and clicks Copy Here. Nothing is written before that. A newer drop replaces an older one.
    void set_pending_copy(const QStringList& paths);
    /// Copy Here: the pending files into the shown folder. A refusal (busy, read-only, card changed) keeps them;
    /// otherwise they are cleared once the transfer's report was shown. False = nothing pending or refused or failed.
    bool copy_pending();
    void cancel_pending();
    QStringList pending_copy() const { return pending_; }

    // ---- seams for the tests (nothing else uses them) ----
    using BoxHook = std::function<QMessageBox::StandardButton(const QString& title, const QString& text,
                                                              QMessageBox::StandardButtons buttons)>;
    using TextHook = std::function<std::optional<QString>(const QString& title, const QString& label, const QString& initial)>;
    using SaveHook = std::function<std::optional<QString>(const QString& title, const QString& start)>;
    using TrashHook = std::function<bool(const QString& path, QString& err)>;
    /// Every message box goes through `h` (and is counted) instead of a real box.
    void set_box_hook_for_test(BoxHook h) { box_hook_ = std::move(h); }
    void set_text_hook_for_test(TextHook h) { text_hook_ = std::move(h); }
    /// The save-file question of New Card Image... (replaces the real file dialog).
    void set_save_hook_for_test(SaveHook h) { save_hook_ = std::move(h); }
    /// Replaces QFile::moveToTrash (a headless session has no trash).
    void set_trash_hook_for_test(TrashHook h) { trash_hook_ = std::move(h); }
    int boxes_shown_for_test() const { return boxes_shown_; }
    /// Hand a real QDropEvent to a pane's own event handler (the drop path, Shift detection included).
    bool deliver_event_for_test(Side side, class QEvent& ev);
    /// Stop the polling timer (the tests call check_card_change() themselves).
    void stop_polling_for_test();
    /// How many times the card pane has listed its folder (its model's reloads): a poll that finds nothing changed
    /// must not move it.
    int card_reloads_for_test() const;
    /// The one-line note that is always shown under the panes.
    static QString permanent_note();
    /// What a drag out of the card pane would carry (Single only): the selection copied into a fresh directory of the
    /// drag-out store, as local-file URLs plus the card payload. nullptr = no drag (the reason was shown).
    QMimeData* prepare_drag_out_for_test() { return prepare_drag_out(); }
    /// Is a drag out of the card pane wired (Single) or not (Dual)?
    bool drag_out_active_for_test() const;
    /// Forget the process's drag-out session directory (removing it), so the next drag-out makes a new one.
    static void reset_drag_out_session_for_test();

protected:
    void changeEvent(QEvent* e) override;   // re-lists the card pane when the window is activated

private:
    bool ask_text(const QString& title, const QString& label, const QString& initial, QString& out);
    QMessageBox::StandardButton box(const QString& title, const QString& text, QMessageBox::StandardButtons buttons,
                                    QMessageBox::Icon icon = QMessageBox::Question);
    void show_report(const QString& what, const sdmanager::TransferReport& r);
    bool card_gate();                         ///< before_card_write: refuses while a card operation owns the card
    void relist_card();                       ///< the shown folder again, keeping the selection and the scroll
    bool image_changed() const;               ///< the shown image's size or time moved since the last listing
    void note_card_state();                   ///< what the card changes are compared with at the next poll
    void refresh_card_note();
    QStringList selected_card_stamps(const QStringList& paths) const;
    sdmanager::TransferHooks hooks();
    /// The current state of the shown slot, re-read; false (and a box) when it cannot be used. `write`: the
    /// operation changes the card, so a read-only card refuses.
    struct CardNow { std::string image; std::string read_only_reason; };
    bool card_now(bool write, CardNow& out);
    /// The same for an operation on the HOST pane: it needs no card, only the image to keep out of the way.
    void host_op_context(CardNow& out);
    void apply_slots();                       ///< combo entries, read-only box and action states
    void show_slot(int slot, const QString& dir);
    void navigate_card(const QString& dir);
    void navigate_host(const QString& dir);
    void update_actions();
    void activate_card(const QModelIndex& i);   ///< a folder is entered, the up row goes to the parent
    void activate_host(const QModelIndex& i);
    QStringList selected_card_paths() const;
    QStringList selected_host_paths() const;
    bool run_and_report(const sdmanager::TransferRequest& req);
    /// Host files into the folder the card pane shows, through the one transfer engine and its questions. `c` is a
    /// successful card_now(true, c). False = something failed (the report was shown).
    bool copy_paths_to_card(const QStringList& paths, bool move, const CardNow& c);
    bool trash(const QString& path, QString& err);
    QMimeData* prepare_drag_out();            ///< see prepare_drag_out_for_test()
    void apply_style();                       ///< show or hide what the style changes
#ifdef _WIN32
    void refill_drives();                     ///< GH #595: the drive selector's entries, on the drive the host pane shows
#endif

    Emulator& emu_;
    std::function<bool()> card_busy_;
    bool was_busy_ = false;
    bool ro_forced_ = false, ro_user_choice_ = false;   // the Read-only box forced on for a card that cannot be written, and what the user had
    std::uint64_t seen_generation_ = 0;
    std::uint64_t seen_image_stamp_ = 0;      ///< size and mtime of the shown image, folded
    QString host_fallback_;
    int slot_ = -1;
    QString card_dir_ = QStringLiteral("/");
    QString host_dir_;
    std::array<sdmanager::SlotInfo, 2> shown_slots_{};

    QComboBox* slot_combo_ = nullptr;
    QCheckBox* read_only_box_ = nullptr;
    QLabel* card_path_ = nullptr;
    QLabel* card_note_ = nullptr;
    QLabel* host_path_ = nullptr;
    QLabel* host_title_ = nullptr;
    QHBoxLayout* panes_ = nullptr;
    QHBoxLayout* card_path_row_ = nullptr;    ///< the card path label; in Single also the New Folder button (GH #595)
    QVBoxLayout* middle_ = nullptr;           ///< the buttons between the panes
#ifdef _WIN32
    QComboBox* host_drive_combo_ = nullptr;   ///< GH #595: Windows only, built nowhere else
#endif
    QLabel* drop_hint_ = nullptr;             ///< Single only: how to use the window
    sdmanager::Style style_ = sdmanager::Style::Dual;
    QListView* card_view_ = nullptr;
    QListView* host_view_ = nullptr;
    SdCardModel* card_model_ = nullptr;
    QFileSystemModel* host_fs_ = nullptr;
    SdHostModel* host_model_ = nullptr;
    QPushButton* to_host_button_ = nullptr;
    QPushButton* to_card_button_ = nullptr;
    QPushButton* new_folder_host_button_ = nullptr;   // "New Folder >": the host pane
    QPushButton* new_folder_card_button_ = nullptr;   // "< New Folder": the card pane
    QTimer* poll_ = nullptr;
    QWidget* pending_bar_ = nullptr;          ///< over the card pane: the line naming what waits for Copy Here
    QLabel* pending_label_ = nullptr;
    QPushButton* pending_copy_here_ = nullptr;
    QPushButton* pending_cancel_ = nullptr;
    QPushButton* close_button_ = nullptr;
    void show_pending(bool on);   ///< the pending line and Copy Here / Cancel shown, Close hidden (and back)
    QStringList pending_;

    BoxHook box_hook_;
    TextHook text_hook_;
    SaveHook save_hook_;
    QPushButton* new_card_image_button_ = nullptr;
    TrashHook trash_hook_;
    int boxes_shown_ = 0;
    bool resetting_ = false;
};
