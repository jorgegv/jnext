#include "disasm_panel.h"
#include "qt/palette_tint_qt.h"   // GH #363
#include "debugger/coverage_colors.h"   // GH #388
#include "debugger/source_sync_colors.h"   // GH #347
#include "debugger/breakpoint_model.h"
#include "debugger/operand_menu.h"
#include "debugger/annotation_menu.h"

#include <cstring>
#include <cstdlib>
#include <QPainter>
#include <QToolTip>
#include <QCursor>
#include <QPaintEvent>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QResizeEvent>
#include <QContextMenuEvent>
#include <QMenu>
#include <QAction>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QLabel>
#include <QFontDatabase>
#include <QClipboard>
#include <QGuiApplication>
#include <QKeySequence>

#include "debug/debugger.h"
#include "debug/disasm_hint.h"
#include "debugger/follow_reader.h"
#include "debugger/memory_text.h"
#include "debug/symbol_table.h"
#include "debugger/watch_panel.h"

#include <cstring>
#include <cstdlib>

DisasmPanel::DisasmPanel(const jnext::dbg::Debugger* dbg, QWidget* parent)
    : QWidget(parent)
    , dbg_(dbg)
{
    // Set up monospace font
    mono_font_ = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    mono_font_.setPointSize(10);

    // Top bar with address input and follow-PC checkbox
    auto* top_bar = new QHBoxLayout();
    top_bar->setContentsMargins(2, 2, 2, 2);

    auto* addr_label = new QLabel("Address:");
    addr_input_ = new QLineEdit();
    addr_input_->setPlaceholderText("Address...");
    addr_input_->setFont(mono_font_);
    addr_input_->setMaximumWidth(80);
    addr_input_->setToolTip("Enter an address (e.g. 4000) or a symbol and press Enter");

    goto_pc_btn_ = new QPushButton("Go to PC");
    goto_pc_btn_->setMaximumWidth(80);

    top_bar->addWidget(addr_label);
    top_bar->addWidget(addr_input_);
    top_bar->addWidget(goto_pc_btn_);
    top_bar->addStretch();

    scrollbar_ = new QScrollBar(Qt::Vertical, this);
    scrollbar_->setRange(0, 0xFFFF);
    scrollbar_->setSingleStep(3);  // ~1 instruction
    scrollbar_->setPageStep(48);   // ~one page of instructions

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto* top_widget = new QWidget();
    top_widget->setLayout(top_bar);
    layout->addWidget(top_widget);
    layout->addStretch();

    // Calculate paint offset (top bar height + column headers + spacing)
    paint_y_offset_ = 52;

    setMinimumSize(GUTTER_WIDTH + ADDR_WIDTH + BYTES_WIDTH + 200,
                   10 * LINE_HEIGHT + paint_y_offset_);
    setFocusPolicy(Qt::StrongFocus);

    // Connect address input
    connect(addr_input_, &QLineEdit::returnPressed, this, [this]() {
        navigate_to_address(addr_input_->text());
    });

    // Goto PC button — centers the view around current PC
    connect(goto_pc_btn_, &QPushButton::clicked, this, [this]() {
        if (refuse_registers_()) return;   // no PC is known: nothing to go to
        if (dbg_) record_jump_(dbg_->registers().PC);   // GH #366: the button is a jump the user made
        activate_follow_pc();
    });

    // Scrollbar — navigate address space
    connect(scrollbar_, &QScrollBar::valueChanged, this, [this](int value) {
        if (scrollbar_updating_) return;
        view_addr_ = clamp_view_addr(static_cast<uint16_t>(value));
        disassemble_from(view_addr_, visible_lines());
        update();
    });

    // GH #21 — the clipboard commands are real QActions ON THIS WIDGET, not
    // keys handled in keyPressEvent. Three things follow, and all three are
    // the reason:
    //   * the chord is ONE object, instead of a handler and a menu label that
    //     can drift apart;
    //   * the context menu renders the shortcut next to the entry without
    //     being told what it is;
    //   * the binding is enumerable — `findChildren<QAction*>()` reaches it —
    //     which is what lets host_hotkey_test check that a chord this project
    //     advertises in FEATURES.md is one the product actually binds. A
    //     keyPressEvent branch is invisible to that gate.
    //
    // Ctrl, not Alt. The main window puts host hotkeys on Alt because Ctrl
    // there is the guest's Symbol Shift; the debugger is a SEPARATE top-level
    // window (DebuggerWindow is its own QMainWindow) with no key handler and
    // no event filter feeding Keyboard::set_key(), so nothing typed here can
    // reach the guest and the standard clipboard chords are free.
    //
    // WidgetShortcut: they fire only while this panel has focus. Ctrl+C in
    // the memory or watch panel is not this panel's to take.
    copy_action_ = new QAction(tr("Copy"), this);
    copy_action_->setShortcut(QKeySequence::Copy);
    copy_action_->setShortcutContext(Qt::WidgetShortcut);
    copy_action_->setToolTip(tr("Copy the selected lines as assembly"));
    connect(copy_action_, &QAction::triggered, this, [this]() {
        copy_selection(disasm_text::CopyFormat::AsmOnly);
    });
    addAction(copy_action_);

    copy_addresses_action_ = new QAction(tr("Copy with Addresses"), this);
    copy_addresses_action_->setToolTip(
        tr("Copy the selected lines with their addresses and opcode bytes"));
    connect(copy_addresses_action_, &QAction::triggered, this, [this]() {
        copy_selection(disasm_text::CopyFormat::WithAddresses);
    });
    addAction(copy_addresses_action_);

    select_all_action_ = new QAction(tr("Select All"), this);
    select_all_action_->setShortcut(QKeySequence::SelectAll);
    select_all_action_->setShortcutContext(Qt::WidgetShortcut);
    connect(select_all_action_, &QAction::triggered, this, [this]() {
        select_all_visible();
    });
    addAction(select_all_action_);

}

void DisasmPanel::set_breakpoint_model(BreakpointModel* model)
{
    if (bp_model_) disconnect(bp_model_, nullptr, this, nullptr);
    bp_model_ = model;
    // GH #220 — the gutter is driven by the model, not by whoever mutated it.
    // The Execute kind ONLY: the gutter paints Execute breakpoints (see
    // paintEvent), so re-disassembling on a data breakpoint change would be
    // pure waste. Qt drops the connection when either side is destroyed.
    if (bp_model_)
        connect(bp_model_, &BreakpointModel::changed, this, [this](uint32_t kinds) {
            if (kinds & jnext::dbg::kind_bit(jnext::dbg::EventKind::Execute)) refresh();
        });
}

void DisasmPanel::toggle_breakpoint(uint16_t addr, int line)
{
    BreakpointModel* bps = bp_model_.data();
    if (!bps) return;
    // The click removes the breakpoint the gutter draws, so it asks the same
    // question the gutter does: a logical one, or one tied to the memory that
    // supplied the line when it was drawn (a location of a source breakpoint;
    // the click removes that one location, not its group).
    // Asking only for the logical one added a second breakpoint on top of a
    // drawn dot; asking for the page mapped now did the same after a bank
    // switch while running, when the line is not redrawn.
    // pc_exists(), not pc_live() (GH #225): a suspended breakpoint is still
    // there, and a click on it removes it rather than stacking another.
    const bool shown = line >= 0 && line < static_cast<int>(entries_.size()) &&
                       entries_[line].line.addr == addr;
    const jnext::dbg::MemSpace space = shown ? entries_[line].space
                                     : dbg_  ? dbg_->source_page(addr)
                                             : jnext::dbg::MemSpace::cpu();
    if (bps->pc_exists(addr))
        bps->remove(BreakpointModel::Execute, addr);
    else if (bps->exists(BreakpointModel::Execute, addr, space))
        bps->remove(BreakpointModel::Execute, addr, space);
    else {
        // epic #486 R1.3: adding needs the target to hold execute breakpoints; removing never did
        if (refuse_(jnext::dbggate::Surface::ExecBp)) return;
        bps->add(BreakpointModel::Execute, addr);
    }
    // The model's notification has already run. While PAUSED it
    // re-disassembled, so entries_ was rebuilt underneath us; hence the
    // bounds check. While RUNNING refresh() is a no-op by design, and this
    // patch plus update() is what still shows the dot the instant it is
    // clicked.
    if (line < static_cast<int>(entries_.size())) {
        entries_[line].has_breakpoint  = bps->pc_marked(addr, space);
        entries_[line].breakpoint_live = bps->pc_marked_live(addr, space);
    }
    update();
}

bool DisasmPanel::refuse_(jnext::dbggate::Surface s)
{
    const auto missing = jnext::dbggate::first_missing(s, caps_.caps);
    if (!missing) return false;
    const QString tip = jnext::dbggate::unavailable_tooltip(caps_, *missing);
    last_refusal_ = tip;   // not setToolTip(): that would stay on the whole panel for good
    QToolTip::showText(QCursor::pos(), tip, this);
    return true;
}

bool DisasmPanel::refuse_registers_()
{
    if (registers_known_()) return false;
    const QString tip = jnext::dbggate::registers_unknown_tooltip(caps_);
    last_refusal_ = tip;
    QToolTip::showText(QCursor::pos(), tip, this);
    return true;
}

bool DisasmPanel::follow_needs_registers_(int line) const
{
    if (registers_known_() || !dbg_ || line < 0 || line >= static_cast<int>(entries_.size())) return false;
    const uint16_t at = entries_[line].line.addr;
    return disasm_hint::follow_needs_registers(at, dbg_->memory_reader(), follow_data_reader(dbg_, at));
}

bool DisasmPanel::would_remove_(uint16_t addr, int line) const
{
    const BreakpointModel* bps = bp_model_.data();
    if (!bps) return false;
    const bool shown = line >= 0 && line < static_cast<int>(entries_.size()) &&
                       entries_[line].line.addr == addr;
    const jnext::dbg::MemSpace space = shown ? entries_[line].space
                                     : dbg_  ? dbg_->source_page(addr)
                                             : jnext::dbg::MemSpace::cpu();
    return bps->pc_exists(addr) || bps->exists(BreakpointModel::Execute, addr, space);
}

void DisasmPanel::navigate_to_address(const QString& text)
{
    // An address (`4000`, `$4000`, `0x4000`) or a symbol, as every other
    // address field takes it (SymbolTable::resolve, OD-12).
    const auto resolved = dbg_ ? dbg_->symbols().resolve(text.toStdString())
                               : SymbolTable().resolve(text.toStdString());
    if (!resolved) return;
    record_jump_(*resolved);   // GH #366
    center_on(*resolved);   // the address box only moves the view; the selection stays
}

void DisasmPanel::show_address(uint16_t addr)
{
    record_jump_(addr);   // GH #366: a jump from another panel (Source, Symbols, a register)
    place_(addr);
}

DisasmPanel::Loc DisasmPanel::here_() const
{
    Loc l;
    l.top = view_addr_;
    if (selected_line_ >= 0 && selected_line_ < static_cast<int>(entries_.size()))
        l.caret = entries_[selected_line_].line.addr;
    return l;
}

void DisasmPanel::record_jump_(uint16_t target)
{
    const Loc h = here_();
    if (h.caret && *h.caret == target) return;   // already there
    history_.record(h);
    emit history_changed();
}

void DisasmPanel::restore_(const Loc& loc)
{
    view_addr_ = clamp_view_addr(loc.top);
    disassemble_from(view_addr_, visible_lines());
    selected_line_ = -1;
    if (loc.caret) {
        for (int i = 0; i < static_cast<int>(entries_.size()); ++i)
            if (entries_[i].line.addr == *loc.caret) { selected_line_ = i; break; }
        set_selection(*loc.caret, /*extend=*/false);
    } else {
        clear_selection();
    }
    update();
}

bool DisasmPanel::go_back()
{
    const auto to = history_.back(here_());
    if (!to) return false;
    restore_(*to);
    emit history_changed();
    return true;
}

bool DisasmPanel::go_forward()
{
    const auto to = history_.forward(here_());
    if (!to) return false;
    restore_(*to);
    emit history_changed();
    return true;
}

disasm_hint::Follow DisasmPanel::follow_of_line(int line) const
{
    if (!dbg_ || !paused_ || line < 0 || line >= static_cast<int>(entries_.size())) return {};
    if (follow_needs_registers_(line)) return {};   // the target would come from the zeros registers() returns
    const uint16_t at = entries_[line].line.addr;
    const Z80Registers r = dbg_->registers();
    const DisasmReadFn code = dbg_->memory_reader();
    const DisasmReadFn data = follow_data_reader(dbg_, at);
    return disasm_hint::follow_target(r, at, code, data);
}

void DisasmPanel::follow()
{
    int line = selected_line_;
    if (line < 0 || line >= static_cast<int>(entries_.size())) {
        line = -1;
        for (int i = 0; i < static_cast<int>(entries_.size()); ++i)
            if (entries_[i].is_current_pc) { line = i; break; }   // no caret: the PC line
    }
    follow_line(line);
}

void DisasmPanel::follow_line(int line)
{
    if (follow_needs_registers_(line)) { refuse_registers_(); return; }
    const disasm_hint::Follow f = follow_of_line(line);
    if (f.kind == disasm_hint::Follow::Kind::Code) show_address(f.addr);
    else if (f.kind == disasm_hint::Follow::Kind::Data) emit show_in_memory_requested(f.addr);
}

void DisasmPanel::place_(uint16_t addr)
{
    center_on(addr);
    // GH #423 - the line is the caret and the selection, so it is also the target of
    // Run to Cursor and of a copy.
    for (int i = 0; i < static_cast<int>(entries_.size()); ++i)
        if (entries_[i].line.addr == addr) { selected_line_ = i; break; }
    set_selection(addr, /*extend=*/false);
}

void DisasmPanel::center_on(uint16_t addr)
{
    if (!dbg_) return;

    // Center the target address in the view
    int half = visible_lines() / 2;
    int bytes_back = half * 3; // heuristic: avg Z80 instruction ~3 bytes
    uint16_t start = (addr >= bytes_back) ? (addr - bytes_back) : 0;

    const DisasmReadFn read_fn = dbg_->memory_reader();   // INS-11: a peek

    int extra_lines = visible_lines() + half + 10;
    std::vector<uint16_t> addrs;
    addrs.reserve(extra_lines);
    uint16_t cur = start;
    for (int i = 0; i < extra_lines; ++i) {
        addrs.push_back(cur);
        int len = instruction_length(cur, read_fn);
        cur = static_cast<uint16_t>(cur + len);
    }

    int target_idx = -1;
    for (int i = 0; i < static_cast<int>(addrs.size()); ++i) {
        if (addrs[i] == addr) { target_idx = i; break; }
    }

    if (target_idx >= 0) {
        int start_idx = target_idx - half;
        if (start_idx < 0) start_idx = 0;
        view_addr_ = addrs[start_idx];
    } else {
        view_addr_ = addr;
    }

    disassemble_from(view_addr_, visible_lines());
    update();
}

void DisasmPanel::disassemble_from(uint16_t addr, int count)
{
    entries_.clear();
    entries_.reserve(count);

    // Memory read function: the backend's peek (INS-11), so disassembling
    // moves nothing — not the +3 floating-bus latch Mmu::read() would.
    const DisasmReadFn read_fn = dbg_->memory_reader();   // INS-11: a peek

    // No PC is known while the Core registers are invalid (registers() then returns zeros): no line is the current
    // one and no transfer hint is drawn; the memory is still listed.
    const bool pc_known = caps_.valid(jnext::dbg::RegisterValidity::Field::Core);
    uint16_t current_pc = dbg_->registers().PC;
    const BreakpointModel* bps = bp_model_.data();
    const auto sinfo = dbg_->mmu_slots();   // GH #360: the Mem column of the non-PC lines

    // GH #542 - where the PC instruction sends the PC; the operand route at the PC is the one
    // follow_data_reader() names. Computed even if the PC line is out of view: the destination
    // line is marked either way.
    const disasm_hint::Transfer xfer = pc_known
        ? disasm_hint::pc_transfer(dbg_->registers(), read_fn, follow_data_reader(dbg_, current_pc))
        : disasm_hint::Transfer{};

    uint16_t cur = addr;
    for (int i = 0; i < count; ++i) {
        DisasmEntry entry;
        entry.line = disasm_one(cur, read_fn);
        entry.is_destination = xfer.taken && xfer.dir != disasm_hint::Transfer::Dir::Here && cur == xfer.target;
        entry.is_current_pc = pc_known && (cur == current_pc);
        // GH #225 — two questions, not one: does a breakpoint EXIST here,
        // and can it fire? paintEvent draws a filled dot for the second and a
        // hollow ring for a breakpoint that is only the first.
        // CAP-SRC — a breakpoint set on a source line of banked code is
        // qualified with its fetch source: drawn only while that memory
        // supplies the opcode here.
        const jnext::dbg::MemSpace space = dbg_ ? dbg_->source_page(cur) : jnext::dbg::MemSpace::cpu();
        entry.has_breakpoint  = bps && bps->pc_marked(cur, space);
        entry.breakpoint_live = bps && bps->pc_marked_live(cur, space);
        entry.space           = space;
        entry.mem             = entry.is_current_pc ? space : memtext::now_of(sinfo, cur);
        if (entry.is_current_pc) {
            // GH #367 - the instruction as it will run from this state: its bytes as the CPU will
            // fetch them (memory_reader) and its operand as its own data cycles will see the map
            // (operand_reader: at a DivMMC/Multiface entry point the M1 has already switched the
            // overlay, which peek(Cpu) does not show). Neither disturbs the machine, neither is a
            // port read.
            entry.hint = disasm_hint::format_hint(
                disasm_hint::pc_hint(dbg_->registers(), read_fn, dbg_->operand_reader()), namer());
            entry.xfer = xfer;
        }
        entries_.push_back(entry);

        cur = static_cast<uint16_t>(cur + entry.line.byte_count);
        // Handle wrap-around at 0xFFFF
        if (cur < addr && i > 0 && entry.line.byte_count > 0) {
            // We've wrapped around the address space; stop
            break;
        }
    }

    // Sync scrollbar
    if (scrollbar_) {
        scrollbar_updating_ = true;
        scrollbar_->setValue(addr);
        scrollbar_updating_ = false;
    }
}

void DisasmPanel::set_paused(bool paused) {
    if (paused_ == paused) return;
    paused_ = paused;
    update(); // trigger repaint to show/hide gray overlay
}

uint16_t DisasmPanel::clamp_view_addr(uint16_t addr) const
{
    // Prevent view_addr_ from going so far that the view extends past 0xFFFF.
    // Last visible line should reach ~0xFFFF. Longest Z80 instruction is 4 bytes,
    // so use 1 byte per line (minimum) to compute the tightest bound.
    int max_addr = 0x10000 - visible_lines();
    if (max_addr < 0) max_addr = 0;
    if (addr > static_cast<uint16_t>(max_addr))
        return static_cast<uint16_t>(max_addr);
    return addr;
}

void DisasmPanel::refresh()
{
    if (!paused_) return; // don't update while running freely

    disassemble_from(view_addr_, visible_lines());
    update();
}

void DisasmPanel::activate_follow_pc()
{
    if (!dbg_) return;
    uint16_t pc = dbg_->registers().PC;

    // Center PC in the middle of the visible area
    int half = visible_lines() / 2;
    int bytes_back = half * 3; // heuristic: avg Z80 instruction ~3 bytes
    uint16_t start = (pc >= bytes_back) ? (pc - bytes_back) : 0;

    const DisasmReadFn read_fn = dbg_->memory_reader();   // INS-11: a peek

    int extra_lines = visible_lines() + half + 10;
    std::vector<uint16_t> addrs;
    addrs.reserve(extra_lines);
    uint16_t cur = start;
    for (int i = 0; i < extra_lines; ++i) {
        addrs.push_back(cur);
        int len = instruction_length(cur, read_fn);
        cur = static_cast<uint16_t>(cur + len);
    }

    // Find PC in the address list
    int pc_idx = -1;
    for (int i = 0; i < static_cast<int>(addrs.size()); ++i) {
        if (addrs[i] == pc) { pc_idx = i; break; }
    }

    if (pc_idx >= 0) {
        int start_idx = pc_idx - half;
        if (start_idx < 0) start_idx = 0;
        view_addr_ = addrs[start_idx];
    } else {
        view_addr_ = pc;
    }

    disassemble_from(view_addr_, visible_lines());
    update();
}

uint16_t DisasmPanel::selected_address() const
{
    if (selected_line_ >= 0 && selected_line_ < static_cast<int>(entries_.size())) {
        return entries_[selected_line_].line.addr;
    }
    // Fallback: return current PC
    return dbg_->registers().PC;
}

void DisasmPanel::run_to_selected()
{
    // GH #1. Deliberately routed through the SIGNAL rather than calling
    // DebugState::run_to() here: DebuggerManager's handler carries the Task 60e
    // corruption gate and the four set_paused(false) calls, and a second
    // implementation of that would drift.
    if (refuse_(jnext::dbggate::Surface::RunToCursor)) return;
    emit run_to_requested(selected_address());
}

int DisasmPanel::line_at_y(int y) const
{
    int adjusted = y - paint_y_offset_;
    if (adjusted < 0) return -1;
    int line = adjusted / LINE_HEIGHT;
    if (line < 0 || line >= static_cast<int>(entries_.size())) return -1;
    return line;
}

int DisasmPanel::line_at_y_clamped(int y) const
{
    if (entries_.empty()) return -1;
    const int adjusted = y - paint_y_offset_;
    if (adjusted < 0) return 0;                       // dragged off the top
    const int line = adjusted / LINE_HEIGHT;
    const int last = static_cast<int>(entries_.size()) - 1;
    return (line > last) ? last : line;               // dragged off the bottom
}

// ---------------------------------------------------------------------------
// GH #21 — selection and copy
// ---------------------------------------------------------------------------

// GH #347 - the selection as the Source tab sees it. Called from the user's paths only
// (a click, a drag, a key, Select All, the menu's collapse); show_address() is the Source
// tab's own request and goes through set_selection() directly, so it never echoes back.
void DisasmPanel::notify_selection_()
{
    uint16_t lo = 0, hi = 0;
    if (!selection_range(lo, hi)) return;
    const std::array<uint16_t, 3> now{lo, hi, sel_cursor_};
    if (notified_ && *notified_ == now) return;
    notified_ = now;
    notifying_ = true;   // the Source tab's echo (set_source_lines) arrives inside the emit
    emit selection_changed(lo, hi, sel_cursor_);
    notifying_ = false;
}

bool DisasmPanel::linked_at_(jnext::dbg::MemSpace space, uint16_t addr) const
{
    if (!dbg_ || link_file_.empty()) return false;
    for (const SourceLocation* l : dbg_->source_map().lookup_all(space, addr))
        if (l->file == link_file_ && l->line >= link_first_ && l->line <= link_last_) return true;
    return false;
}

bool DisasmPanel::source_linked(uint16_t addr) const
{
    return dbg_ && linked_at_(dbg_->source_page(addr), addr);
}

void DisasmPanel::set_source_lines(const std::string& file, int first, int last, bool reveal)
{
    link_file_ = file;
    link_first_ = first;
    link_last_ = last;
    // The Source tab moved on its own (a stop, the user's click there): the next click on the same
    // lines is a change again. Its echo of our own notification is not such a move.
    if (!notifying_) notified_.reset();
    if (dbg_ && reveal && !file.empty()) {
        bool in_view = false;
        for (const DisasmEntry& e : entries_)
            if (linked_at_(e.space, e.line.addr)) { in_view = true; break; }
        if (!in_view) {
            // The first place of the first line that has one mapped now.
            for (int line = first; line <= last && line <= first + 500; ++line) {
                const SourceResolution res = dbg_->source_map().resolve(file + ":" + std::to_string(line));
                for (const SourceAddress& s : res.starts)
                    if (dbg_->source_page(s.address) == s.space) { center_on(s.address); return; }
            }
        }
    }
    update();
}

void DisasmPanel::set_selection(uint16_t addr, bool extend)
{
    if (!extend || !has_selection_) sel_anchor_ = addr;
    sel_cursor_    = addr;
    has_selection_ = true;
    update();
}

void DisasmPanel::clear_selection()
{
    if (!has_selection_) return;
    has_selection_ = false;
    update();
}

bool DisasmPanel::selection_range(uint16_t& low, uint16_t& high) const
{
    if (!has_selection_) return false;
    low  = std::min(sel_anchor_, sel_cursor_);
    high = std::max(sel_anchor_, sel_cursor_);
    return true;
}

bool DisasmPanel::line_selected(uint16_t addr) const
{
    uint16_t low = 0, high = 0;
    if (!selection_range(low, high)) return false;
    return addr >= low && addr <= high;
}

void DisasmPanel::select_all_visible()
{
    if (entries_.empty()) { clear_selection(); return; }
    sel_anchor_    = entries_.front().line.addr;
    sel_cursor_    = entries_.back().line.addr;
    has_selection_ = true;
    // The caret moves with the cursor, exactly as it does for a drag or a
    // Shift-arrow. Leaving it behind would make selected_address() report a
    // line that is no longer where the selection ends — a desync with no
    // symptom today, because nothing in the product calls that method, and a
    // trap for whoever wires it to something.
    selected_line_ = static_cast<int>(entries_.size()) - 1;
    update();
    notify_selection_();
}

// The one naming rule: a label names an address in the memory that supplies it.
disasm_text::SymbolNamer DisasmPanel::namer(bool assembler_names) const
{
    return disasm_text::symbol_namer(symbol_table_, [this](uint16_t a) {
        return dbg_ ? dbg_->source_page(a) : jnext::dbg::MemSpace::cpu();
    }, assembler_names);
}

QString DisasmPanel::selection_text(disasm_text::CopyFormat fmt) const
{
    uint16_t low = 0, high = 0;
    if (!selection_range(low, high)) return QString();

    // Live memory, not the painted lines — see the header comment. This is
    // also why a selection made before the view scrolled away still copies in
    // full: nothing about the copy depends on what is currently on screen.
    const DisasmReadFn read_fn = dbg_->memory_reader();   // INS-11: a peek

    const auto lines = disasm_text::collect_range(low, high, read_fn, namer(true));   // assembler names: the copy assembles (design 10.6)
    return QString::fromStdString(disasm_text::format_lines(lines, fmt));
}

void DisasmPanel::copy_selection(disasm_text::CopyFormat fmt)
{
    const QString text = selection_text(fmt);
    // Nothing selected: leave whatever is on the clipboard alone. A copy that
    // silently wipes the clipboard is worse than a copy that does nothing.
    if (text.isEmpty()) return;
    if (QClipboard* clip = QGuiApplication::clipboard()) clip->setText(text);
}

void DisasmPanel::paintEvent(QPaintEvent* /*event*/)
{
    QPainter painter(this);
    painter.setFont(mono_font_);

    int w = width();

    // Fill background
    painter.fillRect(0, paint_y_offset_, w, visible_lines() * LINE_HEIGHT,
                     palette_tint::surface(palette(), QColor(255, 255, 255)));

    // Draw column headers just above the disasm lines
    QFont header_font = mono_font_;
    header_font.setBold(true);
    header_font.setPointSize(8);
    QFontMetrics hfm(header_font);
    painter.setFont(header_font);
    painter.setPen(palette_tint::ink(palette(), QColor(80, 80, 80)));
    int header_y = paint_y_offset_ - 4;
    // GH #448: Mem, Addr, BP column, [Label], mnemonic, bytes, [; comment].
    const int bp_x = breakpoint_x();
    painter.drawText(LEFT_MARGIN, header_y, mem_header());   // GH #360
    painter.drawText(LEFT_MARGIN + MEM_WIDTH, header_y, "Addr");
    painter.drawText(bp_x + 2, header_y, "BP");
    const bool label_col = label_column_shown();   // GH #387
    if (label_col)
        painter.drawText(bp_x + GUTTER_WIDTH + 4, header_y, "Label");
    painter.setFont(mono_font_);

    // Draw gutter separator
    painter.setPen(palette_tint::surface(palette(), QColor(200, 200, 200)));
    painter.drawLine(bp_x + GUTTER_WIDTH, paint_y_offset_,
                     bp_x + GUTTER_WIDTH, paint_y_offset_ + visible_lines() * LINE_HEIGHT);

    QFontMetrics fm(mono_font_);
    const bool cov_on = dbg_ && dbg_->mem_coverage_enabled();   // GH #388

    for (int i = 0; i < static_cast<int>(entries_.size()); ++i) {
        const auto& entry = entries_[i];
        int y = paint_y_offset_ + i * LINE_HEIGHT;
        int text_y = y + fm.ascent() + (LINE_HEIGHT - fm.height()) / 2;

        // GH #347 - the Source tab's lines: drawn first, so the PC row keeps its yellow and the
        // selection and the coverage bar show over it.
        if (linked_at_(entry.space, entry.line.addr)) {
            fill_row(painter, y, w, source_sync_colors::linked(palette()));
        }
        // Row background highlights
        if (entry.is_current_pc) {
            fill_row(painter, y, w,
                     palette_tint::surface(palette(), QColor(255, 255, 204))); // light yellow
        }
        // GH #21 — the selection, as a range of addresses. Two things the
        // fill must not destroy: it skips the BP column (fill_row), so the breakpoint
        // dot stays fully opaque, and it is semi-transparent, so the PC row's
        // yellow tint still shows through under it and its bold black text
        // stays readable. Same colour and alpha the single selected line has
        // always used — this is the same highlight, over more lines.
        if (line_selected(entry.line.addr)) {
            fill_row(painter, y, w,
                     palette_tint::surface(palette(), QColor(204, 221, 255, 128))); // semi-transparent light blue
        }

        // GH #388 - memory coverage: a bar in the margin between the BP column's
        // separator and the label/mnemonic text on a line whose first opcode byte ran
        // (X), looked up the way an M1 at that address would fetch it NOW
        // (mem_coverage_fetch), so the DivMMC at RST 8 shows the DivMMC ROM's
        // mark. After the PC and selection fills so it stays visible on them;
        // nothing is drawn while coverage is off. X only: the R and W of a
        // line's bytes are its operands and self-modification, which the Memory
        // panel shows per byte.
        if (cov_on && (dbg_->mem_coverage_fetch(entry.line.addr) & jnext::dbg::COVERAGE_EXEC)) {
            painter.fillRect(bp_x + GUTTER_WIDTH + 1, y + 1, 3, LINE_HEIGHT - 2,
                             coverage_colors::exec(palette()));
        }

        // Breakpoint indicator in the gutter.
        //
        // GH #225 — a SUSPENDED breakpoint (individually disabled, or any
        // breakpoint while the master switch is off) is drawn as a HOLLOW RING
        // in the same place, at the same size, in the same red.
        //
        // Not hidden, and that is the decision the issue asks for. Hiding it
        // makes the breakpoint invisible exactly where the user set it: the
        // gutter click that would bring it back has nothing to aim at, the
        // list and the gutter disagree about what exists, and the obvious
        // reading is "it was deleted" — which is the one thing disabling
        // must not look like. An outline keeps the address marked and reads
        // as clearly different from an armed one.
        //
        // Measured rather than asserted (GH #225 review): at the gutter's real
        // size the marker is about 8x8 px, where disc-versus-ring is legible
        // but not generous. If it ever has to be plainer, the honest lever is
        // a SECOND visual channel — a paler red for suspended — not a bigger
        // ring: the gutter is 20 px wide and the dot already fills it.
        if (entry.has_breakpoint) {
            const int cx = bp_x + GUTTER_WIDTH / 2;
            const int cy = y + LINE_HEIGHT / 2;
            paint_breakpoint_glyph(painter, QPoint(cx, cy), entry.breakpoint_live, false);
        }

        // GH #448 - x order is Mem, Addr, BP, [Label], mnemonic, bytes, comment, but the draw-call
        // order stays address, Mem, bytes, label, mnemonic, comment (what the layout rows locate
        // their line by); the mnemonic string comes first because the bytes' x depends on it.
        const QString mnemonic_str = QString::fromStdString(
            disasm_text::apply_symbols(entry.line.mnemonic, namer()));
        const int bx = bytes_x(i);
        int mx = mnemonic_x();

        // Address column
        painter.setPen(palette_tint::ink(palette(), QColor(100, 100, 100)));
        QString addr_str = QString::asprintf("$%04X", entry.line.addr);
        painter.drawText(LEFT_MARGIN + MEM_WIDTH, text_y, addr_str);

        // GH #360 - the memory column: which memory the line's bytes came from.
        painter.setPen(palette_tint::ink(palette(), QColor(0x80, 0x40, 0x80)));
        painter.drawText(LEFT_MARGIN, text_y, memtext::text(dbg_, style_, entry.mem, entry.line.addr));

        // Hex bytes column
        painter.setPen(palette_tint::ink(palette(), QColor(150, 150, 150)));
        QString bytes_str;
        for (int b = 0; b < entry.line.byte_count && b < 4; ++b) {   // bytes[] holds 4
            if (b > 0) bytes_str += ' ';
            bytes_str += QString::asprintf("%02X", entry.line.bytes[b]);
        }
        painter.drawText(bx, text_y, bytes_str);

        // GH #387 - the Label column: the name of this line's own address in its own memory.
        if (label_col) {
            painter.setPen(palette_tint::ink(palette(), QColor(0x20, 0x70, 0x20)));
            painter.drawText(bp_x + GUTTER_WIDTH + 4, text_y, line_label(i));
        }

        // Mnemonic column — with optional symbol resolution
        if (entry.is_current_pc) {
            QFont bold = mono_font_;
            bold.setBold(true);
            painter.setFont(bold);
        }
        painter.setPen(palette_tint::ink(palette(), QColor(0, 0, 0)));

        // Symbol substitution lives in disasm_text::apply_symbols(), which is
        // also what the clipboard path calls — GH #21 requires the copied text
        // to carry the symbolic form, and one shared rule is what guarantees
        // the two can never drift apart.
        painter.drawText(mx, text_y, mnemonic_str);

        // GH #367 - the PC line's hint, at the comment's column in its own ink (measured with the
        // font active on this line: the PC line is bold); the user's comment moves right of it.
        int comment_x = bx + BYTES_WIDTH;
        const int space_w = painter.fontMetrics().horizontalAdvance(QLatin1Char(' '));
        const QString hint = line_hint(i);
        if (!hint.isEmpty()) {
            painter.setPen(palette_tint::ink(palette(), hint_color()));
            painter.drawText(comment_x, text_y, hint);
            comment_x += painter.fontMetrics().horizontalAdvance(hint) + space_w * 2;
        }
        // GH #542 - the transfer (PC line) and the destination marker, positioned here but drawn
        // after the comment so the existing items keep their call order.
        const QString xfer = line_transfer(i);
        const QString dest = line_destination(i);
        const int xfer_x = comment_x;
        if (!xfer.isEmpty()) comment_x += painter.fontMetrics().horizontalAdvance(xfer) + space_w * 2;
        const int dest_x = bx + BYTES_WIDTH;
        if (!dest.isEmpty()) comment_x = dest_x + painter.fontMetrics().horizontalAdvance(dest) + space_w * 2;

        // GH #387 - the user's comment after the bytes column, in muted ink.
        const QString comment = line_comment(i);
        if (!comment.isEmpty()) {
            painter.setPen(palette_tint::ink(palette(), QColor(0x60, 0x80, 0x60)));
            painter.drawText(comment_x, text_y, comment);
        }
        painter.setPen(palette_tint::ink(palette(), hint_color()));
        if (!xfer.isEmpty()) painter.drawText(xfer_x, text_y, xfer);
        if (!dest.isEmpty()) painter.drawText(dest_x, text_y, dest);

        if (entry.is_current_pc) {
            painter.setFont(mono_font_);
        }
    }

    // Gray overlay when running (not paused)
    if (!paused_) {
        painter.fillRect(0, paint_y_offset_, w, visible_lines() * LINE_HEIGHT,
                         palette_tint::surface(palette(), QColor(192, 192, 192, 80))); // light semi-transparent gray
    }
}

void DisasmPanel::mousePressEvent(QMouseEvent* event)
{
    // Qt5/Qt6 (GH #108 Phase A): QMouseEvent::position() is Qt6 QSinglePointEvent
    // API; Qt 5.15 spells the same widget-local QPointF localPos().
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const QPointF evpos = event->position();
#else
    const QPointF evpos = event->localPos();
#endif
    int line = line_at_y(static_cast<int>(evpos.y()));
    if (line < 0) return;

    const int click_x = static_cast<int>(evpos.x());
    if (click_x >= breakpoint_x() && click_x < breakpoint_x() + GUTTER_WIDTH) {
        // Toggle breakpoint
        // GH #225: the gutter click toggles whether a breakpoint IS THERE,
        // which is what it has always done; enabling and disabling is the
        // Breakpoints panel's checkbox.
        toggle_breakpoint(entries_[line].line.addr, line);
    } else {
        // Select line. GH #21: a plain click is also a one-line SELECTION —
        // anchor and cursor on the same address — so Ctrl+C right after a
        // click copies that line, and a drag from here extends it.
        selected_line_ = line;
        set_selection(entries_[line].line.addr,
                      (event->modifiers() & Qt::ShiftModifier) != 0);
        dragging_ = true;
        update();
        notify_selection_();
    }
}

void DisasmPanel::mouseMoveEvent(QMouseEvent* event)
{
    if (!dragging_) { QWidget::mouseMoveEvent(event); return; }
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const QPointF evpos = event->position();
#else
    const QPointF evpos = event->localPos();
#endif
    // Clamped, not line_at_y(): dragging past the top or bottom edge should
    // keep extending to that end, not stop dead. There is deliberately no
    // auto-scroll — this panel scrolls by re-disassembling from a heuristic
    // address, which would move the lines under the pointer mid-drag.
    const int line = line_at_y_clamped(static_cast<int>(evpos.y()));
    if (line < 0) return;
    selected_line_ = line;
    set_selection(entries_[line].line.addr, /*extend=*/true);
    notify_selection_();
}

void DisasmPanel::mouseReleaseEvent(QMouseEvent* event)
{
    dragging_ = false;
    QWidget::mouseReleaseEvent(event);
}

void DisasmPanel::wheelEvent(QWheelEvent* event)
{
    int delta = event->angleDelta().y();
    int lines_to_scroll = (delta > 0) ? -3 : 3;

    if (lines_to_scroll > 0) {
        // Scroll down: advance view_addr_ by skipping some instructions
        const DisasmReadFn read_fn = dbg_->memory_reader();   // INS-11: a peek
        uint16_t addr = view_addr_;
        for (int i = 0; i < lines_to_scroll; ++i) {
            int len = instruction_length(addr, read_fn);
            uint16_t next = static_cast<uint16_t>(addr + len);
            if (next < addr) break; // wrap guard
            addr = next;
        }
        view_addr_ = clamp_view_addr(addr);
    } else {
        // Scroll up: heuristic - go back ~3 bytes per line (average Z80 instruction)
        int bytes_back = (-lines_to_scroll) * 3;
        if (view_addr_ >= bytes_back) {
            view_addr_ -= bytes_back;
        } else {
            view_addr_ = 0;
        }
        // Re-disassemble from the estimated address to try to align
        // This is inherently imprecise for variable-length ISAs
    }

    disassemble_from(view_addr_, visible_lines());
    update();
    event->accept();
}

void DisasmPanel::keyPressEvent(QKeyEvent* event)
{
    // Ctrl+C and Ctrl+A are deliberately NOT handled here — they are
    // shortcuts on copy_action_ / select_all_action_, created in the
    // constructor. Qt's shortcut map consumes them before a key event is
    // delivered, so a branch here would be a second, silent implementation of
    // the same binding.
    //
    // Whether this key moved the selected line, and whether it should extend
    // the selection rather than collapse it. See the sync after the switch.
    bool       nav    = false;
    const bool extend = (event->modifiers() & Qt::ShiftModifier) != 0;

    switch (event->key()) {
    case Qt::Key_Up:
        nav = true;
        if (selected_line_ > 0) {
            --selected_line_;
            update();
        } else {
            // Scroll up by one line
            if (view_addr_ >= 3) {
                view_addr_ -= 3;
            } else {
                view_addr_ = 0;
            }
            disassemble_from(view_addr_, visible_lines());
            selected_line_ = 0;
            update();
        }
        event->accept();
        break;

    case Qt::Key_Down:
        nav = true;
        if (selected_line_ < static_cast<int>(entries_.size()) - 1) {
            ++selected_line_;
            update();
        } else if (!entries_.empty()) {
            // Scroll down by one line
            const DisasmReadFn read_fn = dbg_->memory_reader();   // INS-11: a peek
            int len = instruction_length(view_addr_, read_fn);
            view_addr_ = clamp_view_addr(static_cast<uint16_t>(view_addr_ + len));
            disassemble_from(view_addr_, visible_lines());
            selected_line_ = static_cast<int>(entries_.size()) - 1;
            update();
        }
        event->accept();
        break;

    case Qt::Key_Return:
    case Qt::Key_Enter:
        if (selected_line_ >= 0 && selected_line_ < static_cast<int>(entries_.size())) {
            if (refuse_(jnext::dbggate::Surface::RunToCursor)) { event->accept(); break; }
            emit run_to_requested(entries_[selected_line_].line.addr);
        }
        event->accept();
        break;

    case Qt::Key_PageDown: {
        nav = true;
        const DisasmReadFn read_fn = dbg_->memory_reader();   // INS-11: a peek
        uint16_t addr = view_addr_;
        for (int i = 0; i < visible_lines(); ++i) {
            int len = instruction_length(addr, read_fn);
            uint16_t next = static_cast<uint16_t>(addr + len);
            if (next < addr) break;
            addr = next;
        }
        view_addr_ = clamp_view_addr(addr);
        disassemble_from(view_addr_, visible_lines());
        selected_line_ = 0;
        update();
        event->accept();
        break;
    }

    case Qt::Key_PageUp: {
        nav = true;
        int bytes_back = visible_lines() * 3; // heuristic
        if (view_addr_ >= bytes_back) {
            view_addr_ -= bytes_back;
        } else {
            view_addr_ = 0;
        }
        disassemble_from(view_addr_, visible_lines());
        selected_line_ = 0;
        update();
        event->accept();
        break;
    }

    case Qt::Key_Home:
        nav = true;
        view_addr_ = 0;
        disassemble_from(view_addr_, visible_lines());
        selected_line_ = 0;
        update();
        event->accept();
        break;

    case Qt::Key_End:
        nav = true;
        view_addr_ = 0xFF00; // near end of address space
        disassemble_from(view_addr_, visible_lines());
        selected_line_ = 0;
        update();
        event->accept();
        break;

    default:
        QWidget::keyPressEvent(event);
        break;
    }

    // GH #21 — keep the selection on the line the keyboard moved to. This is
    // forced, not decorative: the blue highlight is painted from the
    // SELECTION now, so without this the arrow keys would move
    // selected_line_ and leave the highlight behind. Shift extends, exactly
    // as Shift-click does.
    if (nav && selected_line_ >= 0 &&
        selected_line_ < static_cast<int>(entries_.size()))
    {
        set_selection(entries_[selected_line_].line.addr, extend);
        notify_selection_();
    }
}

void DisasmPanel::contextMenuEvent(QContextMenuEvent* event)
{
    int line = line_at_y(event->y());
    if (line < 0 || line >= static_cast<int>(entries_.size())) return;

    selected_line_ = line;

    // GH #21 — right-clicking INSIDE the selection keeps it (that is how you
    // copy a range you just dragged out); right-clicking outside it collapses
    // the selection onto that one line, which is what every list widget does.
    const uint16_t clicked_addr = entries_[line].line.addr;
    if (!line_selected(clicked_addr))
        set_selection(clicked_addr, /*extend=*/false);

    update();
    notify_selection_();

    uint16_t addr = entries_[line].line.addr;

    QMenu menu(this);

    // Copy first: it is the entry a reader of this panel reaches for most, and
    // both forms are offered because they answer different questions — one
    // pastes into a source file, the other into a bug report. These are the
    // SAME QAction objects that carry the Ctrl+C / Ctrl+A bindings, not menu
    // twins of them, so the menu and the keyboard cannot disagree.
    menu.addAction(copy_action_);
    menu.addAction(copy_addresses_action_);
    menu.addAction(select_all_action_);

    menu.addSeparator();

    auto* toggle_bp = menu.addAction("Toggle Breakpoint");
    connect(toggle_bp, &QAction::triggered, this, [this, addr, line]() {
        toggle_breakpoint(addr, line);   // same as the gutter click
    });
    menu.setToolTipsVisible(true);
    // epic #486 R1.3: greyed when it would add a breakpoint the target cannot hold (removing is allowed)
    if (const auto m = jnext::dbggate::first_missing(jnext::dbggate::Surface::ExecBp, caps_.caps);
        m && !would_remove_(addr, line)) {
        toggle_bp->setEnabled(false);
        toggle_bp->setToolTip(jnext::dbggate::unavailable_tooltip(caps_, *m));
    }

    auto* run_to = menu.addAction("Run to Here");
    connect(run_to, &QAction::triggered, this, [this, addr]() {
        emit run_to_requested(addr);
    });
    if (const auto m = jnext::dbggate::first_missing(jnext::dbggate::Surface::RunToCursor, caps_.caps)) {
        run_to->setEnabled(false);
        run_to->setToolTip(jnext::dbggate::unavailable_tooltip(caps_, *m));
    }

    // GH #366 - Follow: the line's branch target, or its memory operand in the Memory panel.
    {
        const disasm_hint::Follow f = follow_of_line(line);
        auto* follow_act = menu.addAction("Follow");
        menu.setToolTipsVisible(true);
        if (f.kind == disasm_hint::Follow::Kind::None) {
            follow_act->setEnabled(false);
            if (follow_needs_registers_(line)) follow_act->setToolTip(jnext::dbggate::registers_unknown_tooltip(caps_));
        } else {
            const QString a = QString::asprintf("$%04X", f.addr);
            follow_act->setToolTip(f.kind == disasm_hint::Follow::Kind::Code ? a : tr("%1 in Memory").arg(a));
            connect(follow_act, &QAction::triggered, this, [this, line]() { follow_line(line); });
        }
    }

    menu.addSeparator();

    auto* go_to = menu.addAction("Go to Address...");
    connect(go_to, &QAction::triggered, this, [this]() {
        addr_input_->setFocus();
        addr_input_->selectAll();
    });

    // GH #347 - the Source tab's counterpart of its "Show in Disassembly": only with a source
    // map loaded, and disabled where no source line covers the address.
    if (dbg_ && !dbg_->source_map().empty()) {
        menu.setToolTipsVisible(true);
        auto* show_src = menu.addAction("Show in Source");
        if (!dbg_->source_map().lookup(entries_[line].space, addr)) {
            show_src->setEnabled(false);
            show_src->setToolTip(tr("no source line at $%1").arg(QString::asprintf("%04X", addr)));
        }
        connect(show_src, &QAction::triggered, this, [this, addr]() { emit show_source_requested(addr); });
    }

    // GH #387 - the user's labels and comments on the line's own address, in its own memory.
    if (annot_)
        add_annotation_actions(menu, this, *annot_, {{addr, entries_[line].space, QString()}},
                               [this]() { emit annotations_changed(); update(); });

    // --- The operands of the line: watch and data breakpoint entries ---
    // One builder for this view and the Source tab (GH #423), so the two cannot
    // differ in words or order.
    const auto& entry = entries_[line];
    const char* mnem = entry.line.mnemonic;
    const uint16_t imm = extract_immediate16(mnem);
    MenuOperands ops;
    if (imm != 0 || std::strstr(mnem, "$0000")) {
        ops.immediate = imm;
        if (symbol_table_)
            if (auto sym = namer()(imm)) ops.immediate_label = *sym;
    }
    if (symbol_table_)
        if (auto sym = namer()(addr)) ops.labels.push_back({*sym, addr});

    auto regs = dbg_->registers();
    struct { const char* name; const char* pattern; uint16_t val; } reg_pairs[] = {
        {"HL", "(HL)", regs.HL}, {"DE", "(DE)", regs.DE}, {"BC", "(BC)", regs.BC},
        {"IX", "(IX", regs.IX}, {"IY", "(IY", regs.IY}, {"SP", "(SP)", regs.SP}
    };
    for (const auto& rp : reg_pairs)   // a register's value is only offered when the registers are known
        if (registers_known_() && std::strstr(mnem, rp.pattern)) ops.regs.push_back({rp.name, rp.val});
    add_operand_actions(menu, this, ops, watch_panel_, bp_model_.data(), caps_);

    menu.exec(event->globalPos());
}

bool DisasmPanel::label_column_shown() const { return symbol_table_ && !symbol_table_->empty(); }

int DisasmPanel::label_width() const
{
    return QFontMetrics(mono_font_).horizontalAdvance(QLatin1Char('0')) * LABEL_CHARS + 8;
}

int DisasmPanel::breakpoint_x() const { return LEFT_MARGIN + MEM_WIDTH + ADDR_WIDTH; }

int DisasmPanel::mnemonic_x() const
{
    return breakpoint_x() + GUTTER_WIDTH + 4 + (label_column_shown() ? label_width() : 0);
}

int DisasmPanel::mnemonic_width() const
{
    return QFontMetrics(mono_font_).horizontalAdvance(QLatin1Char('0')) * MNEMONIC_CHARS + 8;
}

int DisasmPanel::bytes_x(int line) const
{
    const int column_end = mnemonic_x() + mnemonic_width();
    if (line < 0 || line >= static_cast<int>(entries_.size())) return column_end;
    // The width of the mnemonic in the font it is painted in (bold on the PC line).
    QFont f = mono_font_;
    if (entries_[line].is_current_pc) f.setBold(true);
    const QString mn = QString::fromStdString(
        disasm_text::apply_symbols(entries_[line].line.mnemonic, namer()));
    const int after_text = mnemonic_x() + QFontMetrics(f).horizontalAdvance(mn) + 8;
    return std::max(column_end, after_text);
}

void DisasmPanel::fill_row(QPainter& painter, int y, int w, const QColor& c) const
{
    // GH #448 - never over the BP column, so its breakpoint glyph stays fully opaque (GH #21).
    const int bp_x = breakpoint_x();
    painter.fillRect(0, y, bp_x, LINE_HEIGHT, c);
    painter.fillRect(bp_x + GUTTER_WIDTH, y, w - bp_x - GUTTER_WIDTH, LINE_HEIGHT, c);
}

QString DisasmPanel::line_label(int line) const
{
    if (!symbol_table_ || line < 0 || line >= static_cast<int>(entries_.size())) return QString();
    const auto name = symbol_table_->lookup(entries_[line].space, entries_[line].line.addr);
    if (!name) return QString();
    QString t = QString::fromStdString(*name);
    if (t.size() > LABEL_CHARS) t = t.left(LABEL_CHARS - 3) + QStringLiteral("...");
    return t;
}

QString DisasmPanel::line_hint(int line) const
{
    if (!paused_ || line < 0 || line >= static_cast<int>(entries_.size())) return QString();
    const auto& e = entries_[line];
    return e.is_current_pc ? QString::fromStdString(e.hint) : QString();
}

QString DisasmPanel::line_transfer(int line) const
{
    if (!paused_ || line < 0 || line >= static_cast<int>(entries_.size())) return QString();
    const auto& e = entries_[line];
    if (!e.is_current_pc || !e.xfer.taken) return QString();
    QString s = QString::fromStdString(disasm_hint::format_transfer(e.xfer, namer()));
    if (!s.isEmpty()) s += QLatin1Char(' ');
    using Dir = disasm_hint::Transfer::Dir;
    s += QChar(e.xfer.dir == Dir::Up ? 0x2191 : e.xfer.dir == Dir::Down ? 0x2193 : 0x21BA);
    return s;
}

QString DisasmPanel::line_destination(int line) const
{
    if (!paused_ || line < 0 || line >= static_cast<int>(entries_.size())) return QString();
    return entries_[line].is_destination ? QStringLiteral("[<- PC]") : QString();
}

QString DisasmPanel::line_comment(int line) const
{
    if (!dbg_ || line < 0 || line >= static_cast<int>(entries_.size())) return QString();
    const auto* a = dbg_->annotations().find(entries_[line].space, entries_[line].line.addr);
    if (!a || a->comment.empty()) return QString();
    const QString c = QString::fromStdString(a->comment);
    const int nl = c.indexOf(QLatin1Char('\n'));
    return QStringLiteral("; ") + (nl < 0 ? c : c.left(nl) + QStringLiteral(" ..."));
}

uint16_t DisasmPanel::extract_immediate16(const char* mnemonic)
{
    // One implementation, in debug/disasm_text.cpp. The context menu below
    // still reaches it through this name; the copy path and the painter reach
    // apply_symbols(), which is built on the same scan.
    return disasm_text::extract_immediate16(mnemonic);
}

void DisasmPanel::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);

    // Position scrollbar on the right edge, from paint_y_offset_ to bottom
    if (scrollbar_) {
        int sb_w = scrollbar_->sizeHint().width();
        scrollbar_->setGeometry(width() - sb_w, paint_y_offset_,
                                sb_w, height() - paint_y_offset_);
        // Adjust max to match clamp_view_addr logic.
        int max_addr = 0x10000 - visible_lines();
        if (max_addr < 0) max_addr = 0;
        scrollbar_updating_ = true;
        scrollbar_->setRange(0, max_addr);
        scrollbar_->setPageStep(visible_lines());
        scrollbar_updating_ = false;
    }

    // Re-disassemble to fill the new height
    disassemble_from(view_addr_, visible_lines());
    update();
}

QSize DisasmPanel::sizeHint() const
{
    return QSize(GUTTER_WIDTH + ADDR_WIDTH + BYTES_WIDTH + 200,
                 20 * LINE_HEIGHT + paint_y_offset_);
}

// Epic #486: the Mem column names the memory a line was fetched from, overlays included. A target that sends
// the slot's page alone (no FetchOverlays) names the MMU mapping only, and the header says so.
QString DisasmPanel::mem_header() const
{
    return caps_.missing(jnext::dbggate::Surface::FetchLabel) ? QStringLiteral("MMU only") : QStringLiteral("Mem");
}
