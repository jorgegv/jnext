#include "debugger/callstack_panel.h"
#include "debug/debugger.h"
#include "debug/ram_page.h"
#include "debugger/memory_text.h"
#include "debug/symbol_table.h"

#include <QLabel>
#include <QVBoxLayout>
#include <QHeaderView>
#include <QFont>

CallStackPanel::CallStackPanel(const jnext::dbg::Debugger* dbg, QWidget* parent)
    : QWidget(parent)
    , dbg_(dbg)
{
    create_ui();
}

void CallStackPanel::create_ui() {
    QFont mono("Monospace", 10);
    mono.setStyleHint(QFont::Monospace);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);

    table_ = new QTableWidget(0, 7, this);
    table_->setFont(mono);
    // CAP-SRC — "Called from": the caller's source line, looked up on the page
    // the caller ran from, when a source map is loaded.
    table_->setHorizontalHeaderLabels({"#", "Type", "Caller", "Target", "Called from",
                                         "Caller memory", "Target memory"});   // GH #360
    table_->verticalHeader()->setVisible(false);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->horizontalHeader()->setFont(mono);

    table_->setColumnWidth(0, 30);   // depth number
    table_->setColumnWidth(1, 50);   // type
    table_->setColumnWidth(2, 70);   // caller PC
    table_->setColumnWidth(3, 70);   // target PC
    table_->setColumnWidth(4, 130);  // called from
    table_->setColumnWidth(5, 120);  // caller memory (GH #360)
    table_->horizontalHeader()->setStretchLastSection(true);

    // GH #498 - what a rebuilt frame ("CALL*") means; hidden while every frame was tracked.
    note_ = new QLabel(tr("Frames marked * were rebuilt from the stack when call tracking started: "
                          "interrupts are missing, and stale stack data can look like a call."), this);
    note_->setObjectName("callStackNote");
    note_->setWordWrap(true);
    note_->setVisible(false);
    header_ = new QLabel(this);
    header_->setObjectName("callStackCapability");
    header_->setTextFormat(Qt::PlainText);
    header_->setWordWrap(true);
    header_->setVisible(false);
    layout->addWidget(header_);
    layout->addWidget(note_);
    layout->addWidget(table_);

    // GH #435 - the user's choice of a row picks the C frame the Variables tab shows
    connect(table_, &QTableWidget::currentCellChanged, this, [this](int row, int, int, int) {
        if (!programmatic_ && row >= 0) emit call_selected(row);
    });
}

void CallStackPanel::set_capabilities(const jnext::dbggate::CapabilityView& view) {
    const auto miss = jnext::dbggate::first_missing(jnext::dbggate::Surface::CallStackView, view.caps);
    // A target that cannot track calls but can be read (a remote one) gets the frames walked from its stack at each stop (R3.4):
    // the table is shown, the header keeps the capability reason, and the note says the frames are rebuilt at this stop.
    const bool walked = miss.has_value() && view.has(jnext::dbg::Capability::Memory);
    // No SP or PC is known (the Core registers are invalid): the backend walks no frames, and the header says why.
    const bool no_core = !view.valid(jnext::dbg::RegisterValidity::Field::Core);
    if (no_core)    header_->setText(jnext::dbggate::registers_unknown_reason(view));
    else if (miss)  header_->setText(jnext::dbggate::unavailable_text(view, *miss));
    else            header_->clear();
    header_->setVisible(miss.has_value() || no_core);
    const bool core_changed = core_known_ != !no_core;
    core_known_ = !no_core;
    if (core_changed && dbg_) refresh();
    note_->setText(walked ? tr("Frames marked * were rebuilt from the stack at this stop (call stack reconstructed on a remote target): interrupts are missing, and stale stack data "
                               "can look like a call.")
                          : tr("Frames marked * were rebuilt from the stack when call tracking started: "
                               "interrupts are missing, and stale stack data can look like a call."));
}

void CallStackPanel::select_row(int row) {
    programmatic_ = true;
    if (row >= 0 && row < table_->rowCount()) {
        table_->setCurrentCell(row, 0);
        table_->selectRow(row);
    } else {
        table_->clearSelection();
        table_->setCurrentCell(-1, -1);
    }
    programmatic_ = false;
}

void CallStackPanel::set_paused(bool paused) {
    paused_ = paused;
}

void CallStackPanel::refresh() {
    if (!dbg_ || !paused_) return;

    const auto& frames = dbg_->call_stack();   // INS-12
    int count = static_cast<int>(frames.size());

    // setRowCount() can move the current cell: not the user's choice (GH #435)
    struct Guard { bool& f; ~Guard() { f = false; } } guard{programmatic_};
    programmatic_ = true;
    table_->setRowCount(count);
    bool any_rebuilt = false;

    // Display most recent first (top of table = most recent call)
    for (int i = 0; i < count; ++i) {
        int frame_idx = count - 1 - i;  // reverse order
        const auto& f = frames[frame_idx];

        auto set_cell = [&](int col, const QString& text) {
            auto* item = table_->item(i, col);
            if (!item) {
                item = new QTableWidgetItem();
                item->setTextAlignment(Qt::AlignCenter);
                table_->setItem(i, col, item);
            }
            item->setText(text);
        };

        set_cell(0, QString::number(frame_idx));

        const char* type_str = "?";
        switch (f.type) {
            case CallType::CALL: type_str = "CALL"; break;
            case CallType::RST:  type_str = "RST";  break;
            case CallType::INT:  type_str = "INT";  break;
            case CallType::NMI:  type_str = "NMI";  break;
        }
        set_cell(1, f.reconstructed ? QString(type_str) + "*" : QString(type_str));
        if (f.reconstructed) {
            any_rebuilt = true;
            table_->item(i, 1)->setToolTip(tr("rebuilt from the stack"));
        } else if (table_->item(i, 1)->toolTip().size()) {
            table_->item(i, 1)->setToolTip(QString());
        }
        set_cell(2, QString::asprintf("%04X", f.caller_pc));

        // Show symbol name for target if available
        QString target_text = QString::asprintf("%04X", f.target_pc);
        if (symbol_table_) {
            // The memory the target was entered in when recorded; else the
            // one that supplies it now.
            const jnext::dbg::MemSpace space =
                f.target_space != jnext::dbg::MemSpace::cpu() ? f.target_space
                                                              : dbg_->source_page(f.target_pc);
            auto sym = symbol_table_->lookup(space, f.target_pc);
            if (sym)
                target_text = QString::fromStdString(*sym);
        }
        set_cell(3, target_text);

        // GH #360 - the memory each end ran in, as recorded when the frame was
        // pushed (a live page change since does not move it). An unrecorded
        // target shows the prediction, the rule its symbol lookup above uses.
        const jnext::dbg::MemSpace target_space =
            f.target_space != jnext::dbg::MemSpace::cpu() ? f.target_space
                                                          : dbg_->source_page(f.target_pc);

        QString source_text;
        if (const SourceLocation* src =
                f.caller_space == jnext::dbg::MemSpace::cpu()
                    ? nullptr
                    : dbg_->source_map().lookup(f.caller_space, f.caller_pc))
            source_text = QString::fromStdString(src->file) + ":" + QString::number(src->line);
        set_cell(4, source_text);
        set_cell(5, memtext::text(dbg_, style_, f.caller_space, f.caller_pc));
        set_cell(6, memtext::text(dbg_, style_, target_space, f.target_pc));

        table_->setRowHeight(i, 20);
    }
    note_->setVisible(any_rebuilt);
}
