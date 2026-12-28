// jnext::script — load-time checks and name binding. See check.h.

#include "script/check.h"

#include <limits>
#include <map>

#include "debug/c_value.h"
#include "script/names.h"

namespace jnext {
namespace script {

using dbg::Access;
using dbg::CopperEventKind;
using dbg::DmaEventKind;
using dbg::EventKind;

// ---------------------------------------------------------------------------
// The per-kind payload table (§2.3 second table, §5.4)
// ---------------------------------------------------------------------------
//
// Each name is admitted only where the backend's `Event` actually carries it
// for EVERY event the scope can deliver (events.h and the drain,
// debugger_events.cpp `build_event`). That is stricter than a literal reading
// of §2.3 in two places, recorded in dsl-frontend.md Appendices G and I:
// `IO_SRC`/`IO_DST` are admitted on `dma byte` and `dma start` (WP3 made
// `Dma::latch_start_` fill them, finding F1) but not `dma end`, and
// `LEN`/`DMA_MODE` on `dma start`/`end` only (the `Byte` payload has neither).

bool payload_legal(Builtin p, const PayloadScope& s) {
    if (s.tag == PayloadScope::Tag::None) return false;
    if (s.tag == PayloadScope::Tag::ScriptStop)
        return p == Builtin::P_REASON || p == Builtin::P_PC;
    if (p == Builtin::P_PC) return s.kind != EventKind::Count;  // "PC | all"

    switch (s.kind) {
        case EventKind::Execute:
            return p == Builtin::P_ADDR || p == Builtin::P_PAGE;
        case EventKind::Mem:
            if (p == Builtin::P_PREV) return s.access == Access::Write;
            return p == Builtin::P_ADDR || p == Builtin::P_VALUE || p == Builtin::P_PAGE ||
                   p == Builtin::P_SOURCE;
        case EventKind::Port:
            return p == Builtin::P_PORT || p == Builtin::P_VALUE || p == Builtin::P_SOURCE;
        case EventKind::NextRegWrite:
            return p == Builtin::P_REG || p == Builtin::P_VALUE || p == Builtin::P_PREV ||
                   p == Builtin::P_SOURCE;
        case EventKind::Host:
            return p == Builtin::P_KEY;
        case EventKind::AudioWrite:
            return p == Builtin::P_TARGET || p == Builtin::P_CHIP || p == Builtin::P_REG ||
                   p == Builtin::P_VALUE || p == Builtin::P_PREV;
        case EventKind::Copper:
            if (p == Builtin::P_CPC || p == Builtin::P_HC_ULA || p == Builtin::P_CVC) return true;
            if (p == Builtin::P_REG || p == Builtin::P_VALUE)
                return s.copper && *s.copper == CopperEventKind::Move;
            if (p == Builtin::P_WAIT_V || p == Builtin::P_WAIT_H)
                return s.copper && *s.copper == CopperEventKind::Wait;
            return false;
        case EventKind::Dma:
            if (p == Builtin::P_SRC || p == Builtin::P_DST) return true;
            if (p == Builtin::P_LEN || p == Builtin::P_DMA_MODE)
                return s.dma && (*s.dma == DmaEventKind::Start || *s.dma == DmaEventKind::End);
            if (p == Builtin::P_IO_SRC || p == Builtin::P_IO_DST)
                return s.dma && (*s.dma == DmaEventKind::Byte || *s.dma == DmaEventKind::Start);
            if (p == Builtin::P_VALUE)
                return s.dma && *s.dma == DmaEventKind::Byte;
            return false;
        case EventKind::Frame:
        case EventKind::Scanline:
        case EventKind::Cycle:
        case EventKind::Reset:
        case EventKind::IntAck:
        case EventKind::Nmi:
        case EventKind::Magic:
        case EventKind::Count:
            return false;
    }
    return false;
}

std::string PayloadScope::describe() const {
    if (tag == Tag::None) return "no event";
    if (tag == Tag::ScriptStop) return "a `stop` event";
    switch (kind) {
        case EventKind::Execute: return "an `execute` event";
        case EventKind::Mem:
            return access == Access::Write ? "a `write` event"
                 : access == Access::Read  ? "a `read` event"
                                           : "a memory event";
        case EventKind::Port:
            return access == Access::Write ? "an `io_write` event"
                 : access == Access::Read  ? "an `io_read` event"
                                           : "a port event";
        case EventKind::NextRegWrite: return "a `nextreg` event";
        case EventKind::Frame:        return "a `frame` event";
        case EventKind::Scanline:     return "a `scanline` event";
        case EventKind::Cycle:        return "a `cycle` event";
        case EventKind::Reset:        return "a `reset` event";
        case EventKind::IntAck:       return "an `interrupt` event";
        case EventKind::Nmi:          return "an `nmi` event";
        case EventKind::Magic:        return "a magic-breakpoint event";
        case EventKind::Host:         return "a `hostkey` event";
        case EventKind::AudioWrite:   return "an `ay_write` or `audio_write` event";
        case EventKind::Copper:
            if (!copper) return "a `copper` event";
            return *copper == CopperEventKind::Move ? "a `copper move` event"
                 : *copper == CopperEventKind::Wait ? "a `copper wait` event"
                                                    : "a `copper halt` event";
        case EventKind::Dma:
            if (!dma) return "a `dma` event";
            return *dma == DmaEventKind::Start ? "a `dma start` event"
                 : *dma == DmaEventKind::Byte  ? "a `dma byte` event"
                                               : "a `dma end` event";
        case EventKind::Count: return "an invalid event kind";
    }
    return "an invalid event kind";
}

PayloadScope scope_of(const EventSpec& ev) {
    switch (ev.type) {
        case EventType::Execute:   return PayloadScope(EventKind::Execute);
        case EventType::Read:      return PayloadScope::mem(Access::Read);
        case EventType::Write:     return PayloadScope::mem(Access::Write);
        case EventType::ReadWrite: return PayloadScope::mem(Access::ReadWrite);
        case EventType::IoRead:    return PayloadScope::port(Access::Read);
        case EventType::IoWrite:   return PayloadScope::port(Access::Write);
        case EventType::NextReg:   return PayloadScope(EventKind::NextRegWrite);
        case EventType::Frame:     return PayloadScope(EventKind::Frame);
        case EventType::Scanline:  return PayloadScope(EventKind::Scanline);
        case EventType::Cycle:     return PayloadScope(EventKind::Cycle);
        case EventType::Interrupt: return PayloadScope(EventKind::IntAck);
        case EventType::Nmi:       return PayloadScope(EventKind::Nmi);
        case EventType::Reset:     return PayloadScope(EventKind::Reset);
        case EventType::HostKey:   return PayloadScope(EventKind::Host);
        case EventType::Stop:      return PayloadScope::script_stop();
        case EventType::AyWrite:
        case EventType::AudioWrite: return PayloadScope(EventKind::AudioWrite);
        case EventType::Copper:
            return PayloadScope::copper_sub(ev.copper == CopperSub::Move ? CopperEventKind::Move
                                            : ev.copper == CopperSub::Wait ? CopperEventKind::Wait
                                                                           : CopperEventKind::Halt);
        case EventType::Dma:
            return PayloadScope::dma_sub(ev.dma == DmaSub::Start ? DmaEventKind::Start
                                         : ev.dma == DmaSub::Byte ? DmaEventKind::Byte
                                                                  : DmaEventKind::End);
    }
    return PayloadScope{};
}

// ---------------------------------------------------------------------------
// Binding
// ---------------------------------------------------------------------------

int ScriptNames::snapshot_slot(const std::string& name) {
    auto it = snaps.find(name);
    if (it != snaps.end()) return it->second;
    const int slot = static_cast<int>(snap_order.size());
    snaps.emplace(name, slot);
    snap_order.push_back(name);
    return slot;
}

namespace {

// §2.5: the snapshot record is {regs, IFF1, IFF2, IM, SP, stack[0], mmu[0..7],
// FRAME, CYCLE, PC}. "regs" is the register set §2.3 names.
bool snapshot_field_known(const std::string& f) {
    static const char* const FIELDS[] = {
        "A", "B", "C", "D", "E", "H", "L", "F", "I", "R",
        "AF", "BC", "DE", "HL", "IX", "IY", "SP", "PC", "AF2", "BC2", "DE2", "HL2",
        "IFF1", "IFF2", "IM", "STACK0", "MMU", "FRAME", "CYCLE",
    };
    for (const char* x : FIELDS)
        if (f == x) return true;
    return false;
}

const char* op_text(Op op) {
    switch (op) {
        case Op::Neg: return "-";     case Op::BitNot: return "~";  case Op::Not: return "not";
        case Op::Or: return "or";     case Op::And: return "and";   case Op::Eq: return "==";
        case Op::Ne: return "!=";     case Op::Lt: return "<";      case Op::Gt: return ">";
        case Op::Le: return "<=";     case Op::Ge: return ">=";     case Op::BitOr: return "|";
        case Op::BitXor: return "^";  case Op::BitAnd: return "&";  case Op::Shl: return "<<";
        case Op::Shr: return ">>";    case Op::Add: return "+";     case Op::Sub: return "-";
        case Op::Mul: return "*";     case Op::Div: return "/";     case Op::Mod: return "%";
    }
    return "?";
}

struct Binder {
    const PayloadScope&      scope;
    ScriptNames*             names;  ///< null = no script (compile_expr)
    const SymbolResolver&    symbols;
    bool                     require_symbols;
    std::vector<Diagnostic>& errors;

    void err(SourcePos p, std::string m) { errors.push_back(Diagnostic{p, std::move(m)}); }

    void script_only(const Expr& e, const char* what) {
        err(e.pos, std::string(what) + " is only available inside a script");
    }

    /// An operand the grammar needs as an integer.
    void need_int(const Expr& e, ValueType t, const std::string& what) {
        if (t == ValueType::Str) err(e.pos, what + " must be an integer, not a string");
    }

    void walk_string(StringLit& s) {
        for (StringPart& part : s.parts) {
            if (!part.expr) continue;
            const ValueType t = walk(*part.expr);
            if (t == ValueType::Str && part.fmt != Fmt::None)
                err(part.expr->pos, "a format (x2, x4, d) applies to an integer, and this `${...}` is a string");
        }
    }

    /// Bind `e`, give it its static type, and return it. On a type error the
    /// error is recorded and `Int` returned, so one mistake reports once.
    ValueType walk(Expr& e) {
        e.type = walk_type(e);
        return e.type;
    }

    ValueType walk_type(Expr& e) {
        switch (e.kind) {
            case ExprKind::Int:
                return ValueType::Int;
            case ExprKind::Str:
                if (!names) {
                    err(e.pos, "a string is not valid here: a condition is an integer expression");
                    return ValueType::Int;
                }
                walk_string(e.str);
                return ValueType::Str;
            case ExprKind::Name: {
                const auto payload = payload_builtin(e.text);
                const auto live    = live_builtin(e.text);
                if (payload && payload_legal(*payload, scope)) {
                    e.builtin = *payload;
                } else if (live) {
                    e.builtin = *live;
                } else {
                    err(e.pos, "`" + e.text + "` is event payload and is not available in " +
                                   scope.describe());
                    return ValueType::Int;
                }
                return e.builtin == Builtin::P_REASON ? ValueType::Str : ValueType::Int;
            }
            case ExprKind::Var: {
                if (!names) {
                    err(e.pos, "unknown name `" + e.text + "`");
                    return ValueType::Int;
                }
                auto it = names->vars.find(e.text);
                if (it == names->vars.end()) {
                    err(e.pos, "unknown variable `" + e.text + "` (declare it with `var`)");
                } else if (it->second >= names->visible_vars) {
                    err(e.pos, "variable `" + e.text + "` is used before its declaration");
                } else {
                    e.slot = it->second;
                }
                return ValueType::Int;
            }
            case ExprKind::Symbol: {
                if (!symbols) {
                    if (require_symbols)
                        err(e.pos, "`@" + e.text + "`: no symbol table is available here");
                    return ValueType::Int;
                }
                const auto v = symbols(e.text);
                if (!v) {
                    err(e.pos, "unknown symbol `@" + e.text + "` (not in any loaded MAP)");
                    return ValueType::Int;
                }
                e.value    = *v;
                e.resolved = true;
                return ValueType::Int;
            }
            case ExprKind::Unary:
                need_int(*e.a, walk(*e.a), std::string("the operand of `") + op_text(e.op) + "`");
                return ValueType::Int;
            case ExprKind::Binary: {
                const ValueType l = walk(*e.a);
                const ValueType r = walk(*e.b);
                if (e.op == Op::Eq || e.op == Op::Ne) {
                    if (l != r)
                        err(e.pos, std::string("`") + op_text(e.op) +
                                       "` compares a string with an integer");
                } else {
                    const std::string what = std::string("an operand of `") + op_text(e.op) + "`";
                    need_int(*e.a, l, what);
                    need_int(*e.b, r, what);
                }
                return ValueType::Int;
            }
            case ExprKind::Mem: case ExprKind::Mem16: case ExprKind::NextReg:
            case ExprKind::Mmu: case ExprKind::Page: case ExprKind::Stack: case ExprKind::Sram:
                need_int(*e.a, walk(*e.a), "an index");
                return ValueType::Int;
            case ExprKind::Ay:
                need_int(*e.a, walk(*e.a), "an `ay[]` chip");
                need_int(*e.b, walk(*e.b), "an `ay[]` register");
                return ValueType::Int;
            case ExprKind::Phys:
                need_int(*e.a, walk(*e.a), "a `phys[]` page");
                need_int(*e.b, walk(*e.b), "a `phys[]` offset");
                return ValueType::Int;
            case ExprKind::SnapField:
                if (!names) {
                    script_only(e, "a snapshot field");
                    return ValueType::Int;
                }
                if (!snapshot_field_known(e.field)) {
                    err(e.pos, "unknown snapshot field `" + e.field + "`");
                } else if (e.field == "MMU" && !e.a) {
                    err(e.pos, "`MMU` needs a slot index: `" + e.text + ".MMU[n]`");
                } else if (e.field != "MMU" && e.a) {
                    err(e.pos, "snapshot field `" + e.field + "` takes no index");
                }
                e.slot = names->snapshot_slot(e.text);
                if (e.a) need_int(*e.a, walk(*e.a), "an index");
                return ValueType::Int;
            case ExprKind::CVar: {
                // GH #436: the path's syntax is checked here; what it names is looked up at each
                // evaluation (the store may not exist yet). Legal in every scope: it reads the
                // machine, like `mem[]`.
                const dbg::CPath cp = dbg::c_parse_path(e.text);
                if (!cp.ok) err(e.pos, "`cvar(" + e.text + ")`: " + cp.why);
                return ValueType::Int;
            }
            case ExprKind::Changed:
            case ExprKind::Depth:
                if (!names) {
                    script_only(e, e.kind == ExprKind::Changed ? "`changed()`" : "`depth()`");
                    return ValueType::Int;
                }
                e.slot = names->snapshot_slot(e.text);
                return ValueType::Int;
        }
        return ValueType::Int;
    }
};

struct ScriptChecker {
    Script&                  s;
    const CheckOptions&      opts;
    std::vector<Diagnostic>  errors;
    ScriptNames              names;
    std::map<std::string, SourcePos> labels;
    std::map<std::string, int>       targets;   ///< log target -> index in `Script::targets`

    void err(SourcePos p, std::string m) { errors.push_back(Diagnostic{p, std::move(m)}); }

    /// Bind an expression the grammar needs as an INTEGER (every expression
    /// slot of §2.1 is one; strings live only inside `==`/`!=` and `${}`).
    void bind(ExprPtr& e, const PayloadScope& scope) {
        if (!e) return;
        Binder b{scope, &names, opts.symbols, /*require_symbols=*/false, errors};
        if (b.walk(*e) == ValueType::Str)
            err(e->pos, "an integer is needed here, not a string");
    }

    void bind_string(std::optional<StringLit>& lit, const PayloadScope& scope) {
        if (!lit) return;
        Binder b{scope, &names, opts.symbols, false, errors};
        b.walk_string(*lit);
    }

    void check_target(ExprPtr& t, const PayloadScope& scope) {
        if (t->kind == ExprKind::Name) {
            // A `set` target is always the MACHINE register (or flag / IFF /
            // IM / AUDIO_MUTE / AUDIO_CHANNEL_MUTE) - never the payload name it may share a
            // spelling with (`set PC = …` in an event rule writes the CPU's PC).
            t->builtin = *live_builtin(t->text);
            return;
        }
        if (t->kind == ExprKind::Var) {
            auto it = names.vars.find(t->text);
            if (it == names.vars.end())
                err(t->pos, "unknown variable `" + t->text + "` (declare it with `var`)");
            else
                t->slot = it->second;
            return;
        }
        bind(t, scope);  // mem[] / mem16[] / phys[] / sram[] / nextreg[]: bind the index
    }

    void check_actions(std::vector<Action>& body, const PayloadScope& scope) {
        for (Action& a : body) {
            bind(a.e1, scope);
            bind(a.e2, scope);
            bind_string(a.s1, scope);
            bind_string(a.s2, scope);
            for (ExprPtr& arg : a.args) bind(arg, scope);
            if (a.kind == ActionKind::Log && !a.name.empty()) {
                const auto it = targets.find(a.name);
                if (it == targets.end())
                    err(a.name_pos, "`" + a.name + "` names no log target (declare it with `log_target`)");
                else
                    a.slot = it->second;
            }
            if (a.target) check_target(a.target, scope);
            if ((a.kind == ActionKind::Enable || a.kind == ActionKind::Disable) &&
                !labels.count(a.name))
                err(a.name_pos, "`" + a.name + "` names no labelled rule");
            if (a.kind == ActionKind::Snap || a.kind == ActionKind::Unsnap ||
                a.kind == ActionKind::DumpDiff)
                a.slot = names.snapshot_slot(a.name);
            check_actions(a.then_body, scope);
            check_actions(a.else_body, scope);
        }
    }

    void run() {
        for (size_t k = 0; k < s.vars.size(); ++k) {
            if (!names.vars.emplace(s.vars[k].name, static_cast<int>(k)).second)
                err(s.vars[k].pos, "variable `" + s.vars[k].name + "` is already declared");
        }
        for (size_t k = 0; k < s.targets.size(); ++k) {
            const auto it = targets.emplace(s.targets[k].name, static_cast<int>(k));
            if (!it.second)
                err(s.targets[k].pos, "log target `" + s.targets[k].name + "` is already declared at line " +
                                          std::to_string(s.targets[it.first->second].pos.line));
        }
        for (Rule& r : s.rules) {
            if (r.label.empty()) continue;
            auto it = labels.find(r.label);
            if (it != labels.end())
                err(r.label_pos, "rule label `" + r.label + "` is already used at line " +
                                     std::to_string(it->second.line));
            else
                labels.emplace(r.label, r.label_pos);
        }
        const PayloadScope none;
        // A `var` initializer runs at load time, in declaration order: it may
        // read the variables declared BEFORE it, and no others.
        for (size_t k = 0; k < s.vars.size(); ++k) {
            names.visible_vars = static_cast<int>(k);
            bind(s.vars[k].init, none);
        }
        names.visible_vars = std::numeric_limits<int>::max();
        for (Rule& r : s.rules) {
            EventSpec& ev = r.event;
            // Filter bounds are evaluated at registration: no event.
            bind(ev.lo, none);
            bind(ev.hi, none);
            bind(ev.page_lo, none);
            bind(ev.page_hi, none);
            bind(ev.mask, none);
            bind(ev.value, none);
            bind(ev.chip, none);
            bind(ev.at_lo, none);
            bind(ev.at_hi, none);
            const PayloadScope scope = scope_of(ev);
            bind(r.when, scope);
            check_actions(r.body, scope);
        }
        s.snapshots = names.snap_order;
    }
};

}  // namespace

ValueType bind_expr(Expr& e, const PayloadScope& scope, ScriptNames* names,
                    const SymbolResolver& symbols, bool require_symbols,
                    std::vector<Diagnostic>& errors) {
    Binder b{scope, names, symbols, require_symbols, errors};
    return b.walk(e);
}

std::vector<Diagnostic> check_script(Script& script, const CheckOptions& opts) {
    ScriptChecker c{script, opts, {}, {}, {}, {}};
    c.run();
    return std::move(c.errors);
}

}  // namespace script
}  // namespace jnext
