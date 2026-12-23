#pragma once
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <tuple>

struct Z80Registers {
    uint16_t AF, BC, DE, HL;
    uint16_t AF2, BC2, DE2, HL2;
    uint16_t IX, IY, SP, PC;
    uint16_t MEMPTR;           // hidden WZ register
    uint8_t  I, R;
    uint8_t  IFF1, IFF2, IM;
    uint8_t  Q;                // internal F-assembly register
    bool halted;
    // Pass-9 fix: VHDL t80n.vhd:1358-1367 — IncDecZ is a 1-bit shadow
    // latch updated from BC dec/inc in block-transfer instructions
    // (LDI/LDD/LDIR/LDDR/CPI/CPD/CPIR/CPDR + Z80N LDIX/LDIRX/LDDX/LDDRX/
    // LDPIRX/LDIRSCALE) and from F_Out(Flag_Z) of DJNZ. The I_BT block
    // (t80n.vhd:1283-1284) overrides F.P with IncDecZ for I_BT/I_BC
    // instructions — observable in LDWS (Z80N ED A5), where the spec
    // says "preserve P" but the VHDL emits IncDecZ from the most recent
    // 16-bit inc/dec. Stored as 0 or 1; reset = 0.
    uint8_t  IncDecZ;
};

class MemoryInterface {
public:
    virtual ~MemoryInterface() = default;
    virtual uint8_t read(uint16_t addr) = 0;
    virtual void write(uint16_t addr, uint8_t val) = 0;

    /// The opcode fetch (M1) of an instruction: a read that a memory with a
    /// notion of "what supplied this byte" can record (`Mmu::read_m1()` keeps it
    /// as `last_m1()`). The default is a plain read, so every stub memory in the
    /// tree is unaffected. Called once per instruction for its first opcode
    /// byte, after `on_m1_prefetch`; GH #339.
    virtual uint8_t read_m1(uint16_t addr) { return read(addr); }

    /// An opcode byte of the instruction being fetched that is not its first
    /// (a prefix's inner byte) or that the core fetches again: a read as the
    /// FETCH sees the memory, which a DivMMC entry point makes differ from the
    /// bus cycles after the fetch (`Mmu::read_fetch()`). Records nothing. The
    /// default is a plain read.
    virtual uint8_t read_fetch(uint16_t addr) { return read(addr); }
};

class IoInterface {
public:
    virtual ~IoInterface() = default;
    virtual uint8_t in(uint16_t port) = 0;
    virtual void out(uint16_t port, uint8_t val) = 0;

    /// Z80N `NEXTREG rr,nn` / `NEXTREG rr,A` write (GH #54).
    ///
    /// VHDL zxnext.vhd:4739-4744 — the opcode raises `cpu_requester_0` and
    /// supplies the target register from `Z80N_data_s(15 downto 8)` (the
    /// opcode's own operand). The port path is a DIFFERENT requester
    /// (`cpu_requester_1 = port_253b_wr`, register = `nr_register`), and
    /// `nr_register` — the port-0x243B select latch — is written ONLY by an
    /// actual write to port 0x243B (zxnext.vhd:4592-4603). So the opcode
    /// must NOT disturb the select latch: a subsequent `IN A,(0x253B)` still
    /// reads whatever register port 0x243B last selected.
    ///
    /// The default implementation is the (VHDL-incorrect) port pair, kept
    /// only for the bare IoInterface stubs used by unit tests that have no
    /// NextReg file at all. PortDispatch overrides it.
    virtual void nextreg_opcode_write(uint8_t reg, uint8_t val) {
        out(0x243B, reg);
        out(0x253B, val);
    }

    /// Core 3.03.03 `NEXTREG A,n` (`ED C7 n`): the read twin of
    /// nextreg_opcode_write. Returns the value an `IN A,(0x253B)` of register
    /// `reg` would, WITHOUT touching the port-0x243B select latch. The default
    /// is the port pair, only for bare IoInterface stubs; PortDispatch overrides.
    virtual uint8_t nextreg_opcode_read(uint8_t reg) {
        out(0x243B, reg);
        return in(0x253B);
    }
};

// Access to FUSE tstates counter (for contention delay injection)
extern "C" uint32_t* fuse_z80_tstates_ptr(void);

// Forward declaration — MachineType defined in contention.h
enum class MachineType;
class ContentionModel;
class Mmu;

namespace jnext { namespace save { class StateDesc; } }

// G53 (2026-05-01) — z80_build_contention_tables() and
// z80_set_page_contended() were retired with the FUSE legacy
// contention-table consumer. The FUSE in-opcode contention path now
// goes through ContentionModel::contention_tick() via CORETEST function
// overrides in z80_cpu.cpp (G141). All callers were removed in the same
// commit.

/// Install the per-cycle contention runtime (Phase-2 wiring, 2026-04-26).
/// `cm` is the `ContentionModel` whose `contention_tick()` is called per
/// memory/IO bus cycle. `mmu` provides the `mem_active_page` decode for
/// the 8K page underlying each cycle's address. `machine_type` selects the
/// per-machine timing (`tstates_per_line`) used to derive `(hc, vc)` from
/// the FUSE `tstates` counter. Pass null pointers to disable (the FUSE
/// callbacks then add the legacy `+3` non-contended T-states only).
void z80_set_contention_runtime(ContentionModel* cm, Mmu* mmu, MachineType machine_type);

/// Origins of the ULA's own (display-relative) raster counters, in the same
/// units `derive_hc_vc()` produces: `hc_origin` = VHDL `ula_min_hactive`
/// (= `c_min_hactive - 12`, zxula_timing.vhd:423, i.e.
/// `VideoTiming::ula_prefetch_origin_hc()`), `vc_origin` = VHDL
/// `c_min_vactive` (= `VideoTiming::display_origin().y`).
///
/// `ContentionModel::contention_tick()` transcribes the VHDL contention gate
/// verbatim, and that gate is written against the ULA counters `i_hc`/`i_vc`
/// — which zxula_timing.vhd:441-452 resets to 0 at the start of the ACTIVE
/// DISPLAY, not at the start of the frame. The CPU-side callbacks derive raw
/// frame-relative `(hc, vc)` from the FUSE T-state counter, so they must be
/// rebased onto the ULA counters before the gate sees them. Task 50.
///
/// GH #183 — `ula_min_hactive` is the COMBINATIONAL compare value; `hc_ula`
/// itself only reaches 0 one 7 MHz tick later, at `c_min_hactive - 11`
/// (registered reset, zxula_timing.vhd:427-436; GH #181). That one tick is
/// provably invisible to the contention gate — see the derivation above
/// `to_ula_counters()` in z80_cpu.cpp and rows CT-GH183-01..06.
void z80_set_ula_counter_origins(int hc_origin, int vc_origin);

/// Task 51 — update the frame geometry (`s_tstates_per_line` /
/// `s_tstates_per_frame`) that `derive_hc_vc()` uses to map the FUSE
/// T-state counter onto raster coordinates, WITHOUT re-binding the
/// contention runtime pointers. Called from the frame-edge machine-timing
/// commit seam (Emulator::begin_new_frame()) when a runtime NR 0x03
/// tim_sel change takes effect — the VHDL switches every c_* constant on
/// `eff_nr_03_machine_timing` (zxnext.vhd:6694-6703), so the CPU-side
/// line length must follow at the same seam. `z80_set_contention_runtime()`
/// still sets the same fields at init from the MachineType default.
void z80_set_frame_geometry(int tstates_per_line, int tstates_per_frame);

/// GH #305 — master (28 MHz) cycles per count of the FUSE T-state counter:
/// 8 at 3.5 MHz ... 1 at 28 MHz. `derive_hc_vc()` needs it to place a CPU
/// bus cycle on the beam, which runs on the master clock at any CPU speed.
/// Published by Emulator::rebase_fuse_tstates_(), the only place that
/// defines the counter's unit; the default (8) is the FUSE harness's.
void z80_set_tstate_divisor(int divisor);

/// Test-observability getter for the line geometry `derive_hc_vc()` is
/// currently using (T-states per line). Lets integration rows prove the
/// Task 51 frame-edge re-push actually reached the CPU side, which has
/// no other public observable.
int z80_get_tstates_per_line();

/// Test observability: the ContentionModel the core's runtime is bound to right
/// now (null when no CPU is bound, or the bound one has none). A CPU's
/// destructor unbinds, so this never names a destroyed machine.
ContentionModel* z80_bound_contention_for_test();

// The cross-instruction state of the FUSE core for ONE Z80Cpu: its register
// file, T-state counter, contention runtime and raster geometry. Defined in
// z80_cpu.cpp (it holds FUSE types, which this header must not name).
struct Z80CoreRuntime;

// Z80 CPU wrapper — backed by FUSE Z80 core (third_party/fuse-z80/)
//
// The FUSE core keeps its state in process globals, which the opcode macros
// name directly. They are a CACHE OF THE BOUND CPU: each Z80Cpu owns a saved
// copy (rt_), and the globals belong to whichever CPU last ran an entry point
// below (bind_()). A change of machine swaps the state; one machine running
// alone never pays more than a pointer compare per entry. The free z80_*
// functions above, and fuse_z80_tstates_ptr(), act on the BOUND CPU's state:
// code that drives one machine (the FUSE harness, single-machine tests) may
// use them, anything that may run a second machine goes through the members.
class Z80Cpu {
public:
    Z80Cpu(MemoryInterface& mem, IoInterface& io);
    ~Z80Cpu();
    Z80Cpu(const Z80Cpu&) = delete;
    Z80Cpu& operator=(const Z80Cpu&) = delete;

    /// This CPU's contention runtime, geometry, ULA origins and T-state unit
    /// (the z80_set_* functions above, bound to this CPU first).
    void set_contention_runtime(ContentionModel* cm, Mmu* mmu, MachineType machine_type);
    void set_frame_geometry(int tstates_per_line, int tstates_per_frame);
    void set_ula_counter_origins(int hc_origin, int vc_origin);
    void set_tstate_divisor(int divisor);
    /// This CPU's FUSE T-state counter. The reference is valid until another
    /// CPU's entry point runs: use it at once.
    uint32_t& tstates_ref() const;
    /// GH #634: running total of the contention stretch this CPU has added to its T-state counter (monotonic,
    /// wraps harmlessly: read it as a difference across execute()).
    uint32_t contention_total() const;
    /// GH #634: the stretch the CPU's own memory-cycle gate gives a bus clock that starts at FUSE time `ts` at
    /// `addr`; 0 where contention cannot fire. Used for DMA bus cycles. Binds this CPU first.
    uint8_t memory_contention_at(uint32_t ts, uint16_t addr) const;

    // hard=false = t80n soft-reset semantics (t80n.vhd:429-447 + empty
    // register-file reset branch at :1493-1498): PC/AF/AF'/I/R/IFF/IM reset,
    // SP=0xFFFF, BC/DE/HL/BC'/DE'/HL'/IX/IY PRESERVED. hard=true additionally
    // zeroes the register file (power-on-undefined model).
    void reset(bool hard = true);
    int  execute();   // execute one instruction; returns T-states used

    Z80Registers get_registers() const { return regs_; }
    /// A new PC starts a fresh instruction: it clears prefix_pending(); the same PC keeps it.
    void set_registers(const Z80Registers& r) {
        if (r.PC != regs_.PC) prefix_pending_ = 0;
        regs_ = r;
    }

    // G46(b) #102 investigation probe (env-gated via the caller; zero cost
    // when null). When set, execute() logs one CSV line per instruction
    // (pre-execute PC/opcode/registers) to this file. Intended for a narrow
    // frame window only (caller flips it on/off), never for a whole run —
    // per-instruction volume is too high to log unconditionally.
    void set_g46b_itrace(std::FILE* f) { g46b_itrace_file_ = f; }

    // Cheap read-only accessors (Task 27 C10): avoid a full Z80Registers
    // by-value copy on the per-instruction hot path when only the PC — or
    // a read-only view — is needed. get_registers() copies the whole
    // struct; these return the member directly.
    uint16_t pc() const { return regs_.PC; }
    const Z80Registers& registers() const { return regs_; }

    void request_interrupt(uint8_t vector);
    /// Request /INT with the exact window of instruction boundaries at which
    /// the T80 sees it low, on the FUSE T-state counter (see int_first_ts_).
    /// The CPU takes the interrupt at the first boundary `b` with
    /// `first_ts <= b <= last_ts` (and IFF1 set, no EI just executed); at a
    /// boundary before `first_ts` the request stays pending without being
    /// taken, and past `last_ts` it is dropped. The single-argument form
    /// above is `[now, now + 32/36]`, the pulse width counted from the
    /// boundary it is called at.
    void request_interrupt(uint8_t vector, int64_t first_ts, int64_t last_ts);
    /// Shift everything the interrupt decision compares with the FUSE
    /// counter by @p delta T-states, because the counter itself was moved
    /// back by @p delta (Emulator::rebase_fuse_tstates_(): every frame start,
    /// and a CPU-speed change): a pending request's window, and the
    /// EI-just-executed stamp (z80.interrupts_enabled_at) that blocks
    /// acceptance at the boundary straight after an EI (t80n.vhd:1768
    /// `SetEI = '0'`). A shift, even when the unit changes: the counter
    /// counts CPU T-states, and so does the pulse the window stands for
    /// (zxnext.vhd:2035-2044 counts CPU clock edges).
    void rebase_interrupt_window(int64_t delta);
    int64_t int_window_first_ts() const { return int_first_ts_; }
    int64_t int_window_last_ts() const  { return int_last_ts_; }
    void set_int_window_for_load(int64_t first_ts, int64_t last_ts) {
        int_first_ts_ = first_ts;
        int_last_ts_  = last_ts;
    }
    bool int_pending() const { return int_pending_; }
    bool nmi_pending() const { return nmi_pending_; }
    /// Withdraw a pending /INT request: the line it stood for went high
    /// without being acknowledged.
    void cancel_interrupt() { int_pending_ = false; }
    void request_nmi();
    bool is_halted() const { return regs_.halted; }
    /// A DD/FD M1 has run and its instruction has not ended (execute() cuts a run of DD/FD bytes
    /// longer than kMaxPrefixHops after a prefix M1): 0, 0xDD or 0xFD. It is the T80N's own state
    /// at that M1 boundary (Prefix = "11", t80n.vhd:513-520): PC is past the prefix, and neither
    /// INT nor NMI is accepted there (t80n.vhd:1765, :1768). Serialised in the binary stream and
    /// the .jns (a load refuses any other value); set_prefix_pending_for_load() is the loaders' door.
    uint8_t prefix_pending() const { return prefix_pending_; }
    void set_prefix_pending_for_load(uint8_t p) { prefix_pending_ = p; }
    bool stackless_retn_active() const { return stackless_retn_active_; }
    void set_stackless_retn_active_for_load(bool active) {
        stackless_retn_active_ = active;
    }

    // Pulse-mode INT-window machine-timing gate, per VHDL zxnext.vhd:2033:
    //   pulse_count_end <= pulse_count(5) and (machine_timing_48 or
    //                       machine_timing_p3 or pulse_count(2));
    // Translated: 48K and +3 release /INT after 32 CPU cycles (bit 5 alone);
    // 128K, Pentagon and Next-default require bit 5 AND bit 2 → 36 cycles.
    // Z80Cpu uses this to decide when a pending /INT pulse has elapsed and
    // must be discarded if the CPU never acknowledged it (e.g. interrupts
    // disabled inside an ISR). Defaults to true (32-cycle window) to
    // preserve the legacy behaviour for FUSE Z80 test runs that drive
    // Z80Cpu directly without an Emulator wiring this in.
    void set_machine_timing_48_or_p3(bool v) { machine_48_or_p3_ = v; }
    bool machine_timing_48_or_p3() const { return machine_48_or_p3_; }

    /// Core 3.03.03 experimental ops: decode `ED C7 n` as NEXTREG A,n. Off
    /// (the 3.02.03 behaviour: a 2-byte NOP) unless Emulator::init() sets it.
    /// Configuration, not saved state.
    void set_core30303_ops(bool v) { core30303_ops_ = v; }
    bool core30303_ops() const { return core30303_ops_; }

    // Public memory access for Z80N instruction implementations
    MemoryInterface& memory() { return mem_; }
    IoInterface& io() { return io_; }

    // There is deliberately NO contention callback here. Contention is not a
    // per-instruction hook: it is applied per BUS CYCLE inside z80_cpu.cpp,
    // where the four FUSE memory/IO callbacks and the three CORETEST in-opcode
    // overrides all call ContentionModel::contention_tick(). See the comment
    // block at the top of z80_cpu.cpp.

    // Callback fired BEFORE opcode fetch — used for DivMMC automap
    // (must activate memory overlay before the opcode read).
    std::function<void(uint16_t pc)> on_m1_prefetch;

    // Callback fired AFTER opcode fetch — used for RETI detection and IM2
    std::function<void(uint16_t pc, uint8_t opcode)> on_m1_cycle;

    // Callback fired at the Z80 interrupt-acknowledge M1 cycle. Models the
    // VHDL IM2 daisy-chain vector delivery (see im2_device.vhd:155 +
    // peripherals.vhd:134-144 + zxnext.vhd:1999). When set AND an interrupt
    // is being serviced, the returned byte is used as the IM2 vector byte
    // delivered to the CPU; when unset, behaviour falls back to the legacy
    // `request_interrupt(vector)` path (int_vector_ member).
    //
    // This is opt-in: when nullptr, execute() is byte-identical to the
    // pre-callback behaviour — critical for preserving FUSE Z80 test
    // compliance (1356/1356), since the FUSE suite does not install it.
    std::function<uint8_t()> on_int_ack;

    // Magic breakpoint callback: fired after ED FF or FD 00 executes (both are hardware two-byte
    // NOPs: they run first, then the hook). DD 01 is not a magic form: it is LD BC,nn.
    std::function<void(uint16_t pc)> on_magic_breakpoint;

    // esxdos shim hook. Fired when PC reaches $0008 (RST $08 destination).
    // Z80Cpu reads the DEFB byte at the caller's return address (the
    // esxdos function code, e.g. $9A = F_OPEN) and passes it to the
    // callback along with a mutable copy of the current registers. If the
    // callback returns true, the call is intercepted: PC is set to
    // (return_addr + 1) to skip the DEFB, SP is bumped past the pushed
    // return addr (the RST $08 push is rolled back), and the callback's
    // updated registers are committed. If false, $0008 executes normally.
    //
    // Use case: jnext loads NEX files without booting NextZXOS, so the
    // real esxdos firmware (DivMMC AUTOMAP RST $08 handler) is not in
    // memory. A program that calls esxdos_f_open etc. would otherwise jump
    // into 48K BASIC's ERROR handler and stall. Emulator::init() installs
    // the esxDOS stand-in here: armed for a directly loaded NEX, for
    // --esxdos-stub, and for the extended-NEX host bridge (see the
    // developer guide, 3.8 Media and loaders).
    std::function<bool(uint8_t defb_code, Z80Registers& regs)> on_esxdos_call;

    // Callback fired when an NMI is being serviced by the CPU. Receives the
    // PC value that will be pushed to stack as the NMI return address (i.e.
    // the post-HALT-fix PC, before fuse_z80_nmi() rewrites it to 0x0066).
    // Models the VHDL NR 0xC2/0xC3 capture window at zxnext.vhd:2050-2085 +
    // 6232-6236 (Z80N_command_s = NMIACK_LSB/MSB & cpu_wr_n='0'). Set by
    // Emulator::init() to latch NR 0xC2/0xC3 shadow registers (G88).
    std::function<void(uint16_t saved_pc)> on_nmi_servicing;

    // ZX Spectrum Next stackless-NMI bus substitution (NR 0xC0 bit 3).
    // The enable callback is sampled at NMI entry and before each following
    // instruction; clearing the bit abandons the shadow-return latch just as
    // zxnext.vhd clears z80_stackless_retn_en. The address callback supplies
    // the live C3:C2 value so an NMI handler may deliberately rewrite it.
    std::function<bool()> stackless_nmi_enabled;
    std::function<uint16_t()> stackless_nmi_return_address;

    /// Did the LAST execute() actually fetch an opcode at PC?
    ///
    /// execute() has three early returns that complete a CPU step WITHOUT
    /// reaching the opcode fetch: an accepted NMI, an accepted INT, and the
    /// esxdos shim (z80_cpu.cpp:639, :723, :813). A debugger hook that wants
    /// to read the executed instruction's bytes back out of memory must ask
    /// this first — in those three cases there is no such instruction, and
    /// reading at PC is a memory access the CPU never made, which is enough
    /// to fire a watchpoint or latch the floating bus.
    ///
    /// Inferring it from SP movement instead does NOT work, which is why this
    /// exists: NMI and INT push (SP down), but the esxdos shim deliberately
    /// fakes a return's SP delta (`r.SP = sp + 2`, :807) and is therefore
    /// indistinguishable from a real RET by arithmetic alone. Both were
    /// found by the independent review of GH #203, the second after the first
    /// had been "fixed" by an SP-shape test.
    ///
    /// Transient per-call state; deliberately not serialised.
    /// GH #584 - the last execute() resumed inside an instruction (a DD/FD run cut by the slot
    /// before it): it did not start one at PC. Stamped only on that path, so it costs the rest nothing.
    bool resumed_last_execute() const { return resumed_serial_ == execute_serial_; }
    bool fetched_opcode_last_execute() const { return slot_kind_ == SlotKind::Opcode; }

    /// GH #278 — WHICH kind of slot the last execute() was: an instruction
    /// (the opcode at PC was fetched; a slot may end inside an instruction, see prefix_pending()), an accepted INT, an accepted NMI, or
    /// neither (the esxdos shim; a slot that ran nothing). The call-stack
    /// tracker needs the INT/NMI answer to record an interrupt frame, and it
    /// cannot infer it from SP for the same reason fetched_opcode_last_execute()
    /// exists. Same storage as that answer: one byte per execute(), set where
    /// the bool used to be.
    enum class SlotKind : uint8_t { Other, Opcode, Int, Nmi };
    SlotKind last_slot_kind() const { return slot_kind_; }

    /// GH #265 — T-states the CPU has spent inside the execute() call now in
    /// progress, on the FUSE counter the bus cycles advance (so any
    /// contention or wait state already charged is included). 0 outside
    /// execute(). A port read handler runs inside fuse_z80_readport(), which
    /// has charged T1 of the I/O cycle before calling it, so there the I/O
    /// cycle began `tstates_into_instruction() - 1` T-states after the
    /// instruction did. The emulator's master clock only advances once
    /// execute() returns, so this is the only way to place a read at the
    /// point in the instruction where the hardware samples it.
    ///
    /// Transient per-call state; deliberately not serialised.
    uint32_t tstates_into_instruction() const;

    /// Serial number of the execute() call now in progress (or of the last
    /// one, between calls): incremented on every entry. Lets a caller tell
    /// whether state it recorded during an execute() belongs to the call
    /// still running. Transient; deliberately not serialised.
    uint64_t execute_serial() const { return execute_serial_; }

    /// GH #452 - the first opcode byte the last execute() fetched at PC (valid when
    /// last_slot_kind() == Opcode). A HALT repeat is a slot whose opcode was 0x76.
    /// The fetch buffer is shared by every Z80Cpu and is not swapped on a bind: this and
    /// last_m1_byte() are valid only until the next execute() of ANY Z80Cpu, so read them
    /// straight after this CPU's own execute().
    uint8_t last_opcode() const;

    /// GH #489 - the i-th M1 byte the last execute() fetched: 0 = the opcode, 1 = the byte after a
    /// CB/ED/DD/FD prefix (after a DD/FD chain, the next prefix or the opcode that ends it). 0xFF
    /// past the bytes fetched (an accepted INT, or a slot that fetched no opcode, has none).
    /// Read from the fetch buffer execute() fills anyway: no per-slot bookkeeping.
    uint8_t last_m1_byte(unsigned i) const;

    /// GH #452 - account `count` MORE HALT repeats after one the caller has just run for
    /// real, each costing `each` T-states, without executing them. What `count` further
    /// execute() calls on opcode 0x76 do to the CPU is exactly this: FUSE's HALT leaves
    /// PC on the opcode (`halted = 1; PC--`, opcodes_base.c), so every repeat re-fetches
    /// it and does `PC++; R++; Q = 0; halted = 1; PC--` (fuse_z80_core.c:269-273), plus its
    /// T-states and one execute() serial. PC, flags, IFFs and MEMPTR are untouched, and Q and
    /// iff2_read are already 0 after the real repeat. Precondition (checked by the caller):
    /// halted, last_slot_kind() == Opcode with last_opcode() == 0x76, no INT or NMI pending.
    void repeat_halt(uint32_t count, uint32_t each);

    /// GH #496 - everything one pass of a register-only loop could change in the CPU, except the
    /// 7-bit R counter (which every instruction advances): the registers and their shadows, the
    /// hidden MEMPTR / Q / IncDecZ latches, IFF1/IFF2/IM, `halted`, FUSE's iff2_read quirk flag
    /// and whether the EI grace is pending at this boundary. Two captures that compare equal mean the
    /// CPU is in the same state; with the same bytes fetched and the same values read, the next pass
    /// does what the last one did.
    struct LoopState {
        uint16_t af, bc, de, hl, af2, bc2, de2, hl2, ix, iy, sp, pc, memptr;
        uint8_t  i, r7, iff1, iff2, im, q, incdecz;
        bool     halted, ei_grace;
        int      iff2_read;
        auto tie_() const {
            return std::tie(af, bc, de, hl, af2, bc2, de2, hl2, ix, iy, sp, pc, memptr, i, r7, iff1, iff2, im,
                            q, incdecz, halted, ei_grace, iff2_read);
        }
        bool operator==(const LoopState& o) const { return tie_() == o.tie_(); }
    };
    LoopState capture_loop_state() const;
    /// The 7-bit R counter (bits 6:0 of R).
    uint8_t r_counter() const { return regs_.R & 0x7f; }

    /// GH #496 - account `count` MORE passes of a loop after one the caller has just run for real, each
    /// pass costing `each` T-states, executing `slots` instructions and advancing R by `dr` (mod 128).
    /// Precondition (proved by the caller): the pass left the CPU in the state it started in (see
    /// LoopState), so the only things `count` further passes change are the T-state counter, R and
    /// the execute() serial. Like repeat_halt(), it does not call sync_regs_from_fuse().
    void repeat_loop(uint32_t count, uint32_t each, uint32_t slots, uint32_t dr);
    bool executing() const { return executing_; }

    /// GH #265 follow-up — where clock @p io_clock (0..3: T1, the automatic
    /// wait, T2, T3) of the CURRENT I/O machine cycle begins, in T-states
    /// into the instruction, after the contention stretch charged at the
    /// start of that clock and of every clock before it (a stretch holds
    /// the CPU clock high, delaying that clock's falling edge). Only
    /// meaningful inside a port handler during execute(); 0 otherwise.
    uint32_t io_clock_into_instruction(unsigned io_clock) const;

    /// GH #635 - the same place as io_clock_into_instruction(), in CLK_CPU EDGES: with `stops_excluded` the
    /// 48K/128K clock-stop stretches charged before this I/O cycle are left out (the clock is gated by them,
    /// zxnext_top_issue2.vhd:1031, 1109), and the stretches of the cycle itself are not counted at all. Only
    /// meaningful inside a port handler during execute(); 0 otherwise.
    uint32_t io_edge_into_instruction(unsigned io_clock, bool stops_excluded) const;

    void save_state(class StateWriter& w) const;
    void load_state(class StateReader& r);

    /// GH #27 S3 — the ONE field list (design §9.2).
    ///
    /// Three of its fields are §9.5(3) — "values written relative to
    /// something the stream does not carry". They bind the `ser_*` scratch
    /// members below; `save_state` marshals INTO them and `load_state`
    /// marshals OUT of them, so the declaration stays one flat list and the
    /// conversion stays visible at exactly two places.
    void describe_state(jnext::save::StateDesc& d);

    /// GH #402 (review) - the two halves of the section 9.5(3) marshalling the binary
    /// stream does inside save_state()/load_state(), for the `.jns` walk, which
    /// calls describe_state() directly. Without them a `.jns` wrote whatever the
    /// scratch last held (a stale ei_grace, iff2_read and int_first_ts_rel) and
    /// restored the FUSE-only EI-grace stamp and iff2_read quirk flag from nothing.
    /// marshal_for_describe(): FUSE struct and counter -> scratch, before a write.
    /// apply_after_describe(): scratch -> FUSE struct, after a read.
    void marshal_for_describe() const;
    void apply_after_describe();

    /// V20R-CPU-NIT-02 — Test observable: count of `request_interrupt()`
    /// invocations since the last `reset_request_interrupt_count()`. Used
    /// by the V20R-CPU-NIT-02-NO-DOUBLE-STAMP regression to assert that a
    /// single ULA/LINE pulse produces exactly ONE CPU /INT stamp post-fix
    /// (pre-fix the legacy scheduler callback and the V20 falling-edge
    /// poll BOTH stamped the same pulse → 2 calls).
    uint32_t request_interrupt_count() const { return request_interrupt_count_; }
    void reset_request_interrupt_count() { request_interrupt_count_ = 0; }

private:
    /// Make this CPU's state the one in the core's globals (see the class
    /// comment). The test is the whole cost while one machine runs.
    void bind_() const { if (s_bound_ != this) bind_slow_(); }
    void bind_slow_() const;
    static const Z80Cpu* s_bound_;
    std::unique_ptr<Z80CoreRuntime> rt_;   // saved while another CPU is bound

    MemoryInterface& mem_;
    IoInterface&     io_;
    Z80Registers     regs_{};
    std::FILE*       g46b_itrace_file_ = nullptr;  // G46(b) #102 probe
    bool             nmi_pending_ = false;
    bool             int_pending_ = false;
    uint8_t          int_vector_  = 0xFF;
    // The boundaries, on the FUSE T-state counter, at which the pending
    // /INT is seen low: the T80 samples INT_n into INT_s on every CPU rising
    // edge (t80n.vhd:1664) and decides at the edge ending an
    // instruction with the INT_s taken one T-state earlier, at the start of
    // the instruction's last T-state (t80n.vhd:1742-1772). Signed: a frame
    // rebase can move a still-pending window below zero.
    int64_t          int_first_ts_ = 0;
    int64_t          int_last_ts_  = 0;
    // GH #27 S3 — §9.5(3) serialisation scratch. NOT machine state: these
    // hold the three values the stream carries that no member holds directly,
    // for the duration of one `describe_state` walk.
    //   ser_ei_grace_      0 when the EI grace is pending AT THIS boundary,
    //                      -1 otherwise — the FUSE `interrupts_enabled_at`
    //                      stamp made relative, since the T-state counter it
    //                      was stamped against is re-seeded, not restored.
    //   ser_iff2_read_     the FUSE `z80.iff2_read` quirk flag, which lives
    //                      only in the global struct and has no Z80Registers
    //                      mirror.
    //   ser_int_first_rel_ int_first_ts_ as a delta against that same
    //                      counter, in the u32 slot the single-stamp window
    //                      used.
    // `mutable` because `save_state` is const and marshals into them; nothing
    // else in the class reads or writes them.
    /// GH #339 - the M1 bytes of the instruction being executed (z80_cpu.cpp,
    /// s_fetch_buf): fetch the inner bytes of a prefix chain, each after the
    /// automap decode of its own M1, and read one back.
    void    fetch_prefix_chain_(uint16_t pc, uint8_t opcode);
    /// Most DD/FD hops one execute() walks (the M1 fetch buffer is sized for it).
    static constexpr int kMaxPrefixHops = 64;
    /// Run the redundant prefixes (a DD/FD followed by DD, FD or ED) at `pc` as one 4 T M1 each, as
    /// the T80N does (t80n.vhd:513-526), leaving `pc`/`opcode` at the byte that decides the
    /// instruction. Returns true when the run is cut after a prefix M1 (prefix_pending_ set, the
    /// slot is over).
    bool    strip_prefixes_(uint16_t& pc, uint8_t& opcode);
    uint8_t chain_byte_(uint16_t addr);

    mutable int32_t  ser_ei_grace_      = -1;
    mutable uint8_t  ser_iff2_read_     = 0;
    mutable uint32_t ser_int_first_rel_ = 0;
    /// V20R-CPU-NIT-02 — Test-observable monotonic counter of
    /// `request_interrupt()` invocations. Reset via the public
    /// `reset_request_interrupt_count()`. Not persisted in save/load.
    uint32_t         request_interrupt_count_ = 0;
    // Default true → 32-cycle /INT pulse window. Matches VHDL machine_timing_48 /
    // machine_timing_p3 branch (zxnext.vhd:2033). Emulator overrides this to
    // false for 128K / Pentagon / Next-default (36-cycle window). Default-true
    // preserves byte-identical FUSE Z80 test behaviour (1356/1356) for tests
    // that instantiate Z80Cpu without an Emulator.
    bool             machine_48_or_p3_ = true;
    bool             core30303_ops_ = false;
    // Set after a stackless NMI acknowledge and consumed by RETN (not RETI).
    // During the handler SP remains two below its entry value, exactly as
    // t80n's suppressed NMIACK writes dictate.
    bool             stackless_retn_active_ = false;
    // See prefix_pending().
    uint8_t          prefix_pending_ = 0;
    // Set by execute(): Opcode only once the opcode fetch at PC has actually
    // happened, Int / Nmi on an accepted interrupt. See last_slot_kind().
    SlotKind         slot_kind_ = SlotKind::Other;
    // GH #265 — true for the duration of execute(), with the FUSE tstates
    // value it started at. See tstates_into_instruction().
    bool             executing_ = false;
    uint32_t         exec_start_tstates_ = 0;
    uint32_t         exec_start_contention_ = 0;   // GH #635: contention_total() at the same point
    uint64_t         execute_serial_ = 0;
    uint64_t         resumed_serial_ = 0;   // execute_serial_ of the last slot that resumed a prefix
};
