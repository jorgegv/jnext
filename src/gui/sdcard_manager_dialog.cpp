#include "gui/sdcard_manager_dialog.h"

#include <QAbstractItemView>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QDateTime>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QKeyEvent>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemModel>
#include <QHBoxLayout>
#include <QFileDialog>
#include <QInputDialog>
#include <QIcon>
#include <QLabel>
#include <QListView>
#include <QMenu>
#include <QMimeData>
#include <QSignalBlocker>
#include <QPushButton>
#include <QScrollBar>
#include <QStandardItemModel>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <filesystem>
#include <memory>

#include "core/emulator.h"
#include "core/sdcard_card_ops.h"
#include "core/sdcard_carry.h"
#include "core/sdcard_file_add.h"
#include "core/sdcard_provisioner.h"
#include "gui/sdcard_card_model.h"
#include "peripheral/sd_card.h"
#include "peripheral/sd_write_journal.h"

// QFile::moveToTrash is Qt 5.15's: the floor of every Qt5 leg that exists (the Qt5 guard and the MinGW Qt5 builds are
// 5.15.18; every Qt6 leg is newer). There is no fallback, and a trash that fails is REPORTED: a host delete never
// becomes a permanent one.
static_assert(QT_VERSION >= QT_VERSION_CHECK(5, 15, 0), "the SD card file manager needs QFile::moveToTrash (Qt 5.15)");

namespace {

namespace sm = sdmanager;

// ---- the drag-out store (GH #586) ----
// Under jnext's own state directory, never the system temp (a RAM tmpfs on many systems; card files run to 4 GiB).
// One session directory per process, removed at exit; one directory per drag, kept after the drag because the target
// may still be copying. Session directories a crash left behind are swept when the next one is made.
constexpr qint64 kStaleDragOutSecs = 24 * 3600;

std::unique_ptr<QTemporaryDir>& drag_out_session() {
    static std::unique_ptr<QTemporaryDir> s;
    return s;
}

QString drag_out_root() { return QString::fromStdString(sdcard::default_state_dir()) + QStringLiteral("/drag-out"); }

void sweep_stale_drag_out(const QString& root) {
    const QDateTime now = QDateTime::currentDateTime();
    const QFileInfoList old = QDir(root).entryInfoList({QStringLiteral("session-*")}, QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);   // never follow a link
    for (const QFileInfo& fi : old)
        if (fi.lastModified().secsTo(now) > kStaleDragOutSecs) QDir(fi.absoluteFilePath()).removeRecursively();
}

/// A new empty directory for one drag; "" (and `err`) when it cannot be made.
QString new_drag_out_dir(QString& err) {
    static int seq = 0;
    auto& s = drag_out_session();
    if (!s) {
        const QString root = drag_out_root();
        QDir().mkpath(root);
        sweep_stale_drag_out(root);
        s = std::make_unique<QTemporaryDir>(root + QStringLiteral("/session-XXXXXX"));
        if (!s->isValid()) { err = s->errorString(); s.reset(); return {}; }
    }
    const QString dir = s->filePath(QStringLiteral("drag-%1").arg(++seq));
    if (!QDir().mkpath(dir)) { err = QStringLiteral("cannot create %1").arg(dir); return {}; }
    return dir;
}

/// A QListView that takes drops: the owner decides what it accepts and what a drop does.
class DropView : public QListView {
public:
    std::function<bool(const QMimeData&)> accepts;
    std::function<void(const QMimeData&, bool shift)> dropped;
    std::function<void(const QModelIndex&)> activate;   ///< Enter / Return on the current row
    /// GH #586 (Single): what a drag out of this list carries, made when the drag STARTS. Absent = the model's own
    /// payload (the internal drag to the host pane).
    std::function<QMimeData*()> make_drag;

public:
    /// What a test drives: the viewport's event path, which is how a real drop reaches dropEvent (a scroll area
    /// ignores drag events delivered to the view itself).
    bool deliver(QEvent* e) { return viewportEvent(e); }

protected:
    void keyPressEvent(QKeyEvent* e) override {
        if ((e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) && activate && currentIndex().isValid()) {
            activate(currentIndex());
            return;
        }
        QListView::keyPressEvent(e);
    }
    void startDrag(Qt::DropActions supported) override {
        if (!make_drag) { QListView::startDrag(supported); return; }
        const QModelIndexList sel = selectedIndexes();
        if (sel.isEmpty()) return;
        QMimeData* md = make_drag();   // the files exist before the drag does: no platform timing is relied on
        if (!md) return;
        auto* drag = new QDrag(this);
        drag->setMimeData(md);
        const QIcon icon = qvariant_cast<QIcon>(model()->data(sel.first(), Qt::DecorationRole));
        if (!icon.isNull()) drag->setPixmap(icon.pixmap(32, 32));
        drag->exec(Qt::CopyAction, Qt::CopyAction);
    }
    void dragEnterEvent(QDragEnterEvent* e) override { take(e); }
    void dragMoveEvent(QDragMoveEvent* e) override { take(e); }
    void dropEvent(QDropEvent* e) override {
        if (!accepts || !e->mimeData() || !accepts(*e->mimeData())) { e->ignore(); return; }
        e->setDropAction(Qt::CopyAction);
        e->accept();
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        const bool shift = (e->modifiers() & Qt::ShiftModifier) != 0;
#else
        const bool shift = (e->keyboardModifiers() & Qt::ShiftModifier) != 0;
#endif
        if (dropped) dropped(*e->mimeData(), shift);
    }

private:
    template <class E> void take(E* e) {
        if (accepts && e->mimeData() && accepts(*e->mimeData())) { e->setDropAction(Qt::CopyAction); e->accept(); }
        else e->ignore();
    }
};

#ifdef _WIN32
/// GH #595: the host pane's drive selector. The list is re-read each time the popup opens, so a USB stick plugged in
/// while the window is open shows up.
class DriveCombo : public QComboBox {
public:
    std::function<void()> refill;
    void showPopup() override {
        if (refill) refill();
        QComboBox::showPopup();
    }
};
#endif

/// A wait cursor for the length of an engine call (the engines have no progress callback).
struct WaitCursor {
    WaitCursor() { QApplication::setOverrideCursor(Qt::WaitCursor); }
    ~WaitCursor() { QApplication::restoreOverrideCursor(); }
};

}  // namespace

SdManagerDialog::SdManagerDialog(Emulator& emu, const sm::Remembered& remembered, const QString& host_fallback, QWidget* parent,
                                 sm::Style style)
    : QDialog(parent), emu_(emu), host_fallback_(host_fallback), style_(style) {
    setWindowTitle(tr("SD Card File Manager"));
    setObjectName(QStringLiteral("sdcard_manager_dialog"));
    resize(default_size(style));

    // ---- the card pane ----
    slot_combo_ = new QComboBox;
    slot_combo_->setObjectName(QStringLiteral("slot_combo"));
    read_only_box_ = new QCheckBox(tr("Read-only"));
    read_only_box_->setObjectName(QStringLiteral("read_only_box"));
    card_path_ = new QLabel;
    card_path_->setObjectName(QStringLiteral("card_path"));
    card_path_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    card_note_ = new QLabel;
    card_note_->setObjectName(QStringLiteral("card_note"));
    card_note_->setWordWrap(true);
    // A long path must never widen its pane: the panes are the same size whatever they show.
    card_path_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    card_note_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);

    card_model_ = new SdCardModel(this);
    auto* card_view = new DropView;
    card_view_ = card_view;
    card_view_->setObjectName(QStringLiteral("card_view"));
    card_view_->setModel(card_model_);
    card_view_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    card_view_->setDragEnabled(true);
    card_view_->setDragDropMode(QAbstractItemView::DragDrop);
    card_view_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    card_view_->setAcceptDrops(true);
    card_view_->setContextMenuPolicy(Qt::CustomContextMenu);
    // Files and folders of the host, from this window's host pane or from the system's file browser. Every URL must be a
    // local file (a drag that carries an http or smb URL could only be dropped to be ignored), and the card's own
    // payload is never taken back (a Single-pane drag-out carries URLs too).
    card_view->accepts = [](const QMimeData& m) { return accepts_host_drop(m); };
    card_view->dropped = [this](const QMimeData& m, bool shift) { drop_on_card(m, shift); };

    // Each pane is a bold title (what it is), its folder's path and its list, and nothing else: the selector, the
    // Read-only box and the note are below, so the two panes are the same size with their top and bottom edges aligned.
    // The one exception is Windows, where the host path row carries the drive selector (GH #595); the card path label
    // is then given the combo's height so the two lists still start at the same y.
    auto make_title = [](const QString& text, const char* name) {
        auto* t = new QLabel(QStringLiteral("<b>") + text.toHtmlEscaped() + QStringLiteral("</b>"));
        t->setObjectName(QString::fromLatin1(name));
        t->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        return t;
    };
    auto* left = new QVBoxLayout;
    left->addWidget(make_title(tr("SD Card"), "card_title"));
    // The card path row: the label, and in Single the New Folder button right of it (apply_style moves it).
    card_path_row_ = new QHBoxLayout;
    card_path_row_->setContentsMargins(0, 0, 0, 0);
    card_path_row_->addWidget(card_path_, 1);
    left->addLayout(card_path_row_);
    // Files dropped on the main window wait here for Copy Here (hidden when nothing is pending).
    pending_bar_ = new QWidget;
    pending_bar_->setObjectName(QStringLiteral("pending_bar"));
    auto* pending_row = new QHBoxLayout(pending_bar_);
    pending_row->setContentsMargins(0, 0, 0, 0);
    pending_label_ = new QLabel;
    pending_label_->setObjectName(QStringLiteral("pending_label"));
    pending_label_->setWordWrap(true);
    pending_label_->setTextFormat(Qt::PlainText);
    pending_label_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    pending_copy_here_ = new QPushButton(tr("Copy Here"));
    pending_copy_here_->setObjectName(QStringLiteral("pending_copy_here"));
    pending_copy_here_->setVisible(false);
    pending_cancel_ = new QPushButton(tr("Cancel"));
    pending_cancel_->setObjectName(QStringLiteral("pending_cancel"));
    pending_cancel_->setVisible(false);
    pending_row->addWidget(pending_label_, 1);
    pending_bar_->setVisible(false);
    left->addWidget(pending_bar_);
    connect(pending_copy_here_, &QPushButton::clicked, this, [this] { copy_pending(); });
    connect(pending_cancel_, &QPushButton::clicked, this, [this] { cancel_pending(); });
    drop_hint_ = new QLabel(tr("Drag files and folders here from your file browser to copy them onto the card (hold Shift to "
                               "move them). Drag items out of this list to copy them to your computer."));
    drop_hint_->setObjectName(QStringLiteral("drop_hint"));
    drop_hint_->setWordWrap(true);
    left->addWidget(card_view_, 1);

    // ---- the host pane ----
    host_fs_ = new QFileSystemModel(this);
    host_fs_->setReadOnly(true);   // Qt's own drop and rename never act behind the manager's back
    host_model_ = new SdHostModel(host_fs_, this);
    host_path_ = new QLabel;
    host_path_->setObjectName(QStringLiteral("host_path"));
    host_path_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    host_path_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto* host_view = new DropView;
    host_view_ = host_view;
    host_view_->setObjectName(QStringLiteral("host_view"));
    host_view_->setModel(host_model_);
    for (QListView* v : {card_view_, host_view_}) {   // the two panes look alike: one icon size, one row height
        v->setIconSize(QSize(16, 16));
        v->setUniformItemSizes(true);
        v->setSpacing(0);
    }
    host_view_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    host_view_->setDragEnabled(true);
    host_view_->setAcceptDrops(true);
    host_view_->setDragDropMode(QAbstractItemView::DragDrop);
    host_view_->setEditTriggers(QAbstractItemView::NoEditTriggers);   // never Qt's inline rename: it would bypass the held-file check
    host_view_->setContextMenuPolicy(Qt::CustomContextMenu);
    host_view->accepts = [](const QMimeData& m) { return m.hasFormat(QString::fromLatin1(SdCardModel::kMime)); };
    host_view->dropped = [this](const QMimeData& m, bool shift) { drop_on_host(m, shift); };

    auto* right = new QVBoxLayout;
    host_title_ = make_title(tr("Host filesystem"), "host_title");
    right->addWidget(host_title_);
#ifdef _WIN32
    // GH #595: Windows has drive letters and the host pane could only show the drive it opened on. Built on Windows
    // only: the other platforms have no drive letters, so there is no widget, hidden or not, to lay out.
    auto* drive_combo = new DriveCombo;
    host_drive_combo_ = drive_combo;
    host_drive_combo_->setObjectName(QStringLiteral("host_drive_combo"));
    host_drive_combo_->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    host_drive_combo_->setToolTip(tr("The drive the host pane shows"));
    drive_combo->refill = [this] { refill_drives(); };
    card_path_->setMinimumHeight(host_drive_combo_->sizeHint().height());
    auto* host_path_row = new QHBoxLayout;
    host_path_row->setContentsMargins(0, 0, 0, 0);
    host_path_row->addWidget(host_drive_combo_);
    host_path_row->addWidget(host_path_, 1);
    right->addLayout(host_path_row);
#else
    right->addWidget(host_path_);
#endif
    right->addWidget(host_view_, 1);

    // ---- between them ----
    to_host_button_ = new QPushButton(tr("Copy >"));
    to_host_button_->setObjectName(QStringLiteral("copy_to_host"));
    to_card_button_ = new QPushButton(tr("< Copy"));
    to_card_button_->setObjectName(QStringLiteral("copy_to_card"));
    // The arrow points at the pane that gets the folder, as on the Copy buttons.
    new_folder_host_button_ = new QPushButton(tr("New Folder >"));
    new_folder_host_button_->setObjectName(QStringLiteral("new_folder_on_host"));
    new_folder_host_button_->setToolTip(tr("Make a folder in the folder the host pane shows (F7 in that pane)"));
    new_folder_card_button_ = new QPushButton(tr("< New Folder"));
    new_folder_card_button_->setObjectName(QStringLiteral("new_folder_on_card"));
    new_folder_card_button_->setToolTip(tr("Make a folder in the folder the SD card pane shows (F7 in that pane)"));
    auto* middle = new QVBoxLayout;
    middle_ = middle;
    middle->addStretch(1);
    middle->addWidget(to_host_button_);
    middle->addWidget(to_card_button_);
    middle->addWidget(new_folder_host_button_);
    middle->addWidget(new_folder_card_button_);
    middle->addStretch(1);

    auto* panes = new QHBoxLayout;
    panes_ = panes;
    panes->addLayout(left, 1);
    panes->addLayout(middle);
    panes->addLayout(right, 1);
    card_view_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    host_view_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    close_button_ = new QPushButton(tr("Close"));
    auto* close = close_button_;
    close->setObjectName(QStringLiteral("close_button"));
    auto* bottom = new QHBoxLayout;
    bottom->addWidget(slot_combo_);
    bottom->addWidget(read_only_box_);
    new_card_image_button_ = new QPushButton(tr("New Card Image..."));
    new_card_image_button_->setObjectName(QStringLiteral("new_card_image"));
    bottom->addWidget(new_card_image_button_);
    bottom->addStretch(1);
    bottom->addWidget(pending_copy_here_);   // while a copy waits, Copy Here and Cancel stand in Close's place
    bottom->addWidget(pending_cancel_);
    bottom->addWidget(close);
    auto* outer = new QVBoxLayout(this);
    outer->addWidget(drop_hint_);   // Single only: one row over the pane, the whole width of the window
    outer->addLayout(panes, 1);
    outer->addWidget(card_note_);   // the permanent note, or why the card is read-only: one row under both panes
    outer->addLayout(bottom);
    // Enter = Copy Here while a copy waits (nothing otherwise: hidden); explicit, because Qt would otherwise pick the first
    // push button of the focus chain, which the move into the bottom row makes "Copy >".
    pending_copy_here_->setDefault(true);

    // ---- actions: one set per pane, in its context menu and on its keys ----
    auto add_actions = [this](QListView* view, Side side, const QString& prefix) {
        auto make = [&](const char* name, const QString& text, const QKeySequence& key, std::function<void()> fn) {
            auto* a = new QAction(text, view);
            a->setObjectName(prefix + QLatin1String(name));
            if (!key.isEmpty()) {
                a->setShortcut(key);
                a->setShortcutContext(Qt::WidgetShortcut);
            }
            view->addAction(a);
            connect(a, &QAction::triggered, this, [fn = std::move(fn)] { fn(); });
            return a;
        };
        make("copy", side == Side::Card ? tr("Copy to the host folder") : tr("Copy to the card"), QKeySequence(),
             [this, side] { if (side == Side::Card) copy_to_host(); else copy_to_card(); });
        make("rename", tr("Rename"), QKeySequence(Qt::Key_F2), [this, side] { rename_selected(side); });
        make("delete", tr("Delete"), QKeySequence(Qt::Key_Delete), [this, side] { delete_selected(side); });
        make("new_folder", tr("New Folder"), QKeySequence(Qt::Key_F7), [this, side] { new_folder(side); });
        if (side == Side::Card)   // the host listing follows the file system by itself
            make("refresh", tr("Refresh"), QKeySequence(Qt::Key_F5), [this] { relist_card(); });
    };
    add_actions(card_view_, Side::Card, QStringLiteral("card_"));
    add_actions(host_view_, Side::Host, QStringLiteral("host_"));
    for (QListView* v : {card_view_, host_view_})
        connect(v, &QWidget::customContextMenuRequested, this, [this, v](const QPoint& pos) {
            QMenu menu(v);
            for (QAction* a : v->actions()) menu.addAction(a);
            update_actions();
            menu.exec(v->viewport()->mapToGlobal(pos));
        });

    // ---- signals ----
    connect(slot_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int i) {
        if (resetting_ || i < 0) return;
        show_slot(slot_combo_->itemData(i).toInt(), QStringLiteral("/"));
    });
    connect(read_only_box_, &QCheckBox::toggled, this, [this] { update_actions(); });
    connect(new_card_image_button_, &QPushButton::clicked, this, [this] { new_card_image(); });
    connect(to_host_button_, &QPushButton::clicked, this, [this] { copy_to_host(); });
    connect(to_card_button_, &QPushButton::clicked, this, [this] { copy_to_card(); });
    connect(new_folder_host_button_, &QPushButton::clicked, this, [this] { new_folder(Side::Host); });
    connect(new_folder_card_button_, &QPushButton::clicked, this, [this] { new_folder(Side::Card); });
    connect(close, &QPushButton::clicked, this, &QDialog::accept);
#ifdef _WIN32
    // A user choice only (setCurrentIndex does not emit activated): the drive's top folder, unless it is the one shown
    // or it cannot be listed now; then the box goes back to the drive the pane still shows.
    connect(host_drive_combo_, QOverload<int>::of(&QComboBox::activated), this, [this](int i) {
        if (i < 0) return;
        const QString root = host_drive_combo_->itemData(i).toString();
        const std::vector<std::string> drives = sm::host_drives();
        if (sm::drive_index(drives, root.toStdString()) == sm::drive_index(drives, host_dir_.toStdString())) {
            refill_drives();
            return;
        }
        if (!sm::drive_ready(root.toStdString())) {
            box(tr("SD Card File Manager"),
                tr("Drive %1 cannot be opened: it has no disk, or it is not ready.").arg(QDir::toNativeSeparators(root)),
                QMessageBox::Ok, QMessageBox::Warning);
            refill_drives();
            return;
        }
        navigate_host(root);
    });
#endif
    // A double-click and Enter do the same: a folder is entered, the up row goes to the parent.
    card_view->activate = [this](const QModelIndex& i) { activate_card(i); };
    host_view->activate = [this](const QModelIndex& i) { activate_host(i); };
    connect(card_view_, &QAbstractItemView::doubleClicked, this, [this](const QModelIndex& i) { activate_card(i); });
    connect(host_view_, &QAbstractItemView::doubleClicked, this, [this](const QModelIndex& i) { activate_host(i); });
    connect(card_view_->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] { update_actions(); });
    connect(host_view_->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] { update_actions(); });

    apply_style();

    // ---- what to open on: THE EMULATOR WINS ----
    const sm::Resolved r = sm::resolve_remembered(remembered, sm::card_slots(emu_), host_fallback.toStdString(),
                                                  QDir::homePath().toStdString());
    shown_slots_ = sm::card_slots(emu_);
    apply_slots();
    show_slot(r.slot, SdCardModel::card_text(r.card_dir));
    navigate_host(QString::fromStdString(r.host_dir));

    poll_ = new QTimer(this);
    poll_->setInterval(500);
    connect(poll_, &QTimer::timeout, this, [this] { check_card_change(); });
    poll_->start();
}

SdManagerDialog::~SdManagerDialog() = default;

bool SdManagerDialog::deliver_event_for_test(Side side, QEvent& ev) {
    return static_cast<DropView*>(side == Side::Card ? card_view_ : host_view_)->deliver(&ev);
}

void SdManagerDialog::stop_polling_for_test() {
    if (poll_) poll_->stop();
}

sm::Remembered SdManagerDialog::remembered() const {
    sm::Remembered r;
    if (slot_ >= 0) r.card_image = shown_slots_[static_cast<size_t>(slot_)].image;
    r.card_dir = sm::encode_card_dir(SdCardModel::card_bytes(card_dir_));
    r.host_dir = host_dir_.toStdString();
    return r;
}

// ---------------------------------------------------------------------------
// What the panes show
// ---------------------------------------------------------------------------

void SdManagerDialog::apply_slots() {
    resetting_ = true;
    slot_combo_->clear();
    for (int s = 0; s < 2; ++s) {
        const sm::SlotInfo& si = shown_slots_[static_cast<size_t>(s)];
        // "SD Card 1: game.img" / "SD Card 2: <empty>"; the full path is the tooltip. The read-only state and its reason
        // stay where they were: the Read-only box (forced, greyed, the reason as its tooltip) and the note beside it.
        const QString name = si.mounted ? QFileInfo(QString::fromStdString(si.image)).fileName() : tr("<empty>");
        slot_combo_->addItem(tr("SD Card %1: %2").arg(s + 1).arg(name), s);
        if (si.mounted) slot_combo_->setItemData(s, QDir::toNativeSeparators(QString::fromStdString(si.image)), Qt::ToolTipRole);
        if (auto* m = qobject_cast<QStandardItemModel*>(slot_combo_->model()))
            if (QStandardItem* item = m->item(s)) item->setEnabled(si.mounted);
    }
    if (slot_ >= 0) slot_combo_->setCurrentIndex(slot_);
    resetting_ = false;
}

void SdManagerDialog::show_slot(int slot, const QString& dir) {
    shown_slots_ = sm::card_slots(emu_);
    slot_ = slot;
    card_dir_ = dir.isEmpty() ? QStringLiteral("/") : dir;
    apply_slots();
    if (slot_ < 0 || !shown_slots_[static_cast<size_t>(slot_)].mounted) {
        slot_ = -1;
        card_model_->set_location(QString(), QStringLiteral("/"));
        card_path_->setText(QString());
    } else {
        const sm::SlotInfo& si = shown_slots_[static_cast<size_t>(slot_)];
        bool ok = card_model_->set_location(QString::fromStdString(si.image), card_dir_);
        if (!ok && card_dir_ != QLatin1String("/")) {   // the folder is gone (a guest or a remote client removed it): the root
            card_dir_ = QStringLiteral("/");
            ok = card_model_->set_location(QString::fromStdString(si.image), card_dir_);
        }
        card_path_->setText(SdCardModel::card_shown(card_dir_));
        (void)ok;
    }
    note_card_state();
    refresh_card_note();
    update_actions();
}

// What the shown card looked like at the last listing: the write generation (the guest, or any engine, wrote) and the
// image's size and time (another program wrote a plain image). The poll compares them.
static std::uint64_t image_stamp(const std::string& img) {
    std::error_code ec;
    const std::uintmax_t size = std::filesystem::file_size(img, ec);
    const auto mt = std::filesystem::last_write_time(img, ec).time_since_epoch().count();
    return static_cast<std::uint64_t>(size) * 1000003ULL ^ static_cast<std::uint64_t>(mt);
}

void SdManagerDialog::note_card_state() {
    seen_generation_ = SdCardDevice::host_write_generation();
    seen_image_stamp_ = slot_ < 0 ? 0 : image_stamp(shown_slots_[static_cast<size_t>(slot_)].image);
}

bool SdManagerDialog::image_changed() const {
    return slot_ >= 0 && image_stamp(shown_slots_[static_cast<size_t>(slot_)].image) != seen_image_stamp_;
}

void SdManagerDialog::refresh_card_note() {
    if (card_busy()) {
        card_note_->setText(tr("The SD card is being changed by another action."));
        return;
    }
    if (slot_ < 0) {
        card_note_->setText(tr("No SD card in this slot."));
        return;
    }
    const sm::SlotInfo& si = shown_slots_[static_cast<size_t>(slot_)];
    if (!card_model_->error().isEmpty()) {
        card_note_->setText(tr("The card cannot be read: %1").arg(card_model_->error()));
    } else if (!si.writable) {
        card_note_->setText(QString::fromStdString(si.read_only_reason));
    } else {
        QString text = permanent_note();
        if (const auto j = sd_write_journal::for_image(si.image))
            text += QStringLiteral(" ") + tr("Changes go into the writes file %1.").arg(QDir::toNativeSeparators(QString::fromStdString(j->file())));
        card_note_->setText(text);
    }
}

// The shown folder again (the guest or another program changed the card): the selection is kept by path, and so is the
// scroll position (the setValue() below is redundant on this Qt, which keeps the value over a model reset; kept in case).
void SdManagerDialog::relist_card() {
    if (slot_ < 0 || card_busy()) return;
    const QStringList sel = selected_card_paths();
    const int scroll = card_view_->verticalScrollBar()->value();
    const bool ok = card_model_->reload();
    if (!ok && card_dir_ != QLatin1String("/")) {   // the folder is gone: the root, as show_slot does
        show_slot(slot_, QStringLiteral("/"));
        return;
    }
    for (const QString& p : sel) {
        const int r = card_model_->row_of_path(p);
        if (r >= 0) card_view_->selectionModel()->select(card_model_->index(r, 0), QItemSelectionModel::Select);
    }
    card_view_->verticalScrollBar()->setValue(scroll);
    note_card_state();
    refresh_card_note();
    update_actions();
}

void SdManagerDialog::changeEvent(QEvent* e) {
    QDialog::changeEvent(e);
    if (e->type() == QEvent::ActivationChange && isActiveWindow()) relist_card();
}

int SdManagerDialog::card_reloads_for_test() const { return card_model_->reloads(); }

void SdManagerDialog::navigate_card(const QString& dir) {
    if (slot_ < 0 || card_busy()) return;
    show_slot(slot_, dir);
}

void SdManagerDialog::activate_card(const QModelIndex& i) {
    if (!i.isValid()) return;
    if (card_model_->is_up_row(i.row())) {
        navigate_card(SdCardModel::parent_path(card_dir_));
        return;
    }
    const QString p = card_model_->path_of(i.row());
    if (!p.isEmpty() && card_model_->is_dir(i.row())) navigate_card(p);
}

void SdManagerDialog::activate_host(const QModelIndex& i) {
    if (!i.isValid()) return;
    if (host_model_->is_up_row(i.row())) {
        const QString parent = QFileInfo(host_dir_).dir().absolutePath();
        if (!parent.isEmpty() && parent != host_dir_) navigate_host(parent);
        return;
    }
    if (host_model_->is_dir(i)) navigate_host(host_model_->file_path(i));
}

QSize SdManagerDialog::default_size() { return QSize(1080, 624); }

QSize SdManagerDialog::default_size(sm::Style style) {
    return style == sm::Style::Single ? QSize(default_size().width() / 2, default_size().height()) : default_size();
}

void SdManagerDialog::apply_style() {
    const bool single = style_ == sm::Style::Single;
    for (QWidget* w : std::initializer_list<QWidget*>{host_title_, host_path_, host_view_, to_host_button_, to_card_button_,
                                                      new_folder_host_button_})
        w->setVisible(!single);
#ifdef _WIN32
    host_drive_combo_->setVisible(!single);
#endif
    // GH #595: in Single the middle column holds only stretch, so the list takes the whole width, and the one New
    // Folder button sits at the right end of the card's folder line. The same widget moves back in Dual (idempotent:
    // this runs at construction and on every set_style).
    QPushButton* nf = new_folder_card_button_;
    if (single) {
        middle_->removeWidget(nf);
        if (card_path_row_->indexOf(nf) < 0) card_path_row_->addWidget(nf, 0);
    } else {
        card_path_row_->removeWidget(nf);
        if (middle_->indexOf(nf) < 0) middle_->insertWidget(middle_->indexOf(new_folder_host_button_) + 1, nf);
    }
    drop_hint_->setVisible(single);
    panes_->setStretch(2, single ? 0 : 1);   // the hidden host column claims no width
    // One pane: the arrow of the button would point at nothing, and there is no host folder to copy to.
    new_folder_card_button_->setText(single ? tr("New Folder") : tr("< New Folder"));
    if (QAction* a = findChild<QAction*>(QStringLiteral("card_copy"))) a->setVisible(!single);
    // Dragging items OUT to the system's file browser is the Single pane's way to get files off the card; the dual
    // window keeps its internal drag to the host pane.
    static_cast<DropView*>(card_view_)->make_drag = single ? std::function<QMimeData*()>([this] { return prepare_drag_out(); })
                                                          : std::function<QMimeData*()>();
}

void SdManagerDialog::set_style(sm::Style style) {
    if (style == style_) return;
    style_ = style;
    apply_style();
    resize(default_size(style_).width(), height());
}

bool SdManagerDialog::drag_out_active_for_test() const { return static_cast<DropView*>(card_view_)->make_drag != nullptr; }

void SdManagerDialog::reset_drag_out_session_for_test() { drag_out_session().reset(); }

// GH #586: the drag out of the card pane. The selection is copied (never moved: the card is only READ) into a new
// directory of the drag-out store BEFORE the drag starts, and the payload names what was made. A failure shows its
// report, removes the directory and starts no drag.
QMimeData* SdManagerDialog::prepare_drag_out() {
    // As copy_to_host(): what was selected and the identity of each entry as listed, before anything can re-list.
    const QStringList paths = selected_card_paths();
    const QStringList stamps = selected_card_stamps(paths);
    CardNow c;
    if (!card_now(false, c) || paths.isEmpty()) return nullptr;
    QString err;
    const QString dir = new_drag_out_dir(err);
    if (dir.isEmpty()) {
        box(tr("SD Card File Manager"), tr("Cannot prepare the files to drag: %1").arg(err), QMessageBox::Ok, QMessageBox::Warning);
        return nullptr;
    }
    sm::TransferRequest req;
    req.from = sm::Side::Card;
    req.image = c.image;
    req.dest_dir = dir.toStdString();
    for (int i = 0; i < paths.size(); ++i)
        req.items.push_back({SdCardModel::card_bytes(paths[i]), SdCardModel::card_shown(paths[i]).toStdString(), false,
                             SdCardModel::card_bytes(stamps[i])});
    req.held_files = sm::held_host_files(emu_);
    sm::TransferHooks h = hooks();
    // The directory is new and empty, so nothing should exist; if something ever asks, the drag is abandoned: no box
    // can open while the user holds the mouse button.
    h.ask_overwrite = [](const std::string&, bool) { return sm::OverwriteAnswer::Cancel; };
    sm::TransferReport rep;
    {
        WaitCursor wait;
        rep = sm::run_transfer(req, h);
    }
    if (!rep.failed.empty() || !rep.error.empty() || rep.cancelled || !rep.not_attempted.empty()) {
        show_report(tr("Drag out"), rep);
        QDir(dir).removeRecursively();
        return nullptr;
    }
    QList<QUrl> urls;
    for (const QFileInfo& fi : QDir(dir).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System))
        urls << QUrl::fromLocalFile(fi.absoluteFilePath());
    auto* m = new QMimeData;
    m->setData(QString::fromLatin1(SdCardModel::kMime), SdCardModel::encode_items(QString::fromStdString(c.image), paths, stamps));
    m->setUrls(urls);
    return m;
}

#ifdef _WIN32
// GH #595: the drive list as the OS reports it now, with the box on the drive the host pane shows (blank when that
// drive is gone or there is no folder). No volume name is read: that is I/O on every drive, and a dead network drive can
// block. drive_ready() is the one call that may block, and only when the user picks a drive.
void SdManagerDialog::refill_drives() {
    const std::vector<std::string> drives = sm::host_drives();
    const QSignalBlocker block(host_drive_combo_);
    host_drive_combo_->clear();
    for (const std::string& d : drives) {
        const QString root = QString::fromStdString(d);
        host_drive_combo_->addItem(QDir::toNativeSeparators(root), root);
    }
    host_drive_combo_->setCurrentIndex(sm::drive_index(drives, host_dir_.toStdString()));
}
#endif

void SdManagerDialog::navigate_host(const QString& dir) {
    host_dir_ = dir;
    host_model_->set_dir(dir);
#ifdef _WIN32
    refill_drives();
#endif
    if (dir.isEmpty()) {
        host_path_->setText(QString());
        return;
    }
    host_path_->setText(QDir::toNativeSeparators(dir));
    update_actions();
}

void SdManagerDialog::refresh() {
    if (!card_busy()) show_slot(slot_, card_dir_);
    if (!host_dir_.isEmpty()) navigate_host(host_dir_);
}

bool SdManagerDialog::check_card_change() {
    // Inert while a card operation owns the card: not one card call (card_slots() probes the image through FatFs).
    if (card_busy()) {
        was_busy_ = true;
        refresh_card_note();
        update_actions();
        return false;
    }
    const bool resumed = was_busy_;
    was_busy_ = false;
    const std::array<sm::SlotInfo, 2> now = sm::card_slots(emu_);
    bool changed = false;
    if (slot_ >= 0) {
        const sm::SlotInfo& a = shown_slots_[static_cast<size_t>(slot_)];
        const sm::SlotInfo& b = now[static_cast<size_t>(slot_)];
        changed = a.mounted != b.mounted || (b.mounted && !sdcard::same_image_file(a.image, b.image));
    } else {
        changed = std::any_of(now.begin(), now.end(), [](const sm::SlotInfo& s) { return s.mounted; });
    }
    if (!changed) {
        // The OTHER slot may have gained or lost a card, and writability can change (an RZX recording started): keep the
        // selector, the labels and the actions true to the machine.
        if (std::any_of(now.begin(), now.end(), [this](const sm::SlotInfo& s) {
                const sm::SlotInfo& o = shown_slots_[static_cast<size_t>(s.slot)];
                return s.mounted != o.mounted || (s.mounted && !sdcard::same_image_file(s.image, o.image)) ||
                       s.writable != o.writable || s.read_only_reason != o.read_only_reason;
            }))
            show_slot(slot_, card_dir_);   // re-reads the slots and relists
        else if (slot_ >= 0 && (resumed || SdCardDevice::host_write_generation() != seen_generation_ || image_changed()))
            relist_card();   // the card's content may have changed: the guest wrote, or another program did
        else if (resumed)
            update_actions();
        return false;
    }
    // The emulator wins: the card pane resets to what the machine has now, at its ROOT.
    int next = -1;
    if (slot_ >= 0 && now[static_cast<size_t>(slot_)].mounted) next = slot_;
    else for (const sm::SlotInfo& s : now) if (s.mounted) { next = s.slot; break; }
    show_slot(next, QStringLiteral("/"));
    return true;
}

QStringList SdManagerDialog::selected_card_paths() const {
    QStringList out;
    for (const QModelIndex& i : card_view_->selectionModel()->selectedIndexes()) {
        const QString p = card_model_->path_of(i.row());   // "" = shown, never acted on
        if (!p.isEmpty() && !out.contains(p)) out << p;
    }
    return out;
}

QStringList SdManagerDialog::selected_card_stamps(const QStringList& paths) const {
    QStringList out;
    for (const QString& p : paths) {
        const int r = card_model_->row_of_path(p);
        out << (r >= 0 ? card_model_->stamp_of(r) : QString());
    }
    return out;
}

QStringList SdManagerDialog::selected_host_paths() const {
    QStringList out;
    for (const QModelIndex& i : host_view_->selectionModel()->selectedIndexes()) {
        const QString p = host_model_->file_path(i);   // "" = the up row, never acted on
        if (!p.isEmpty() && !out.contains(p)) out << p;
    }
    return out;
}

void SdManagerDialog::update_actions() {
    const bool busy = card_busy();
    slot_combo_->setEnabled(!busy);
    card_view_->setEnabled(!busy);
    const bool card_there = slot_ >= 0 && !busy;
    const bool writable = card_there && shown_slots_[static_cast<size_t>(slot_)].writable;
    if (busy) {
        // inert: greyed, the user's own choice left as it is
        read_only_box_->setEnabled(false);
        read_only_box_->setToolTip(tr("The SD card is being changed by another action."));
    } else if (writable) {
        if (ro_forced_) {   // the box was forced on for a card jnext cannot write: the user's own choice comes back
            QSignalBlocker block(read_only_box_);
            read_only_box_->setChecked(ro_user_choice_);
            ro_forced_ = false;
        }
        read_only_box_->setEnabled(true);
        read_only_box_->setToolTip(QString());
    } else {
        // Forced on and greyed, with the reason as its tooltip (and the note under the panes).
        QSignalBlocker block(read_only_box_);
        if (!ro_forced_) {
            ro_user_choice_ = read_only_box_->isChecked();
            ro_forced_ = true;
        }
        read_only_box_->setChecked(true);
        read_only_box_->setEnabled(false);
        read_only_box_->setToolTip(busy ? tr("The SD card is being changed by another action.")
                                        : card_there ? QString::fromStdString(shown_slots_[static_cast<size_t>(slot_)].read_only_reason)
                                                     : tr("No SD card in this slot."));
    }
    new_card_image_button_->setEnabled(!busy);   // it writes no slot's card, but FatFs is not reentrant
    const bool card_write = writable && !busy && !read_only_box_->isChecked();
    const bool card_sel = !card_view_->selectionModel()->selectedIndexes().isEmpty();
    const bool host_sel = !host_view_->selectionModel()->selectedIndexes().isEmpty();
    to_host_button_->setEnabled(card_there && card_sel);
    to_card_button_->setEnabled(card_write && host_sel);
    auto en = [this](const char* n, bool on) { if (QAction* a = findChild<QAction*>(QString::fromLatin1(n))) a->setEnabled(on); };
    en("card_copy", card_there && card_sel);
    en("card_rename", card_write && card_sel);
    en("card_delete", card_write && card_sel);
    en("card_new_folder", card_write);
    en("card_refresh", card_there);
    en("host_copy", card_write && host_sel);
    en("host_rename", host_sel);
    en("host_delete", host_sel);
    en("host_new_folder", !host_dir_.isEmpty());
    new_folder_card_button_->setEnabled(card_write);
    pending_copy_here_->setEnabled(card_write && !pending_.isEmpty());
    new_folder_host_button_->setEnabled(!host_dir_.isEmpty());
}

// ---------------------------------------------------------------------------
// Questions
// ---------------------------------------------------------------------------

QMessageBox::StandardButton SdManagerDialog::box(const QString& title, const QString& text,
                                                 QMessageBox::StandardButtons buttons, QMessageBox::Icon icon) {
    ++boxes_shown_;
    if (box_hook_) return box_hook_(title, text, buttons);
    QMessageBox mb(icon, title, text, buttons, this);
    return static_cast<QMessageBox::StandardButton>(mb.exec());
}

bool SdManagerDialog::ask_text(const QString& title, const QString& label, const QString& initial, QString& out) {
    ++boxes_shown_;
    if (text_hook_) {
        const std::optional<QString> r = text_hook_(title, label, initial);
        if (!r) return false;
        out = *r;
        return true;
    }
    bool ok = false;
    out = QInputDialog::getText(this, title, label, QLineEdit::Normal, initial, &ok);
    return ok;
}

void SdManagerDialog::show_report(const QString& what, const sm::TransferReport& r) {
    if (r.failed.empty() && r.error.empty() && !r.cancelled && r.not_attempted.empty()) return;
    auto list = [](const std::vector<std::string>& v) {
        QStringList l;
        for (const std::string& s : v) l << QString::fromStdString(s);
        return l.join(QStringLiteral("\n  "));
    };
    QString text = what + QStringLiteral("\n\n");
    if (!r.done.empty()) text += tr("Done (%1):\n  %2\n").arg(r.done.size()).arg(list(r.done));
    if (!r.failed.empty()) text += tr("Failed: %1\n  %2\n").arg(QString::fromStdString(r.failed), QString::fromStdString(r.error));
    else if (!r.error.empty()) text += QString::fromStdString(r.error) + QLatin1Char('\n');
    if (r.cancelled) text += tr("Stopped.\n");
    if (!r.skipped.empty()) text += tr("Skipped (%1):\n  %2\n").arg(r.skipped.size()).arg(list(r.skipped));
    if (!r.not_attempted.empty()) text += tr("Not attempted (%1):\n  %2\n").arg(r.not_attempted.size()).arg(list(r.not_attempted));
    box(tr("SD Card File Manager"), text.trimmed(), QMessageBox::Ok, QMessageBox::Warning);
}

// No pause, no question, no reset: the change goes onto the card at once. The only refusal is the card being owned by
// another card operation (an upgrade or a go back), which the window is inert for anyway.
bool SdManagerDialog::card_gate() { return !card_busy(); }

QString SdManagerDialog::permanent_note() {
    return tr("The machine sees a change when it next reads the folder. Do not change files a running program is using.");
}

bool SdManagerDialog::trash(const QString& path, QString& err) {
    if (trash_hook_) return trash_hook_(path, err);
    if (QFile::moveToTrash(path)) return true;
    err = tr("the system trash did not take it");
    return false;
}

sm::TransferHooks SdManagerDialog::hooks() {
    sm::TransferHooks h;
    h.ask_overwrite = [this](const std::string& dest, bool dest_is_dir) {
        const QString d = QString::fromStdString(dest);
        const QString text = dest_is_dir
            ? tr("'%1' already exists. Merge into it, replacing the files with the same names?").arg(d)
            : tr("'%1' already exists. Replace it?").arg(d);
        const QMessageBox::StandardButton b = box(tr("Already exists"), text,
            QMessageBox::Yes | QMessageBox::YesToAll | QMessageBox::No | QMessageBox::NoToAll | QMessageBox::Cancel);
        switch (b) {
        case QMessageBox::Yes:      return sm::OverwriteAnswer::Replace;
        case QMessageBox::YesToAll: return sm::OverwriteAnswer::ReplaceAll;
        case QMessageBox::No:       return sm::OverwriteAnswer::Skip;
        case QMessageBox::NoToAll:  return sm::OverwriteAnswer::SkipAll;
        default:                    return sm::OverwriteAnswer::Cancel;
        }
    };
    h.trash_host = [this](const std::string& path, std::string& err) {
        QString e;
        const bool ok = trash(QString::fromStdString(path), e);
        if (!ok) err = e.toStdString();
        return ok;
    };
    h.before_card_write = [this] { return card_gate(); };
    return h;
}

bool SdManagerDialog::card_now(bool write, CardNow& out) {
    if (card_busy()) return false;   // a card operation owns the card: nothing is asked of it, and nothing is said
    // The card may have changed under the window: show the truth before acting on a stale view.
    if (check_card_change()) {
        box(tr("SD Card File Manager"), tr("The SD card in this slot has changed; the view was reset to the card the machine has now."),
            QMessageBox::Ok, QMessageBox::Information);
        return false;
    }
    if (slot_ < 0) return false;
    const sm::SlotInfo& si = shown_slots_[static_cast<size_t>(slot_)];
    out.image = si.image;
    out.read_only_reason.clear();
    if (write) {
        if (!si.writable) out.read_only_reason = si.read_only_reason;
        else if (read_only_box_->isChecked()) out.read_only_reason = tr("the Read-only box is ticked").toStdString();
        if (!out.read_only_reason.empty()) {
            box(tr("SD Card File Manager"), tr("The card is read-only: %1").arg(QString::fromStdString(out.read_only_reason)),
                QMessageBox::Ok, QMessageBox::Information);
            return false;
        }
    }
    return true;
}

void SdManagerDialog::host_op_context(CardNow& out) {
    check_card_change();   // keep the view true; a host operation needs no card
    out.image = slot_ >= 0 ? shown_slots_[static_cast<size_t>(slot_)].image : std::string();
    out.read_only_reason.clear();
}

// ---------------------------------------------------------------------------
// Operations
// ---------------------------------------------------------------------------

bool SdManagerDialog::run_and_report(const sm::TransferRequest& req) {
    sm::TransferHooks h = hooks();
    sm::TransferReport rep;
    {
        WaitCursor wait;
        rep = sm::run_transfer(req, h);
    }
    show_report(tr("Copy"), rep);
    refresh();
    return rep.failed.empty() && rep.error.empty() && !rep.cancelled;
}

void SdManagerDialog::copy_to_host() {
    // What the user selected, and the identity of each entry as the pane LISTED it, are taken BEFORE anything can
    // re-list (card_now() and every question run an event loop and the poll): an item that is no longer that entry is
    // not acted on.
    const QStringList paths = selected_card_paths();
    const QStringList stamps = selected_card_stamps(paths);
    CardNow c;
    if (!card_now(false, c) || host_dir_.isEmpty()) return;
    if (paths.isEmpty()) return;
    sm::TransferRequest req;
    req.from = sm::Side::Card;
    req.image = c.image;
    req.dest_dir = host_dir_.toStdString();
    for (int i = 0; i < paths.size(); ++i)
        req.items.push_back({SdCardModel::card_bytes(paths[i]), SdCardModel::card_shown(paths[i]).toStdString(), false,
                             SdCardModel::card_bytes(stamps[i])});
    req.held_files = sm::held_host_files(emu_);
    run_and_report(req);
}

void SdManagerDialog::copy_to_card() {
    CardNow c;
    if (!card_now(true, c)) return;
    const QStringList paths = selected_host_paths();
    if (paths.isEmpty()) return;
    sm::TransferRequest req;
    req.from = sm::Side::Host;
    req.image = c.image;
    req.dest_dir = SdCardModel::card_bytes(card_dir_);
    for (const QString& p : paths) req.items.push_back({p.toStdString(), QFileInfo(p).fileName().toStdString(), false, std::string()});
    req.held_files = sm::held_host_files(emu_);
    run_and_report(req);
}

bool SdManagerDialog::drop_on_host(const QMimeData& data, bool move) {
    CardNow c;
    if (!card_now(move, c) || host_dir_.isEmpty()) return false;
    QString image;
    QStringList paths, stamps;
    if (!SdCardModel::decode_items(data.data(QString::fromLatin1(SdCardModel::kMime)), image, paths, &stamps) ||
        !sdcard::same_image_file(image.toStdString(), c.image)) {
        box(tr("SD Card File Manager"), tr("That drop does not come from the card shown here."), QMessageBox::Ok, QMessageBox::Information);
        return false;
    }
    sm::TransferRequest req;
    req.from = sm::Side::Card;
    req.image = c.image;
    req.dest_dir = host_dir_.toStdString();
    req.move = move;
    for (int i = 0; i < paths.size(); ++i)
        req.items.push_back({SdCardModel::card_bytes(paths[i]), SdCardModel::card_shown(paths[i]).toStdString(), false,
                             i < stamps.size() ? SdCardModel::card_bytes(stamps[i]) : std::string()});
    req.held_files = sm::held_host_files(emu_);
    return run_and_report(req);
}

bool SdManagerDialog::accepts_host_drop(const QMimeData& m) {
    if (!m.hasUrls() || m.hasFormat(QString::fromLatin1(SdCardModel::kMime))) return false;
    const QList<QUrl> urls = m.urls();
    return !urls.isEmpty() && std::all_of(urls.begin(), urls.end(), [](const QUrl& u) { return u.isLocalFile(); });
}

QStringList SdManagerDialog::local_paths(const QMimeData& data) {
    QStringList paths;
    for (const QUrl& u : data.urls())
        if (u.isLocalFile()) paths << u.toLocalFile();
    return paths;
}

bool SdManagerDialog::copy_paths_to_card(const QStringList& paths, bool move, const CardNow& c) {
    if (paths.isEmpty()) return false;
    sm::TransferRequest req;
    req.from = sm::Side::Host;
    req.image = c.image;
    req.dest_dir = SdCardModel::card_bytes(card_dir_);
    req.move = move;
    for (const QString& p : paths) req.items.push_back({p.toStdString(), QFileInfo(p).fileName().toStdString(), false, std::string()});
    req.held_files = sm::held_host_files(emu_);
    return run_and_report(req);
}

bool SdManagerDialog::drop_on_card(const QMimeData& data, bool move) {
    CardNow c;
    if (!card_now(true, c)) return false;
    return copy_paths_to_card(local_paths(data), move, c);
}

void SdManagerDialog::set_pending_copy(const QStringList& paths) {
    pending_ = paths;
    if (pending_.isEmpty()) { cancel_pending(); return; }
    QStringList names;
    for (int i = 0; i < pending_.size() && i < 3; ++i) names << QFileInfo(pending_[i]).fileName();
    QString text = tr("Open the folder on the SD card to copy to, then click Copy Here: %1").arg(names.join(QStringLiteral(", ")));
    if (pending_.size() > 3) text += tr(" and %n more", nullptr, pending_.size() - 3);
    pending_label_->setText(text);
    show_pending(true);
    update_actions();
    show();
    raise();
    activateWindow();
}

bool SdManagerDialog::copy_pending() {
    if (pending_.isEmpty()) return false;
    CardNow c;
    if (!card_now(true, c)) return false;   // refused: the pending copy stays, the user can fix the cause
    const QStringList paths = pending_;
    const bool ok = copy_paths_to_card(paths, false, c);   // never a move
    cancel_pending();
    return ok;
}

void SdManagerDialog::show_pending(bool on) {
    // Showing a child activates the window's layout at once, and a layout that is too wide for the moment grows the
    // window for good: so the row only ever loses widgets before it gains some, and the window keeps its width.
    if (on) {
        new_card_image_button_->setVisible(false);
        close_button_->setVisible(false);
    }
    pending_bar_->setVisible(on);
    pending_copy_here_->setVisible(on);
    pending_cancel_->setVisible(on);
    if (!on) {
        close_button_->setVisible(true);
        new_card_image_button_->setVisible(true);
    }
}

void SdManagerDialog::cancel_pending() {
    pending_.clear();
    show_pending(false);
    update_actions();
}

void SdManagerDialog::rename_selected(Side side) {
    const QStringList sel = side == Side::Card ? selected_card_paths() : selected_host_paths();   // as listed, before any re-list
    const QStringList stamps0 = side == Side::Card ? selected_card_stamps(sel) : QStringList();
    CardNow c;
    if (side == Side::Card ? !card_now(true, c) : (host_op_context(c), false)) return;
    if (sel.size() != 1) {
        box(tr("SD Card File Manager"), tr("Select one item to rename."), QMessageBox::Ok, QMessageBox::Information);
        return;
    }
    const QString old_name = side == Side::Card ? sel.first().section(QLatin1Char('/'), -1) : QFileInfo(sel.first()).fileName();
    QString shown = old_name;
    if (side == Side::Card)
        for (int r = 0; r < card_model_->rowCount(); ++r)
            if (card_model_->path_of(r) == sel.first())
                shown = QString::fromStdString(sdcard::cardops::display_name(card_model_->entry(r)));
    QString name;
    if (!ask_text(tr("Rename"), tr("New name:"), shown, name) || name.isEmpty() || name == shown) return;
    if (side == Side::Card) {
        sm::TransferHooks h = hooks();
        const sm::TransferReport rep = sm::rename_card_item(c.image, SdCardModel::card_bytes(sel.first()),
                                                            SdCardModel::card_bytes(stamps0.first()), name.toStdString(), h,
                                                            c.read_only_reason);
        if (!rep.error.empty())
            box(tr("SD Card File Manager"), tr("Cannot rename: %1").arg(QString::fromStdString(rep.error)), QMessageBox::Ok, QMessageBox::Warning);
    } else {
        const QFileInfo fi(sel.first());
        const QString target = fi.dir().filePath(name);
        QString why;
        if (name.contains(QLatin1Char('/')) || name.contains(QLatin1Char('\\')) || name == QLatin1String(".") || name == QLatin1String(".."))
            why = tr("'%1' is not a usable name").arg(name);
        else if ((QFileInfo::exists(target) || QFileInfo(target).isSymLink()) &&
                 QFileInfo(target).canonicalFilePath() != fi.canonicalFilePath())   // a case-only rename is the same file
            why = tr("'%1' already exists").arg(name);
        else if (sm::is_held(sel.first().toStdString(), sm::held_host_files(emu_)))
            why = tr("it is a file the emulator is using (a card image, an SD-writes file, a recording...)");
        else if (!QFile::rename(sel.first(), target))
            why = tr("the system refused the new name");
        if (!why.isEmpty())
            box(tr("SD Card File Manager"), tr("Cannot rename: %1").arg(why), QMessageBox::Ok, QMessageBox::Warning);
    }
    refresh();
}

void SdManagerDialog::delete_selected(Side side) {
    const QStringList sel = side == Side::Card ? selected_card_paths() : selected_host_paths();   // as listed, before any re-list
    const QStringList stamps0 = side == Side::Card ? selected_card_stamps(sel) : QStringList();
    CardNow c;
    if (side == Side::Card ? !card_now(true, c) : (host_op_context(c), false)) return;
    if (sel.isEmpty()) return;
    const QString what = sel.size() == 1 ? tr("'%1'").arg(side == Side::Card ? SdCardModel::card_shown(sel.first()) : sel.first())
                                         : tr("%1 items").arg(sel.size());
    const QString text = side == Side::Card
        ? tr("Delete %1 from the card? This cannot be undone.").arg(what)
        : tr("Move %1 to the trash?").arg(what);
    if (box(tr("Delete"), text, QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes) return;
    std::vector<std::string> paths, stamps;
    for (const QString& p : sel) paths.push_back(side == Side::Card ? SdCardModel::card_bytes(p) : p.toStdString());
    if (side == Side::Card)
        for (const QString& st : stamps0) stamps.push_back(SdCardModel::card_bytes(st));
    sm::TransferHooks h = hooks();
    sm::TransferReport rep;
    {
        WaitCursor wait;
        rep = sm::delete_items(side == Side::Card ? sm::Side::Card : sm::Side::Host, c.image, paths,
                               sm::held_host_files(emu_), h, c.read_only_reason, stamps);
    }
    show_report(tr("Delete"), rep);
    refresh();
}

void SdManagerDialog::new_card_image() {
    if (card_busy()) return;
    const QStringList choices = [] {
        QStringList l;
        for (const std::string& c : sm::card_size_choices()) l << QString::fromStdString(c);
        return l;
    }();
    QString size;
    if (text_hook_) {
        ++boxes_shown_;
        const std::optional<QString> r = text_hook_(tr("New Card Image"), tr("Size of the new card:"), choices.value(sm::card_size_default()));
        if (!r) return;
        size = *r;
    } else {
        bool ok = false;
        size = QInputDialog::getItem(this, tr("New Card Image"), tr("Size of the new card:"), choices, sm::card_size_default(), true, &ok);
        if (!ok) return;
    }
    QString file;
    const QString start = host_dir_ + QStringLiteral("/sdcard.img");
    if (save_hook_) {
        const std::optional<QString> r = save_hook_(tr("New SD Card Image"), start);
        if (!r) return;
        file = *r;
    } else {
        // the engine refuses an existing name itself: the dialog must not first promise a replace
        file = QFileDialog::getSaveFileName(this, tr("New SD Card Image"), start,
                                            tr("SD card images (*.img *.mmc);;All files (*)"), nullptr,
                                            QFileDialog::DontConfirmOverwrite);
    }
    if (file.isEmpty() || card_busy()) return;   // the questions are modal, but an upgrade may have started meanwhile
    const sm::TransferReport rep = sm::create_card_image(file.toStdString(), size.trimmed().toStdString(),
                                                         sm::held_host_files(emu_));
    if (!rep.error.empty()) {
        box(tr("New Card Image"), tr("Cannot make the card image: %1").arg(QString::fromStdString(rep.error)),
            QMessageBox::Ok, QMessageBox::Warning);
    } else {
        box(tr("New Card Image"),
            tr("Made %1 (%2): an empty FAT32 card with no NextZXOS on it.\n\nTo use it, choose File > Insert Second SD Card Image..., "
               "or copy files onto it.").arg(file, size.trimmed()),
            QMessageBox::Ok, QMessageBox::Information);
    }
    refresh();
}

void SdManagerDialog::new_folder(Side side) {
    CardNow c;
    if (side == Side::Card ? !card_now(true, c) : (host_op_context(c), false)) return;
    QString name;
    if (!ask_text(tr("New Folder"), tr("Name of the new folder:"), tr("New Folder"), name) || name.isEmpty()) return;
    sm::TransferHooks h = hooks();
    const sm::TransferReport rep = side == Side::Card
        ? sm::make_folder(sm::Side::Card, c.image, SdCardModel::card_bytes(card_dir_), name.toStdString(), h, c.read_only_reason)
        : sm::make_folder(sm::Side::Host, c.image, host_dir_.toStdString(), name.toStdString(), h);
    show_report(tr("New Folder"), rep);
    refresh();
}
