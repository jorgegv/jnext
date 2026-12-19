#include "gui/tape_browser_dialog.h"

#include "core/emulator.h"

#include <QAbstractTableModel>
#include <QDialogButtonBox>
#include <QFont>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QPushButton>
#include <QShowEvent>
#include <QTableView>
#include <QVBoxLayout>

#include <algorithm>

/// Lazy rows over the emulator's tape: the row count is cached (reset by
/// TapeBrowserDialog::refresh()), the cells are read from the tape when asked.
class TapeBlockModel : public QAbstractTableModel {
public:
    explicit TapeBlockModel(QObject* parent) : QAbstractTableModel(parent) {}

    /// Re-read everything: a different tape.
    void reset(Emulator* emu) {
        beginResetModel();
        emu_ = emu;
        rows_ = emu ? static_cast<int>(std::min<size_t>(emu->tape_block_count(), kRowCap)) : 0;
        current_ = emu ? static_cast<int>(std::min<size_t>(emu->tape_current_block(), kRowCap)) : 0;
        endResetModel();
    }
    /// The same tape: move the marker.
    void follow_current() {
        const int now = emu_ ? static_cast<int>(std::min<size_t>(emu_->tape_current_block(), kRowCap)) : 0;
        if (now == current_) return;
        const int old = current_;
        current_ = now;
        for (int r : {old, now})
            if (r >= 0 && r < rows_) emit dataChanged(index(r, 0), index(r, kColumns - 1));
    }
    int current() const { return current_; }

    int rowCount(const QModelIndex& parent = {}) const override {
        return parent.isValid() ? 0 : rows_;
    }
    int columnCount(const QModelIndex& parent = {}) const override {
        return parent.isValid() ? 0 : kColumns;
    }
    QVariant headerData(int section, Qt::Orientation o, int role) const override {
        if (o != Qt::Horizontal || role != Qt::DisplayRole) return {};
        static const char* const names[kColumns] = {"#", "Block", "Details"};
        return tr(names[section]);
    }
    QVariant data(const QModelIndex& idx, int role) const override {
        if (!emu_ || !idx.isValid() || idx.row() >= rows_) return {};
        const bool cur = idx.row() == current_;
        if (role == Qt::FontRole) {
            if (!cur) return {};
            QFont f; f.setBold(true); return f;
        }
        if (role != Qt::DisplayRole) return {};
        if (idx.column() == 0)
            return (cur ? QStringLiteral("\u25B6 ") : QString()) + QString::number(idx.row() + 1);
        const TapeBlockInfo info = emu_->tape_block_info(static_cast<size_t>(idx.row()));
        return QString::fromUtf8((idx.column() == 1 ? info.kind : info.detail).c_str());
    }

private:
    static constexpr int kColumns = 3;
    static constexpr size_t kRowCap = 1024 * 1024;   // the core lists no more
    Emulator* emu_ = nullptr;
    int rows_ = 0;
    int current_ = 0;
};

TapeBrowserDialog::TapeBrowserDialog(QWidget* parent) : QDialog(parent) {
    setObjectName("tape_browser_dialog");
    setWindowTitle(tr("Tape Browser"));
    setModal(false);
    resize(560, 420);

    auto* layout = new QVBoxLayout(this);
    label_ = new QLabel(this);
    label_->setObjectName("tape_browser_label");
    label_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(label_);

    model_ = new TapeBlockModel(this);
    table_ = new QTableView(this);
    table_->setObjectName("tape_browser_table");
    table_->setModel(model_);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->verticalHeader()->hide();
    table_->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);   // uniform rows: lazy layout
    table_->horizontalHeader()->setStretchLastSection(true);
    table_->setColumnWidth(0, 80);
    table_->setColumnWidth(1, 150);
    layout->addWidget(table_, 1);

    auto* buttons = new QDialogButtonBox(this);
    go_button_ = buttons->addButton(tr("Go to Block"), QDialogButtonBox::ActionRole);
    go_button_->setObjectName("tape_browser_go");
    go_button_->setDefault(true);
    go_button_->setEnabled(false);
    buttons->addButton(QDialogButtonBox::Close);
    layout->addWidget(buttons);

    connect(go_button_, &QPushButton::clicked, this, [this] {
        const QModelIndex i = table_->currentIndex();
        if (table_->selectionModel()->hasSelection() && i.isValid()) go_to(i.row());
    });
    // Double-click, not activated(): a KDE single-click setting would seek on a click.
    connect(table_, &QTableView::doubleClicked, this,
            [this](const QModelIndex& i) { go_to(i.row()); });
    connect(table_->selectionModel(), &QItemSelectionModel::selectionChanged, this,
            [this] { update_buttons(); });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::close);
}

TapeBrowserDialog::~TapeBrowserDialog() = default;

void TapeBrowserDialog::set_emulator(Emulator* emu) {
    emu_ = emu;
    key_ = QStringLiteral("?");   // a new machine: always re-read
    refresh();
}

QString TapeBrowserDialog::current_key() const {
    if (!emu_) return {};
    if (emu_->tape().is_loaded())
        return "tap|" + QString::fromStdString(emu_->tape().sha256() + "|" + emu_->tape().path());
    if (emu_->tzx_tape().is_loaded())
        return "tzx|" + QString::fromStdString(emu_->tzx_tape().sha256() + "|" + emu_->tzx_tape().path());
    if (emu_->wav_tape().is_loaded())
        return "wav|" + QString::fromStdString(emu_->wav_tape().sha256() + "|" + emu_->wav_tape().path());
    return {};
}

bool TapeBrowserDialog::refresh() {
    const QString key = current_key();
    const bool changed = key != key_;
    if (changed) {
        key_ = key;
        model_->reset(emu_);
        update_label();
        if (model_->rowCount() > 0)
            table_->scrollTo(model_->index(model_->current(), 0), QAbstractItemView::PositionAtCenter);
    } else {
        model_->follow_current();
    }
    update_buttons();
    return changed;
}

void TapeBrowserDialog::update_label() {
    QString text;
    if (!emu_) {
        text = tr("No tape");
    } else if (emu_->tape().is_loaded()) {
        text = QString::fromStdString(emu_->tape().filename());
    } else if (emu_->tzx_tape().is_loaded()) {
        text = QString::fromStdString(emu_->tzx_tape().filename());
        if (emu_->tzx_tape().blocks_truncated())
            text += "\n" + tr("Only the first %1 blocks are listed").arg(emu_->tzx_tape().block_count());
    } else if (emu_->wav_tape().is_loaded()) {
        text = tr("A WAV tape has no blocks");
    } else {
        text = tr("No tape");
    }
    label_->setText(text);
}

void TapeBrowserDialog::update_buttons() {
    go_button_->setEnabled(model_->rowCount() > 0 && table_->selectionModel()->hasSelection());
}

void TapeBrowserDialog::go_to(int row) {
    // The list may be a tape behind the current one (any path can attach another
    // between two status ticks): a row of another tape must never seek this one.
    if (refresh()) return;
    if (!emu_ || row < 0 || row >= model_->rowCount()) return;
    emu_->tape_select_block(static_cast<size_t>(row));
    refresh();
}

void TapeBrowserDialog::showEvent(QShowEvent* event) {
    QDialog::showEvent(event);
    refresh();
    if (model_->rowCount() > 0)
        table_->scrollTo(model_->index(model_->current(), 0), QAbstractItemView::PositionAtCenter);
}
