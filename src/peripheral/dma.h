#pragma once
#include <cstdint>
#include <functional>

namespace jnext { namespace save { class StateDesc; } }

/// DMA controller — Z80-DMA compatible + ZXN short mode.
///
/// The ZX Next DMA supports two programming interfaces, both writing
/// to the same underlying transfer engine:
///   Port 0x6B: ZXN DMA mode (dma_mode=0) — same register protocol,
///              counter initializes to 0
///   Port 0x0B: Z80-DMA compatible mode (dma_mode=1) — same register
///              protocol, counter initializes to 0xFFFF (-1)
///
/// The register write protocol is sequential: bytes written to the DMA
/// port are parsed by a state machine that tracks which register group
/// and sub-byte is being written.
///
/// VHDL reference: device/dma.vhd + zxnext.vhd (integration, port decode)
///
/// Transfer modes (R4 bits 6:5):
///   00 = byte-at-a-time (one byte per enable)
///   01 = continuous (transfer entire block)
///   10 = burst (transfer with prescaler pauses)
///
/// Address modes per port (2 bits):
///   00 = decrement
///   01 = increment
///   10 or 11 = fixed
///
/// Register groups (base byte identification):
///   WR0: bit7=0, (bit1=1 or bit0=1)  — direction, port A addr, block length
///   WR1: bit7=0, bits[2:0]=100       — port A config (IO/mem, addr mode, timing)
///   WR2: bit7=0, bits[2:0]=000       — port B config (IO/mem, addr mode, timing)
///   WR3: bit7=1, bits[1:0]=00        — DMA enable, match/mask
///   WR4: bit7=1, bits[1:0]=01        — mode, port B addr, interrupts
///   WR5: bits[7:6]=10, bits[2:0]=010 — ready/wait, auto-restart
///   WR6: bit7=1, bits[1:0]=11        — commands (RESET, ENABLE, etc.)

class DebugState;

class Dma {
public:
    /// Address adjustment mode for source/destination.
    enum class AddrMode : uint8_t {
        DECREMENT = 0,
        INCREMENT = 1,
        FIXED     = 2
    };

    /// Transfer mode.
    enum class TransferMode : uint8_t {
        BYTE       = 0,   // one byte per enable
        CONTINUOUS = 1,   // entire block
        BURST      = 2    // with prescaler pauses
    };

    /// DMA transfer state.
    enum class State : uint8_t {
        IDLE,
        TRANSFERRING
    };

    Dma();

    void reset();

    /// Write a byte to the DMA port.
    /// @param val   data byte
    /// @param z80_compat  true if port 0x0B (Z80-DMA mode), false if port 0x6B (ZXN mode)
    void write(uint8_t val, bool z80_compat);

    /// Read from the DMA port — returns data according to the read sequence.
    /// @param z80_compat  true if port 0x0B, false if port 0x6B: a read latches
    ///                    the mode exactly as a write does (zxnext.vhd:1816-1817)
    uint8_t read(bool z80_compat);

    /// Execute a burst of transfers (called while DMA is active).
    /// @param max_bytes  maximum bytes to transfer this call
    /// @return actual number of bytes transferred
    int execute_burst(int max_bytes);

    /// Returns true when DMA is actively transferring (CPU should stall).
    /// VHDL dma.vhd:441-449: in burst mode, CPU bus is released during
    /// prescaler wait (CPU runs freely); in continuous/byte mode, bus
    /// stays held (CPU stalled even during prescaler wait).
    bool is_active() const {
        if (state_ != State::TRANSFERRING) return false;
        if (!in_waiting_cycles_) return true;
        // During prescaler wait: burst releases CPU, others don't
        return mode_ != 2;
    }

    /// Tick the burst prescaler wait counter by `cpu_clocks` CPU clocks at the
    /// current turbo_ (set_turbo). The emulator calls it each step with the
    /// step's CPU clocks and the effective CPU speed (zxnext.vhd:1776-1777).
    void tick_burst_wait(uint64_t cpu_clocks);

    // ── Callbacks ─────────────────────────────────────────────────────

    /// Memory read callback: addr -> byte
    std::function<uint8_t(uint16_t addr)> read_memory;

    /// Memory write callback: (addr, val)
    std::function<void(uint16_t addr, uint8_t val)> write_memory;

    /// I/O read callback: port -> byte
    std::function<uint8_t(uint16_t port)> read_io;

    /// I/O write callback: (port, val)
    std::function<void(uint16_t port, uint8_t val)> write_io;

    /// Fires when a transfer block completes (for IM2 DMA interrupt level).
    std::function<void()> on_interrupt;

    /// GH #106 — extra T-states charged per source MEMORY read cycle.
    /// VHDL zxnext.vhd:3171-3181: at cpu_speed="11" (28 MHz) every memory
    /// READ machine cycle whose target asserts sram_req or cpu_bank5_sched
    /// stretches +1 T-state for a CPU read — and during dma_holds_bus the bus signals
    /// (cpu_mreq_n/cpu_rd_n/cpu_a) are driven BY the DMA
    /// (zxnext.vhd:1828-1835), so DMA-driven read cycles take the same
    /// wait; it reaches the DMA via dma_wait_n <= z80_wait_n and spi_wait_n
    /// (zxnext.vhd:1839,1844). The emulator wires this to the same
    /// cpu_speed==3 gate + Mmu::sram_read_wait28() qualifier as the CPU
    /// path (GH #92); the gate is ContentionModel::sram_wait28_armed(),
    /// which is also false under --experimental-core-30303 (GH #631).
    /// Null (test harness default) = no extra wait.
    /// It reports whether the target raises the one-clock wait pulse; Dma
    /// applies it to 2-cycle reads only (the pulse is gone before a 3- or
    /// 4-cycle read checks it, dma.vhd:140-145, :337-342).
    /// Only source MEMORY reads consult it: I/O cycles assert IORQ, not
    /// MREQ (sram_memcycle needs cpu_mreq_n='0', zxnext.vhd:3144), and
    /// destination writes have cpu_rd_n='1' (zxnext.vhd:3175).
    std::function<uint8_t(uint16_t addr)> read_mem_wait_tstates;

    // ── zxnDDMA (GH #630, --experimental-core-30303) ───────────────────
    //
    // The zxnDMA plus the commands of the 26.11a card's zxnDDMA guide. Spec:
    // doc/design/ZXNDDMA-INTERIM-REQUIREMENTS.md (requirement IDs DDMA-*, open
    // points OP-*), standing in for new_dma.vhd until GH #632. Configuration,
    // like turbo_: set once by Emulator::init() from the config and NOT cleared
    // by reset(). Off = the 3.02.03 zxnDMA, byte for byte.
    void set_ddma_enabled(bool e) { ddma_enabled_ = e; }
    bool ddma_enabled() const { return ddma_enabled_; }

    /// Physical (SRAM) memory access: the 22-bit address {ext(5:0), addr16}.
    std::function<uint8_t(uint32_t phys)> read_phys;
    std::function<void(uint32_t phys, uint8_t val)> write_phys;

    /// 28 MHz wait of a physical read (a physical read is always an SRAM read,
    /// OP-15). Null = no wait.
    std::function<uint8_t()> phys_read_wait_tstates;

    /// Layer 2 state the X,Y form needs (NR 0x12, NR 0x13, NR 0x70 bits 5:4).
    struct Layer2XyInfo { uint8_t active_bank = 0; uint8_t shadow_bank = 0; uint8_t mode = 0; };
    std::function<Layer2XyInfo()> layer2_xy_info;

    uint8_t  ddma_flags() const { return ddma_flags_; }
    uint8_t  port_a_ext() const { return port_a_ext_; }
    uint8_t  port_b_ext() const { return port_b_ext_; }
    uint16_t row_length() const { return row_len_; }
    uint16_t row_count() const { return row_count_; }
    uint16_t port_a_stride() const { return stride_a_; }
    uint16_t port_b_stride() const { return stride_b_; }
    uint8_t  transparent_colour() const { return transparent_; }
    uint8_t  fill_value() const { return fill_; }
    /// GH #629: true while the transfer's source is a physical SRAM address (the zxnDDMA physical flag on a
    /// memory port). Physical mode bypasses the MMU (DDMA-P-03) and `mem_contend` derives from the MMU page of
    /// cpu_a(15:13) (zxnext.vhd:2952-2959, :4489-4493), so no ULA contention is applied to such a cycle, nor to
    /// the held-bus idle clock that addresses it (KNOWN DIVERGENCE, see OP-24).
    bool src_is_physical() const {
        return ddma_enabled_ && (active_flags_ & kFlagPhysical) && !(dir_a_to_b_ ? port_a_is_io_ : port_b_is_io_);
    }

    /// Kind of one DMA bus cycle, for bus_cycle_contention.
    enum class BusCycle : uint8_t { Memory, Io, IoWrite /* bus_cycle_wait only: an I/O write cycle */ };

    /// The stretch of one DMA bus cycle, in CPU clocks: `lead` before the strobe acts (the clock-1 stretch),
    /// `tail` after it.
    struct BusStretch {
        uint8_t lead = 0;
        uint8_t tail = 0;
        uint8_t last = 0;   ///< the stretch held on the cycle's LAST clock (for the read's sample time)
        bool    stop = false;  ///< GH #635: a clock STOP (48K/128K), not a WAIT: CLK_CPU has no edges in it
    };

    /// GH #634 - ULA contention of one DMA bus cycle of `clocks` base clocks that starts `at` CPU clocks into the
    /// burst (zxula.vhd:587-600; dma.vhd:140-155, :307-379): 48K/128K clock stop on the first clock of a memory
    /// cycle, on every clock of an I/O cycle whose page (not port) is contended; +3 WAIT on the last base clock of a
    /// memory cycle. Null (bare-class tests) = no contention.
    std::function<BusStretch(uint16_t addr, BusCycle kind, uint8_t clocks, uint32_t at)> bus_cycle_contention;

    /// GH #635 - the SPI master's wait (dma_wait_n <= z80_wait_n and spi_wait_n, zxnext.vhd:1844) holds EVERY DMA
    /// cycle until a running exchange reaches state_last_d, and a strobe on port 0xEB itself runs one or two
    /// exchanges (spi_master.vhd:82, 94-97, 177). Times are CLK_CPU edges counted from the start of the slot, clock
    /// stops excluded (last_burst_tstates() minus the stops): `start` is the cycle's first edge, `natural_end` the
    /// edge it ends at without the SPI. Returns the edge it ends at, never before `natural_end`; the extra clocks
    /// are WAIT clocks (in last_burst_tstates(), not in last_burst_contention_tstates()). Null = no SPI wait.
    std::function<int32_t(uint16_t addr, BusCycle kind, int32_t start, int32_t natural_end)> bus_cycle_wait;

    // ── Accessors for debug / testing ─────────────────────────────────

    State       state() const { return state_; }
    /// GH #452 - nothing to arbitrate and no prescaler wait: the burst prescaler timer
    /// then only counts, linearly (tick_burst_wait()), so a HALT repeat batch may span it.
    bool        idle_for_batch() const { return state_ == State::IDLE && !in_waiting_cycles_; }
    /// GH #452 stage 4 - waiting out the burst prescaler after a byte with the gate still closed: every
    /// execute_burst() returns 0 untouched (it zeroes a scratch field) and tick_burst_wait() only adds, so a HALT
    /// repeat batch may span it up to cycles_to_prescaler_gate() - 1. No mode_ test: in the other modes the
    /// wait keeps the bus, so no CPU repeat runs and no batch can start.
    bool        burst_wait_quiescent() const {
        return state_ == State::TRANSFERRING && in_waiting_cycles_ && prescaler_wait_active();
    }
    /// Master cycles until the gate opens (dma_timer_hi9() reaching the prescaler, dma.vhd:424, :451):
    /// the timer counts one per master cycle at every speed, where no clock-stop contention applies, which is where
    /// the HALT and poll batches run (they refuse contended pages / contention_possible(), emulator.cpp). At least 1
    /// while burst_wait_quiescent().
    uint32_t    cycles_to_prescaler_gate() const {
        return 32u * port_b_prescaler_ - dma_timer_s_;
    }
    uint16_t    src_addr() const { return src_; }
    uint16_t    dst_addr() const { return dst_; }
    uint16_t    counter() const { return counter_; }

    // ── GH #276 B2 §4.3 — the three DMA event sites ─────────────────────
    //
    // TWO arming flags, not one, because §4.3 makes `Byte` arming a PER-ENGINE
    // COST that must be separable: `Start` / `End` fire once per transfer and
    // are negligible, while `Byte` costs one predicated branch per transferred
    // byte. A subscription to one must not make the other's site pay.
    void set_debug_state(DebugState* ds) { debug_state_ = ds; }
    /// ONE FLAG PER SUB-KIND, for the same reason as `Copper::set_events_armed`:
    /// a `Byte`-only subscriber must not accumulate `Start`/`End` entries, and
    /// vice versa.
    void set_events_armed(bool start, bool per_byte, bool end) {
        start_events_armed_ = start;
        byte_events_armed_  = per_byte;
        end_events_armed_   = end;
    }
    bool start_events_armed() const { return start_events_armed_; }
    bool end_events_armed() const { return end_events_armed_; }
    bool byte_events_armed() const { return byte_events_armed_; }
    bool events_armed() const { return start_events_armed_ || end_events_armed_; }
    /// GH #537 (INS-25): the fields the debugger's dma_state() needs that have no accessor. Inline, const,
    /// no data member: nothing in the core calls it.
    struct DebugView { uint8_t prescaler = 0; bool port_a_io = false, port_b_io = false; };
    DebugView debug_view() const { return {port_b_prescaler_, port_a_is_io_, port_b_is_io_}; }
    uint16_t    block_length() const { return block_len_; }
    bool        dir_a_to_b() const { return dir_a_to_b_; }
    AddrMode    src_addr_mode() const;
    AddrMode    dst_addr_mode() const;
    TransferMode transfer_mode() const { return static_cast<TransferMode>(mode_); }

    /// R1 port A timing byte (2-bit value: 00/01/10/11).
    /// VHDL: R1_portA_timming_byte_s (dma.vhd:88).
    uint8_t     port_a_timing() const { return port_a_timing_; }

    /// R2 port B timing byte (2-bit value: 00/01/10/11).
    /// VHDL: R2_portB_timming_byte_s (dma.vhd:100).
    uint8_t     port_b_timing() const { return port_b_timing_; }

    /// Number of read cycles configured for the current transfer direction.
    /// Source side: A->B uses R1 (port_a_timing_); B->A uses R2 (port_b_timing_).
    /// Cycle count mapping: 00->4, 01->3, 10->2, 11->4 (VHDL dma.vhd:311-325).
    uint8_t     read_cycles()  const;

    /// Number of write cycles configured for the current transfer direction.
    /// Dest side: A->B uses R2 (port_b_timing_); B->A uses R1 (port_a_timing_).
    /// Cycle count mapping: 00->4, 01->3, 10->2, 11->4 (VHDL dma.vhd:363-377).
    uint8_t     write_cycles() const;

    // CPU-speed input (matches VHDL turbo_i: 00=3.5MHz, 01=7MHz, 10=14MHz, 11=28MHz).
    // Default 0 (3.5MHz) at reset.  NOTE: this is an input signal, not reset by soft reset.
    void    set_turbo(uint8_t t)   { turbo_ = t & 0x03; }
    uint8_t turbo() const          { return turbo_; }

    /// GH #106 — read-wait T-states accumulated by the LAST execute_burst()
    /// call (sum of the read_mem_wait_tstates actually applied: 2-cycle memory reads).
    /// Reset at the top of every execute_burst(); consumed by the caller in
    /// the same step, so it is transient and NOT part of the save state.
    uint32_t last_burst_read_wait_tstates() const {
        return last_burst_read_wait_tstates_;
    }

    /// The CPU clocks the LAST execute_burst() took: per byte the read cycles
    /// (+1 when the 28 MHz SRAM wait stretches a 2-cycle read) plus the write
    /// cycles (dma.vhd:307-342, :359-405; zxnext.vhd:3161-3181). Running while
    /// the burst executes: inside a write callback it holds every earlier byte
    /// plus this byte's read, i.e. the start of this byte's write cycle.
    /// Emulator::step_one_instruction() charges it and the tape-out capture
    /// times each transfer by it. Transient, NOT part of the save state.
    uint32_t last_burst_tstates() const { return last_burst_tstates_; }

    /// GH #634 - the part of last_burst_tstates() that is 48K/128K/+3 contention stretch (lead + tail of every
    /// cycle). Transient, NOT part of the save state.
    uint32_t last_burst_contention_tstates() const { return last_burst_contention_tstates_; }

    /// GH #634 - true for exactly the duration of an I/O source read callback (read_io). While it is true,
    /// read_latch_clock() / read_reload_clock() are the CPU clocks into the burst (0-based) of the clock in which
    /// the DMA takes the byte (dma_d_n_s, the last CLK_CPU falling edge of the read cycle, dma.vhd:163-170) and of
    /// the clock before it, skipping that clock's stretch: the edge a register reloaded on falling edges last
    /// loaded on. Transient, NOT part of the save state.
    bool     in_io_read() const { return in_io_read_; }
    uint32_t read_latch_clock() const { return read_latch_clock_; }
    uint32_t read_reload_clock() const { return read_reload_clock_; }

    /// GH #634 (N3) - true for exactly the duration of an I/O destination write callback (write_io). While it is
    /// true, write_strobe_clock() is the CPU clock into the burst (0-based) of the write cycle's first clock after
    /// its stretch: the falling edge in it is where WR and IORQ fall (dma.vhd:149-155), so a device registers the
    /// write on the CLK_28 edge after. Transient, NOT part of the save state.
    bool     in_io_write() const { return in_io_write_; }
    uint32_t write_strobe_clock() const { return write_strobe_clock_; }

    /// GH #635 - while in_io_read() or in_io_write(): the cycle's first CLK_CPU edge (clock stops excluded), the
    /// `start` bus_cycle_wait was given. Transient, NOT part of the save state.
    int32_t  io_cycle_edge() const { return io_cycle_edge_; }
    /// The same cycle's natural end (the `natural_end` bus_cycle_wait was given), in the same edges.
    int32_t  io_cycle_natural() const { return io_cycle_natural_; }

    // DMA_timer_s — 14-bit prescaler counter.  Exposed for test observation.
    uint16_t dma_timer() const     { return dma_timer_s_; }

    // Top 9 bits (bits 13..5) used in prescaler comparison.
    uint16_t dma_timer_hi9() const { return (dma_timer_s_ >> 5) & 0x1FF; }

    // ── Bus arbitration (VHDL dma.vhd:267-302, zxnext.vhd dma_holds_bus) ──
    //
    // Active-low signals mirror the VHDL ports; all "accessor" methods
    // return the latched value of the corresponding VHDL signal.  Inputs
    // default to values that let START_DMA -> TRANSFER auto-advance so
    // tests which do not exercise arbitration see no change in behaviour.

    /// cpu_busreq_n_o (VHDL dma.vhd:194).  True = deasserted (idle or deferred),
    /// false = asserted (DMA wants the bus).
    bool cpu_busreq_n() const { return cpu_busreq_n_; }

    /// cpu_bao_n (daisy-chain pass-through out).  Tracks cpu_bai_n_ when the
    /// DMA is idle/deferred; driven high while the DMA owns the bus.
    bool cpu_bao_n() const { return cpu_bao_n_; }

    /// True when the DMA currently holds the bus (bus granted + transferring).
    /// Mirrors zxnext.vhd `dma_holds_bus <= not cpu_busak_n`.
    bool dma_holds_bus() const;

    // Bus-arbitration inputs (all active-low, mirroring VHDL ports).
    void set_cpu_bai_n(bool v)     { cpu_bai_n_    = v; }
    void set_bus_busreq_n(bool v)  { bus_busreq_n_ = v; }
    void set_dma_delay(bool v)     { dma_delay_    = v; }
    void set_daisy_busy(bool v)    { daisy_busy_   = v; }

    void save_state(class StateWriter& w) const;
    void load_state(class StateReader& r);

    /// GH #27 S5 — the ONE field list (design §9.2). `save_state` /
    /// `load_state` are both a walk of this declaration, so the rewind
    /// stream and a `.jns` cannot disagree about which fields exist.
    void describe_state(jnext::save::StateDesc& d);

private:
    // ── Register write state machine ──────────────────────────────────

    /// States for the sequential register write protocol (from VHDL reg_wr_seq_t).
    enum class WrSeq : uint8_t {
        IDLE,
        R0_BYTE_0, R0_BYTE_1, R0_BYTE_2, R0_BYTE_3,
        R1_BYTE_0, R1_BYTE_1,
        R2_BYTE_0, R2_BYTE_1,
        R3_BYTE_0, R3_BYTE_1,
        R4_BYTE_0, R4_BYTE_1,
        R6_BYTE_0,
        R4_BYTE_2   // dma.vhd:608-609: no handler (:891), only reset leaves it
    };

    /// States for the sequential register read protocol (from VHDL reg_rd_seq_t).
    enum class RdSeq : uint8_t {
        STATUS,
        COUNTER_LO, COUNTER_HI,
        PORT_A_LO, PORT_A_HI,
        PORT_B_LO, PORT_B_HI
    };

    /// Advance read sequence to the next field based on R6 read mask.
    /// @param after_bit  skip bits below this position when searching
    void advance_read_seq(int after_bit);

    /// Process R6 command byte (RESET, ENABLE, DISABLE, LOAD, etc.).
    void process_r6_command(uint8_t val);

    /// Perform the LOAD command: set src/dst from port A/B addresses per direction.
    void cmd_load();

    /// src/dst from the start registers and the counter from the mode — the
    /// part LOAD and FINISH_DMA's auto-restart share (dma.vhd:656-668, :473-486).
    void reload_addresses_and_counter_();

    /// FINISH_DMA (dma.vhd:466-491): end-of-block status, the End event, then
    /// the auto-restart reload or IDLE.
    void finish_block_();

    /// Enter IDLE (dma.vhd:260-265), clearing status_atleastone as IDLE does.
    void go_idle_();

    /// Advance the bus-arbitration FSM one tick (VHDL dma.vhd:260-305).
    /// Called at the top of execute_burst to resolve START_DMA -> WAITING_ACK
    /// -> TRANSFER transitions and to re-acquire the bus on WAITING_CYCLES exit.
    void tick_arbitration();

    // ── Bus-arbitration phase FSM (VHDL dma_seq_t) ───────────────────
    //
    // Mirrors dma.vhd:107 dma_seq_t but collapses the three per-byte
    // TRANSFERING_* sub-states and the FINISH_DMA state into Phase::TRANSFER
    // (and Phase::IDLE) since those are not observable via this class.
    enum class Phase : uint8_t {
        IDLE,            // dma.vhd IDLE  (cpu_busreq_n=1, not transferring)
        START_DMA,       // requesting bus, checking defer conditions
        WAITING_ACK,     // busreq asserted, waiting for CPU to ack via bai_n=0
        TRANSFER,        // DMA owns the bus, moving bytes
        WAITING_CYCLES   // burst-mode prescaler wait with bus released
    };

    // ── zxnDDMA registers and working state (GH #630) ─────────────────
    //
    // Mode flags of `$DF` (DDMA-F-*): bit 0 physical, 1 2D, 2 transparent, 3 fill,
    // 4 Layer 2 X,Y, 5 hidden screen. Bits 7:6 are not kept (OP-06).
    static constexpr uint8_t kFlagPhysical = 0x01;
    static constexpr uint8_t kFlagTwoD     = 0x02;
    static constexpr uint8_t kFlagTransp   = 0x04;
    static constexpr uint8_t kFlagFill     = 0x08;
    static constexpr uint8_t kFlagXy       = 0x10;
    static constexpr uint8_t kFlagHidden   = 0x20;

    /// Follow bytes of the zxnDDMA commands (its own sequencer, exclusive with
    /// WrSeq: only one of the two is ever non-idle).
    enum class DdmaSeq : uint8_t {
        IDLE,
        EXT_A, EXT_B, FLAGS, X_LO, X_HI, Y,
        ROWLEN_LO, ROWLEN_HI, ROWS_LO, ROWS_HI,
        STRA_LO, STRA_HI, STRB_LO, STRB_HI,
        TRANSP, FILL
    };

    bool     ddma_enabled_ = false;       // configuration: not cleared by reset()
    uint8_t  ddma_flags_   = 0;           // `$DF` register (bits 5:0)
    uint8_t  active_flags_ = 0;           // flags latched at enable (OP-23)
    uint8_t  port_a_ext_   = 0;           // `$D7`
    uint8_t  port_b_ext_   = 0;           // `$DB`
    uint16_t row_len_      = 0;           // `$E3`
    uint16_t row_count_    = 0;           // `$E7`
    uint16_t stride_a_     = 0;           // `$EB`
    uint16_t stride_b_     = 0;           // `$EF` (256 after an X,Y form)
    uint8_t  transparent_  = 0;           // `$F3`
    uint8_t  fill_         = 0;           // `$F7`
    uint8_t  src_ext_      = 0;           // extended byte of the working addresses
    uint8_t  dst_ext_      = 0;
    uint32_t src_row_      = 0;           // 24-bit start of the current row
    uint32_t dst_row_      = 0;
    uint16_t row_pos_      = 0;           // byte within the row
    uint16_t row_idx_      = 0;           // rows completed
    DdmaSeq  ddma_seq_     = DdmaSeq::IDLE;
    uint16_t ddma_cmd_x_   = 0;           // X while the Y byte is pending

    /// The zxnDDMA transfer loop: the default loop's per-byte order plus
    /// physical addressing, 2D, transparency and fill. Entered only with the
    /// option on and non-zero active flags.
    int  execute_burst_ddma_(int max_bytes);
    bool decode_ddma_command_(uint8_t val);
    void ddma_follow_(uint8_t val);
    void ddma_compute_xy_(uint16_t x, uint8_t y);
    bool block_done_() const;
    void latch_ddma_flags_() { active_flags_ = ddma_enabled_ ? ddma_flags_ : 0; }

    // ── DMA registers (matching VHDL signal names) ────────────────────

    // R0: direction + port A start address + block length
    bool     dir_a_to_b_ = true;          // R0_dir_AtoB_s: 1=A->B, 0=B->A
    uint16_t port_a_addr_ = 0;            // R0_start_addr_port_A_s
    uint16_t block_len_ = 0;              // R0_block_len_s

    // R1: port A configuration
    bool     port_a_is_io_ = false;       // R1_portAisIO_s
    uint8_t  port_a_addr_mode_ = 1;       // R1_portA_addrMode_s (00=dec, 01=inc, 10/11=fixed)
    uint8_t  port_a_timing_ = 1;          // R1_portA_timming_byte_s (cycle count)

    // R2: port B configuration
    bool     port_b_is_io_ = false;       // R2_portBisIO_s
    uint8_t  port_b_addr_mode_ = 1;       // R2_portB_addrMode_s
    uint8_t  port_b_timing_ = 1;          // R2_portB_timming_byte_s
    uint8_t  port_b_prescaler_ = 0;       // R2_portB_preescaler_s

    // R3: DMA enable
    bool     dma_en_ = false;             // R3_dma_en_s

    // R4: mode + port B start address
    uint8_t  mode_ = 1;                   // R4_mode_s (00=byte, 01=continuous, 10=burst)
    uint16_t port_b_addr_ = 0;            // R4_start_addr_port_B_s

    // R5: auto-restart, CE/WAIT
    bool     ce_wait_ = false;            // R5_ce_wait_s
    bool     auto_restart_ = false;       // R5_auto_restart_s

    // R6: read mask
    uint8_t  read_mask_ = 0x7F;           // R6_read_mask_s

    // ── Transfer state ────────────────────────────────────────────────

    State    state_ = State::IDLE;
    uint16_t src_ = 0;                    // current source address (dma_src_s)
    uint16_t dst_ = 0;                    // current destination address (dma_dest_s)
    uint16_t counter_ = 0;               // bytes transferred counter (dma_counter_s)

    // ── Status bits ───────────────────────────────────────────────────

    bool     status_at_least_one_ = false;   // status_atleastone
    bool     status_end_of_block_ = false;   // !status_endofblock_n (inverted for clarity)

    // Cycle-accurate DMA_timer_s (VHDL dma.vhd:129 — 14 bits).  Driven by
    // tick_burst_wait() and reset on entering TRANSFERING_READ_1 (VHDL :309).
    uint16_t dma_timer_s_ = 0;

    // Latched CPU-speed input (VHDL turbo_i).  00=3.5MHz → +8/clk,
    // 01=7MHz → +4/clk, 10=14MHz → +2/clk, 11=28MHz → +1/clk (VHDL :249-255).
    uint8_t  turbo_ = 0;

    // Mirrors the VHDL WAITING_CYCLES state (dma.vhd:439-464).  Set true
    // after a byte transfer when the prescaler gate trips; cleared when
    // the gate opens and the next byte is read.  Without this flag, the
    // first execute_burst() call after DMA enable would see timer=0 vs
    // prescaler>0 and bail out *before* transferring the first byte —
    // but the VHDL state machine reaches WAITING_CYCLES only after one
    // byte has traversed TRANSFERING_READ_1..TRANSFERING_WRITE_4.
    bool     in_waiting_cycles_ = false;

    // GH #106 — per-burst accumulator for the 28 MHz SRAM read wait
    // (see read_mem_wait_tstates above). Transient: reset by every
    // execute_burst() call and consumed by the caller in the same
    // emulator step — deliberately NOT serialized in save_state().
    uint32_t last_burst_read_wait_tstates_ = 0;
    // CPU clocks of the last burst (see last_burst_tstates()); transient,
    // NOT serialized.
    uint32_t last_burst_tstates_ = 0;
    // Stretch part of last_burst_tstates_ (see last_burst_contention_tstates()); transient, not serialised.
    uint32_t last_burst_contention_tstates_ = 0;
    uint32_t last_burst_stop_tstates_ = 0;   // GH #635: the stops among the above (BusStretch::stop)
    int32_t  io_cycle_edge_ = 0;
    int32_t  io_cycle_natural_ = 0;
    // See in_io_read(); transient, not serialised.
    bool     in_io_read_ = false;
    uint32_t read_latch_clock_ = 0;
    uint32_t read_reload_clock_ = 0;
    // See in_io_write(); transient, not serialised.
    bool     in_io_write_ = false;
    uint32_t write_strobe_clock_ = 0;

    // VHDL dma.vhd:424 / :451 wait gate:
    //   R2_portB_preescaler_s > 0 AND ('0' & preescaler) > DMA_timer_s(13:5)
    // When true, the DMA is paused waiting for the prescaler to expire.
    bool prescaler_wait_active() const {
        return port_b_prescaler_ > 0 &&
               static_cast<uint16_t>(port_b_prescaler_) > dma_timer_hi9();
    }

    // ── Write/read state machine ──────────────────────────────────────

    WrSeq    wr_seq_ = WrSeq::IDLE;
    RdSeq    rd_seq_ = RdSeq::STATUS;
    uint8_t  reg_temp_ = 0;              // stores base register byte for sub-byte sequencing
    bool     z80_compat_ = false;        // current DMA mode (latched on each port access)

    // ── Bus arbitration state (VHDL dma.vhd:107, 194, 211-305) ────────
    //
    // Outputs (active-low) — reflect the VHDL signals of the same name.
    // Inputs default to values that permit START_DMA -> TRANSFER to auto-
    // advance in a single execute_burst() call; tests that wish to
    // exercise deferral drive them explicitly via the setters above.

    Phase    phase_          = Phase::IDLE;
    bool     cpu_busreq_n_   = true;    // output: deasserted at reset
    bool     cpu_bao_n_      = true;    // output: cpu_bao_n <= cpu_bai_n (dma.vhd:226)
    bool     cpu_bai_n_      = false;   // input:  bus already ack'd by default
    bool     bus_busreq_n_   = true;    // input:  no downstream bus request
    bool     dma_delay_      = false;   // input:  IM2 DMA not delaying
    bool     daisy_busy_     = false;   // input:  daisy-chain not busy

    // APPENDED (GH #276 B2) — host-side debugger wiring, not machine state.
    DebugState* debug_state_        = nullptr;
    bool        start_events_armed_ = false;
    bool        end_events_armed_   = false;
    bool        byte_events_armed_  = false;

    /// §4.3 `Dma{Start}` — ONE definition: `phase_` enters `START_DMA` while
    /// `state_ == TRANSFERRING`, which is the R6 `0x87` enable, the R3 `dma_en`
    /// path and the auto-restart alike (the restart's address reload is not a
    /// transition).
    ///
    /// The two OTHER assignments of `phase_ = START_DMA` in the .cpp are
    /// deliberately NOT starts: one is a mid-transfer bus release when
    /// `bus_busreq_n_` is asserted, the other is byte mode's per-byte loop back
    /// through START_DMA (VHDL dma.vhd:451-460). Both happen inside a block that
    /// has already started, so latching them would report a Start per byte.
    void latch_start_();
    void latch_end_();
    void latch_byte_(uint16_t src, uint16_t dst, uint8_t val,
                     bool is_io_src, bool is_io_dst);
};
