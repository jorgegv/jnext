#pragma once

// ---------------------------------------------------------------------------
// jnext::script — the syntax tree of a `.jds` script (dsl-frontend.md §2.1).
//
// The parser builds it, `check_script()` validates and BINDS it (every
// upper-case name is resolved to what it reads in the scope it appears in),
// and the evaluator walks it. Expression nodes are shared (`ExprPtr`) because
// a compiled predicate keeps the tree it evaluates alive after the parse
// result is gone.
// ---------------------------------------------------------------------------

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/magic_script.h"
#include "script/diagnostic.h"
#include "script/lexer.h"
#include "script/value.h"

namespace jnext {
namespace script {

// ---------------------------------------------------------------------------
// Built-in names
// ---------------------------------------------------------------------------

/// What an upper-case name reads, after binding (§2.3). The LIVE names read
/// the machine through the backend's inspection surface; the `P_` names read
/// the delivered event's payload. `PC`, `HC_ULA` and `CVC` exist in both
/// forms: which one a use binds to depends on the scope (see `bind` in
/// check.cpp).
enum class Builtin : uint8_t {
    None,  ///< not bound yet (or not a built-in)

    // registers — 8-bit
    A, B, C, D, E, H, L, F, I, R,
    // registers — 16-bit
    AF, BC, DE, HL, IX, IY, SP, PC, AF2, BC2, DE2, HL2,
    // flags, from F
    CF, ZF, SF, PF, HF, NF,
    // interrupt state
    IFF1, IFF2, IM, HALTED,
    // time
    FRAME, CYCLE, TFRAME,
    // the VHDL raster counters (raster_state.h)
    RAW_HC, RAW_VC, HC_ULA, VC_ULA, CVC, PHC,
    // host / machine
    AUDIO_MUTE, AUDIO_CHANNEL_MUTE, MACHINE,

    // event payload (§2.3 second table)
    P_ADDR, P_VALUE, P_PREV, P_PAGE, P_PORT, P_REG, P_SOURCE, P_KEY, P_REASON,
    P_CPC, P_WAIT_V, P_WAIT_H, P_SRC, P_DST, P_LEN, P_DMA_MODE, P_IO_SRC, P_IO_DST,
    P_PC,      ///< `PC` inside an event rule: the pre-execution PC of the cause
    P_HC_ULA,  ///< `HC_ULA` inside a `copper` rule: the Copper step's position
    P_CVC,     ///< `CVC` inside a `copper` rule: the Copper step's line
    P_CHIP,    ///< `CHIP` inside an `ay_write` / `audio_write` rule: AY chip 0-2, DAC channel 0-3, 255 = none
    P_TARGET,  ///< `TARGET` inside an `ay_write` / `audio_write` rule: the backend's `AudioTarget` (0..4)
};

// ---------------------------------------------------------------------------
// Expressions
// ---------------------------------------------------------------------------

enum class ExprKind : uint8_t {
    Int,        ///< literal, `true`/`false`, `CPU`/`DMA`/`COPPER` (`value`)
    Str,        ///< string literal (`pieces`)
    Name,       ///< upper-case built-in or payload name (`text`, bound `builtin`)
    Var,        ///< a user `var` (`text`)
    Symbol,     ///< `@name` (`text`; `value` once resolved)
    Unary,      ///< `op a`
    Binary,     ///< `a op b`
    Mem,        ///< `mem[a]`
    Mem16,      ///< `mem16[a]`
    NextReg,    ///< `nextreg[a]`
    Mmu,        ///< `mmu[a]`
    Page,       ///< `page[a]`
    Stack,      ///< `stack[a]`
    Phys,       ///< `phys[a, b]` — a = 8K page, b = offset
    SnapField,  ///< `text.field` / `text.MMU[a]` (§2.5)
    Changed,    ///< `changed(text, group)`
    Depth,      ///< `depth(text)`
    CVar,       ///< `cvar(text)`: a C variable of frame 0, as an int32 (GH #436)
    Ay,         ///< `ay[a, b]` -- a = chip 0..2, b = register 0..15 (read-only)
    Sram,       ///< `sram[a]` -- a = SRAM address (the zxnDDMA's physical one, GH #654)
};

enum class Op : uint8_t {
    // unary
    Neg, BitNot, Not,
    // binary
    Or, And, Eq, Ne, Lt, Gt, Le, Ge, BitOr, BitXor, BitAnd, Shl, Shr, Add, Sub, Mul, Div, Mod,
};

/// `changed(NAME, group)` groups (§2.5).
enum class SnapGroup : uint8_t { Regs, Mmu, Iff1, Stack0 };

struct Expr;
using ExprPtr = std::shared_ptr<Expr>;

/// A piece of a string literal: text, or an embedded expression with a format.
struct StringPart {
    std::string text;         ///< literal text (when `expr` is null)
    ExprPtr     expr;         ///< the `${…}` expression, parsed
    Fmt         fmt = Fmt::None;
};

struct StringLit {
    SourcePos               pos;
    std::vector<StringPart> parts;
};

struct Expr {
    ExprKind    kind = ExprKind::Int;
    SourcePos   pos;
    int32_t     value = 0;        ///< Int; Symbol once resolved
    bool        resolved = false; ///< Symbol: `value` is valid
    std::string text;             ///< Name / Var / Symbol / snapshot name
    std::string field;            ///< SnapField: the field name (`A`, `MMU`, …)
    Op          op = Op::Neg;     ///< Unary / Binary
    SnapGroup   group = SnapGroup::Regs;
    Builtin     builtin = Builtin::None;  ///< Name, after binding
    ExprPtr     a, b;             ///< operands / index / phys page+offset
    StringLit   str;              ///< Str
    /// Height of this subtree (a leaf is 1). The parser refuses any tree
    /// taller than MAX_EXPR_DEPTH (parser.h), which is what bounds every
    /// recursive pass over it.
    int         depth = 1;
    /// Var: the variable's slot; SnapField / Changed / Depth: the snapshot
    /// stack's slot. Assigned by `check_script` (-1 = not bound).
    int         slot = -1;
    /// The static type, assigned by `check_script` (value.h).
    ValueType   type = ValueType::Int;
};

// ---------------------------------------------------------------------------
// Events (§2.1 `event`)
// ---------------------------------------------------------------------------

enum class EventType : uint8_t {
    Execute, Read, Write, ReadWrite, IoRead, IoWrite, NextReg, Frame, Scanline, Cycle,
    Interrupt, Nmi, Reset, HostKey, Stop, Copper, Dma,
    AyWrite,     ///< `ay_write`: an applied AY register write
    AudioWrite,  ///< `audio_write`: any audio write, by target
};

/// `audio_write`'s optional target word. `ay_write` is always `AyReg`.
enum class AudioWord : uint8_t { Any, AyReg, AySelect, Dac };

enum class CopperSub : uint8_t { Move, Wait, Halt };
enum class DmaSub : uint8_t { Start, Byte, End };

/// One `on …` event with its filter, as written. The expressions are NOT
/// evaluated here: the filter bounds are resolved when the rule is registered.
///
/// Which fields a type uses:
///   Execute/Read/Write/ReadWrite, Dma Byte:  addr_spec — `lo`[`..hi`] [`page` page_lo],
///                                  or the page-only form `page` page_lo[`..page_hi`]
///                                  (`page_only`, `lo` null). Dma Byte may have none.
///   IoRead/IoWrite:                `lo`[`..hi`], or `mask` + `value`
///   NextReg, Copper Move:          reg_spec — `lo`[`..hi`] (optional on Copper Move)
///   Frame (optional), Scanline, Cycle:  `lo`
///   HostKey:                       `hostkey`
///   Copper:                        `copper`, and `at` `at_lo`[`..at_hi`]
///   Dma:                           `dma`
///   AyWrite, AudioWrite:           `audio` (AudioWrite), `chip`, reg_spec `lo`[`..hi`],
///                                  `mask` + `value`, `dropped` (AudioWrite)
struct EventSpec {
    EventType type = EventType::Execute;
    SourcePos pos;
    ExprPtr   lo, hi;
    ExprPtr   page_lo, page_hi;
    bool      page_only = false;
    ExprPtr   mask, value;      ///< port_spec's `mask … value …` form
    int       hostkey = 0;
    CopperSub copper = CopperSub::Move;
    DmaSub    dma = DmaSub::Start;
    ExprPtr   at_lo, at_hi;
    /// execute: a source line (`main.c:19`, bare or quoted; GH #346) instead of
    /// `lo`/`hi`. Empty = not a source-line rule.
    std::string file_line;
    SourcePos   file_line_pos;
    /// AyWrite / AudioWrite.
    AudioWord audio = AudioWord::Any;
    ExprPtr   chip;
    bool      dropped = false;
};

// ---------------------------------------------------------------------------
// Actions (§2.1 `action`)
// ---------------------------------------------------------------------------

enum class ActionKind : uint8_t {
    Log, Stop, Assert, Exit, DumpRegs, DumpMmu, DumpMem, Snap, Unsnap, DumpDiff,
    Enable, Disable, Screenshot, SaveSnapshot, CompareScr, Press, Release, Joystick,
    Set, Out, If,
};

struct Action {
    ActionKind kind = ActionKind::Log;
    SourcePos  pos;
    /// log: indent (optional); assert/if: condition; exit: code; dump_mem: address;
    /// press: `for` frames (optional); joystick: bits; set: the value;
    /// out: port.
    ExprPtr e1;
    /// dump_mem: length; out: value.
    ExprPtr e2;
    /// set: the lvalue — a Var, a Name (register, flag, IFF1, IFF2, IM,
    /// AUDIO_MUTE), or a Mem / Mem16 / Phys / Sram / NextReg node.
    ExprPtr target;
    /// log/assert message, stop reason (optional), screenshot / save_snapshot /
    /// compare_scr file, press / release key.
    std::optional<StringLit> s1;
    /// compare_scr message.
    std::optional<StringLit> s2;
    /// snap / unsnap / dump_diff / enable / disable: the name; log: the
    /// `to NAME` target (empty = the script log).
    std::string name;
    SourcePos   name_pos;
    /// log `to NAME`: the target's index in `Script::targets`. snap / unsnap /
    /// dump_diff: the snapshot stack's slot; set: a variable
    /// target's slot is on `target`. Assigned by `check_script`.
    int slot = -1;
    /// joystick: the port index (1 or 2).
    int joystick = 0;
    /// log (GH #653): the `, EXPR` format arguments.
    std::vector<ExprPtr> args;
    /// log: true when the string is decoded (it has a target or arguments): its
    /// escapes are decoded, and with arguments its `%` conversions are parsed.
    /// `fmt` then runs parallel to `s1->parts`: the pieces of each literal part
    /// (empty for an interpolation, whose output is never scanned).
    bool decoded = false;
    std::vector<std::vector<MagicScript::Result::Piece>> fmt;
    /// if: the branches.
    std::vector<Action> then_body;
    std::vector<Action> else_body;
    bool has_else = false;
};

// ---------------------------------------------------------------------------
// The script
// ---------------------------------------------------------------------------

struct VarDecl {
    std::string name;
    SourcePos   pos;
    ExprPtr     init;
};

/// `log_target NAME "FILE" [append]` (GH #653).
struct LogTargetDecl {
    std::string name;
    SourcePos   pos;
    std::string path;
    SourcePos   path_pos;
    bool        append = false;
};

struct Rule {
    SourcePos   pos;          ///< of `on` (or of the label, when there is one)
    std::string label;        ///< empty = unlabelled
    SourcePos   label_pos;
    bool        disabled = false;
    EventSpec   event;
    bool        once = false;
    ExprPtr     when;         ///< null = no `when`
    /// The source text of the `when` expression: from its first token to just before `do`, right-trimmed,
    /// possibly over several lines (comments included). Only the Breakpoints panel's file codec reads it
    /// (script/bp_script.h): the AST has no expression printer. Empty when there is no `when`.
    std::string when_text;
    std::vector<Action> body;
};

struct Script {
    std::vector<VarDecl> vars;       ///< a variable's slot is its index here
    std::vector<LogTargetDecl> targets;  ///< a log target's slot is its index here
    std::vector<Rule>    rules;
    /// The snapshot stacks the script names, by slot. Filled by `check_script`
    /// in order of first appearance.
    std::vector<std::string> snapshots;
};

}  // namespace script
}  // namespace jnext
