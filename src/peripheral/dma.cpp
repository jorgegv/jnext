#include "peripheral/dma.h"
#include "debug/debug_state.h"
#include "debug/event_table.h"
#include "core/log.h"
#include "core/saveable.h"
#include "save/state_desc.h"
#include "save/state_desc_bin.h"

namespace {

// Enum name tables (design §6.2, §9.4). The binary encoding stays the u8
// ordinal the stream has always carried; the NAME is what a `.jns` writes, so
// renumbering any of these four FSMs becomes a visible schema diff rather
// than a silent re-interpretation of old files.
const char* const kStateNameArr[] = {
    "idle",          // Dma::State::IDLE (dma.h:56)
    "transferring",  // Dma::State::TRANSFERRING
};
const jnext::save::EnumNames kStateNames{
    kStateNameArr, sizeof(kStateNameArr) / sizeof(kStateNameArr[0])};

// Dma::WrSeq (dma.h:206) — VHDL reg_wr_seq_t, device/dma.vhd.
const char* const kWrSeqNameArr[] = {
    "idle",
    "r0_byte_0", "r0_byte_1", "r0_byte_2", "r0_byte_3",
    "r1_byte_0", "r1_byte_1",
    "r2_byte_0", "r2_byte_1",
    "r3_byte_0", "r3_byte_1",
    "r4_byte_0", "r4_byte_1",
    "r6_byte_0",
    "r4_byte_2",
};
const jnext::save::EnumNames kWrSeqNames{
    kWrSeqNameArr, sizeof(kWrSeqNameArr) / sizeof(kWrSeqNameArr[0])};

// Dma::DdmaSeq — the zxnDDMA follow-byte sequencer (GH #630), serialised only
// with the option on (its own enum: WrSeq stays the 3.02.03 one).
const char* const kDdmaSeqNameArr[] = {
    "idle",
    "ext_a", "ext_b", "flags", "x_lo", "x_hi", "y",
    "rowlen_lo", "rowlen_hi", "rows_lo", "rows_hi",
    "stra_lo", "stra_hi", "strb_lo", "strb_hi",
    "transp", "fill",
};
const jnext::save::EnumNames kDdmaSeqNames{
    kDdmaSeqNameArr, sizeof(kDdmaSeqNameArr) / sizeof(kDdmaSeqNameArr[0])};

// Dma::RdSeq (dma.h:217) — VHDL reg_rd_seq_t.
const char* const kRdSeqNameArr[] = {
    "status",
    "counter_lo", "counter_hi",
    "port_a_lo", "port_a_hi",
    "port_b_lo", "port_b_hi",
};
const jnext::save::EnumNames kRdSeqNames{
    kRdSeqNameArr, sizeof(kRdSeqNameArr) / sizeof(kRdSeqNameArr[0])};

// Dma::Phase (dma.h:244) — the bus-arbitration FSM of device/dma.vhd.
const char* const kPhaseNameArr[] = {
    "idle",            // Phase::IDLE
    "start_dma",       // Phase::START_DMA
    "waiting_ack",     // Phase::WAITING_ACK
    "transfer",        // Phase::TRANSFER
    "waiting_cycles",  // Phase::WAITING_CYCLES
};
const jnext::save::EnumNames kPhaseNames{
    kPhaseNameArr, sizeof(kPhaseNameArr) / sizeof(kPhaseNameArr[0])};

}  // namespace

// ─── DMA logger ──────────────────────────────────────────────────────

static std::shared_ptr<spdlog::logger>& dma_log() {
    static auto l = [] {
        auto existing = spdlog::get("dma");
        if (existing) return existing;
        auto logger = spdlog::stderr_color_mt("dma");
        logger->set_pattern("[%H:%M:%S.%e] [%n] [%^%l%$] %v");
        return logger;
    }();
    return l;
}

// ─── Dma implementation ──────────────────────────────────────────────

Dma::Dma() {
    reset();
}

void Dma::reset() {
    state_ = State::IDLE;

    src_ = 0;
    dst_ = 0;
    counter_ = 0;

    dir_a_to_b_ = true;
    port_a_addr_ = 0;
    block_len_ = 0;

    port_a_is_io_ = false;
    port_a_addr_mode_ = 1;  // increment
    port_a_timing_ = 1;     // 3-cycle default

    port_b_is_io_ = false;
    port_b_addr_mode_ = 1;
    port_b_timing_ = 1;
    port_b_prescaler_ = 0;

    dma_en_ = false;
    mode_ = 1;  // continuous
    port_b_addr_ = 0;

    ce_wait_ = false;
    auto_restart_ = false;
    read_mask_ = 0x7F;

    status_at_least_one_ = false;
    status_end_of_block_ = false;

    // VHDL dma.vhd:231 — DMA_timer_s cleared on reset.
    // turbo_ is NOT reset: it's a hardware input (VHDL :211-246 reset block
    // does not assign turbo_i).
    dma_timer_s_ = 0;
    in_waiting_cycles_ = false;

    wr_seq_ = WrSeq::IDLE;
    rd_seq_ = RdSeq::STATUS;
    reg_temp_ = 0;
    z80_compat_ = false;

    // zxnDDMA (DDMA-R-04, OP-12): a machine reset leaves every new register and
    // working field as `$C3` does. ddma_enabled_ is configuration and stays.
    ddma_flags_ = 0;
    active_flags_ = 0;
    port_a_ext_ = 0;
    port_b_ext_ = 0;
    row_len_ = 0;
    row_count_ = 0;
    stride_a_ = 0;
    stride_b_ = 0;
    transparent_ = 0;
    fill_ = 0;
    src_ext_ = 0;
    dst_ext_ = 0;
    src_row_ = 0;
    dst_row_ = 0;
    row_pos_ = 0;
    row_idx_ = 0;
    ddma_seq_ = DdmaSeq::IDLE;
    ddma_cmd_x_ = 0;

    // Bus arbitration: VHDL dma.vhd:211-246 reset defaults.
    //   cpu_busreq_n_s <= '1'  (deasserted)
    //   cpu_bao_n <= cpu_bai_n (pass-through)
    phase_         = Phase::IDLE;
    cpu_busreq_n_  = true;
    cpu_bai_n_     = false;      // assume bus acknowledged (no external peer)
    cpu_bao_n_     = cpu_bai_n_; // pass-through
    bus_busreq_n_  = true;
    dma_delay_     = false;
    daisy_busy_    = false;

    dma_log()->debug("DMA reset");
}

// ─── Bus arbitration ─────────────────────────────────────────────────
//
// Mirrors the dma_seq_t FSM in VHDL dma.vhd:260-305 but uses a
// two-input simplification: cpu_bai_n_ gates WAITING_ACK (its VHDL-accurate
// role), while daisy_busy_ + bus_busreq_n_ + dma_delay_ gate START_DMA.
// In VHDL the START_DMA gate also reads cpu_bai_n = '0' to detect a daisy
// upstream peer already holding the bus; we split that concern off so the
// C++ default (cpu_bai_n_ = false = "CPU has granted the bus") does not
// spuriously close the START_DMA gate.

bool Dma::dma_holds_bus() const {
    // zxnext.vhd: `dma_holds_bus <= not cpu_busak_n`, which is equivalent to
    // "DMA has asserted busreq AND the CPU has acknowledged (bai_n=0)".
    // In WAITING_CYCLES (burst release) busreq is deasserted, so the DMA
    // no longer holds the bus (tests 12.4/12.5 observe this).
    return cpu_busreq_n_ == false && cpu_bai_n_ == false;
}

void Dma::tick_arbitration() {
    // Iterate twice so a single call can progress START_DMA -> WAITING_ACK
    // -> TRANSFER when all gate conditions are already satisfied.
    for (int i = 0; i < 2; ++i) {
        switch (phase_) {
        case Phase::IDLE:
            cpu_busreq_n_ = true;
            cpu_bao_n_    = cpu_bai_n_;   // pass-through (dma.vhd:226,263)
            return;

        case Phase::START_DMA:
            // VHDL dma.vhd:269 defer condition, adapted:
            //   bus_busreq_n_i = '0'  -> downstream wants bus
            //   cpu_bai_n     = '0'  -> daisy upstream already has bus
            //   dma_delay_i   = '1'  -> IM2 DMA delaying
            if (bus_busreq_n_ == false || daisy_busy_ || dma_delay_) {
                cpu_busreq_n_ = true;            // wait for other dma to finish
                cpu_bao_n_    = cpu_bai_n_;      // pass-through
                return;
            }
            // Gate open: request the bus.
            cpu_busreq_n_ = false;
            cpu_bao_n_    = true;
            phase_        = Phase::WAITING_ACK;
            break;   // fall through to WAITING_ACK on next iteration

        case Phase::WAITING_ACK:
            // VHDL dma.vhd:296: wait for CPU to drop cpu_bai_n low (= grant).
            if (cpu_bai_n_ == false) {
                phase_ = Phase::TRANSFER;
            }
            // Bus-request signal stays asserted while waiting.
            cpu_bao_n_ = true;
            return;

        case Phase::TRANSFER:
            cpu_busreq_n_ = false;
            cpu_bao_n_    = true;
            return;

        case Phase::WAITING_CYCLES:
            // Burst-mode bus release (dma.vhd:439-464): busreq deasserted,
            // bao pass-through; state is updated elsewhere when the wait ends.
            cpu_busreq_n_ = true;
            cpu_bao_n_    = cpu_bai_n_;
            return;
        }
    }
}

Dma::AddrMode Dma::src_addr_mode() const {
    // Source is port A when dir A->B, port B when dir B->A
    uint8_t mode = dir_a_to_b_ ? port_a_addr_mode_ : port_b_addr_mode_;
    if (mode >= 2) return AddrMode::FIXED;
    return static_cast<AddrMode>(mode);
}

Dma::AddrMode Dma::dst_addr_mode() const {
    uint8_t mode = dir_a_to_b_ ? port_b_addr_mode_ : port_a_addr_mode_;
    if (mode >= 2) return AddrMode::FIXED;
    return static_cast<AddrMode>(mode);
}

// ── Timing → cycle-count mapping (VHDL dma.vhd:313-316, :365-368) ────
//
// The VHDL READ and WRITE state machines decode the 2-bit timing byte
// into the number of cycles spent on each transfer phase:
//    "00" -> READ_2 / WRITE_2  (4 cycles)
//    "01" -> READ_3 / WRITE_3  (3 cycles)
//    "10" -> READ_4 / WRITE_4  (2 cycles)
//    "11" -> when others -> same as "00" (4 cycles)
//
// These helpers return the configured cycle counts for the side
// (source = read, destination = write) matching the current
// transfer direction.
static uint8_t timing_to_cycles(uint8_t t) {
    switch (t & 0x03) {
    case 0x00: return 4;
    case 0x01: return 3;
    case 0x02: return 2;
    case 0x03: return 4;
    }
    return 4;  // unreachable
}

uint8_t Dma::read_cycles() const {
    // Source side: A->B reads from port A (R1), B->A reads from port B (R2).
    uint8_t t = dir_a_to_b_ ? port_a_timing_ : port_b_timing_;
    return timing_to_cycles(t);
}

uint8_t Dma::write_cycles() const {
    // Dest side: A->B writes to port B (R2), B->A writes to port A (R1).
    uint8_t t = dir_a_to_b_ ? port_b_timing_ : port_a_timing_;
    return timing_to_cycles(t);
}

// ─── Register write protocol ─────────────────────────────────────────

void Dma::write(uint8_t val, bool z80_compat) {
    // zxnext.vhd gates port_dma_rd/wr on `not dma_holds_bus`: while the DMA
    // owns the bus the CPU cannot observe its own port writes.  That gate
    // is enforced externally by the caller (port dispatch); tests can verify
    // the behaviour via dma_holds_bus() directly.  See test 15.8.

    z80_compat_ = z80_compat;

    // zxnDDMA follow bytes (GH #630): the two sequencers are exclusive, and a
    // follow byte is data whatever its pattern (DDMA-C-09), as the 3.02.03 ones are.
    if (ddma_seq_ != DdmaSeq::IDLE) {
        ddma_follow_(val);
        return;
    }

    // If we are in a sub-byte sequence, process the continuation byte
    if (wr_seq_ != WrSeq::IDLE) {
        switch (wr_seq_) {

        // ── R0 sub-bytes: port A address + block length ──────────
        case WrSeq::R0_BYTE_0:
            port_a_addr_ = (port_a_addr_ & 0xFF00) | val;
            if (reg_temp_ & 0x10)
                wr_seq_ = WrSeq::R0_BYTE_1;
            else if (reg_temp_ & 0x20)
                wr_seq_ = WrSeq::R0_BYTE_2;
            else if (reg_temp_ & 0x40)
                wr_seq_ = WrSeq::R0_BYTE_3;
            else
                wr_seq_ = WrSeq::IDLE;
            break;

        case WrSeq::R0_BYTE_1:
            port_a_addr_ = (port_a_addr_ & 0x00FF) | (static_cast<uint16_t>(val) << 8);
            if (reg_temp_ & 0x20)
                wr_seq_ = WrSeq::R0_BYTE_2;
            else if (reg_temp_ & 0x40)
                wr_seq_ = WrSeq::R0_BYTE_3;
            else
                wr_seq_ = WrSeq::IDLE;
            break;

        case WrSeq::R0_BYTE_2:
            block_len_ = (block_len_ & 0xFF00) | val;
            if (reg_temp_ & 0x40)
                wr_seq_ = WrSeq::R0_BYTE_3;
            else
                wr_seq_ = WrSeq::IDLE;
            break;

        case WrSeq::R0_BYTE_3:
            block_len_ = (block_len_ & 0x00FF) | (static_cast<uint16_t>(val) << 8);
            wr_seq_ = WrSeq::IDLE;
            break;

        // ── R1 sub-bytes: port A timing + prescaler ──────────────
        case WrSeq::R1_BYTE_0:
            port_a_timing_ = val & 0x03;
            if (val & 0x20)
                wr_seq_ = WrSeq::R1_BYTE_1;
            else
                wr_seq_ = WrSeq::IDLE;
            break;

        case WrSeq::R1_BYTE_1:
            // Port A prescaler — not used in VHDL, ignored
            wr_seq_ = WrSeq::IDLE;
            break;

        // ── R2 sub-bytes: port B timing + prescaler ──────────────
        case WrSeq::R2_BYTE_0:
            port_b_timing_ = val & 0x03;
            if (val & 0x20)
                wr_seq_ = WrSeq::R2_BYTE_1;
            else
                wr_seq_ = WrSeq::IDLE;
            break;

        case WrSeq::R2_BYTE_1:
            port_b_prescaler_ = val;
            wr_seq_ = WrSeq::IDLE;
            break;

        // ── R3 sub-bytes: mask + match (unused in VHDL) ──────────
        case WrSeq::R3_BYTE_0:
            // R3 mask byte — not used
            if (reg_temp_ & 0x10)
                wr_seq_ = WrSeq::R3_BYTE_1;
            else
                wr_seq_ = WrSeq::IDLE;
            break;

        case WrSeq::R3_BYTE_1:
            // R3 match byte — not used
            wr_seq_ = WrSeq::IDLE;
            break;

        // ── R4 sub-bytes: port B address ─────────────────────────
        case WrSeq::R4_BYTE_0:
            port_b_addr_ = (port_b_addr_ & 0xFF00) | val;
            if (reg_temp_ & 0x08)
                wr_seq_ = WrSeq::R4_BYTE_1;
            else
                wr_seq_ = WrSeq::IDLE;
            break;

        case WrSeq::R4_BYTE_1:
            port_b_addr_ = (port_b_addr_ & 0x00FF) | (static_cast<uint16_t>(val) << 8);
            wr_seq_ = WrSeq::IDLE;
            break;

        // ── R6 sub-byte: read mask ───────────────────────────────
        case WrSeq::R6_BYTE_0:
            read_mask_ = val;
            // Also initialize read sequence based on mask
            advance_read_seq(-1);
            wr_seq_ = WrSeq::IDLE;
            break;

        // dma.vhd:891: R4_BYTE_2 has no handler (`when others => null`), so the
        // decoder swallows every byte until reset_i (dma.vhd:211-229).
        case WrSeq::R4_BYTE_2:
            break;

        default:
            wr_seq_ = WrSeq::IDLE;
            break;
        }

        // Guarded — as every per-port-access trace in this file — for the
        // should_log() reason given in PortDispatch::read
        // (src/port/port_dispatch.cpp): unguarded, a trace() with arguments
        // is an out-of-line call per DMA port byte with tracing off (GH #244).
        if (dma_log()->should_log(spdlog::level::trace))
            dma_log()->trace("DMA wr_seq sub-byte: val={:#04x} next_seq={}", val, static_cast<int>(wr_seq_));
        return;
    }

    // ── Base register identification (from VHDL IDLE state) ──────────
    //
    // Multiple register patterns can match the same byte.  The VHDL
    // uses parallel if-statements (not if-elsif), so later matches
    // can override earlier ones.  The priority order in VHDL is:
    //   R0, R1, R2, R3, R4, R5, R6
    // with R6 winning if multiple match (since it is last).
    //
    // We implement the same priority: check from R6 down to R0,
    // taking the first (= highest priority) match.

    // Register 6: bit7=1, bits[1:0]=11
    if ((val & 0x83) == 0x83) {
        process_r6_command(val);
        return;
    }

    // Register 5: bits[7:6]=10, bits[2:0]=010
    if ((val & 0xC7) == 0x82) {
        reg_temp_ = val;
        ce_wait_ = (val >> 4) & 1;
        auto_restart_ = (val >> 5) & 1;
        wr_seq_ = WrSeq::IDLE;
        dma_log()->debug("R5: ce_wait={} auto_restart={}", ce_wait_, auto_restart_);
        return;
    }

    // Register 4: bit7=1, bits[1:0]=01
    if ((val & 0x83) == 0x81) {
        reg_temp_ = val;
        mode_ = (val >> 5) & 0x03;
        dma_log()->debug("R4: mode={} ({})", mode_,
                         mode_ == 0 ? "byte" : mode_ == 1 ? "continuous" : "burst");
        if (val & 0x04)
            wr_seq_ = WrSeq::R4_BYTE_0;
        else if (val & 0x08)
            wr_seq_ = WrSeq::R4_BYTE_1;
        else if (val & 0x10)
            wr_seq_ = WrSeq::R4_BYTE_2;     // dma.vhd:608-609: locks until reset
        else
            wr_seq_ = WrSeq::IDLE;
        return;
    }

    // Register 3: bit7=1, bits[1:0]=00
    if ((val & 0x83) == 0x80) {
        reg_temp_ = val;
        dma_en_ = (val >> 6) & 1;
        dma_log()->debug("R3: dma_en={}", dma_en_);

        if (dma_en_) {
            // dma.vhd:578-580: START_DMA only. status_atleastone is not
            // touched (IDLE clears it, :265), so a re-enable mid-block keeps it.
            state_ = State::TRANSFERRING;
            phase_ = Phase::START_DMA;
            in_waiting_cycles_ = false;
            latch_ddma_flags_();                 // OP-23
            dma_log()->debug("DMA enabled via R3 -> TRANSFERRING");
            if (start_events_armed_ && debug_state_->armed())
                latch_start_();                  // §4.3 `Dma{Start}`, site 1/3
        }

        if (val & 0x08)
            wr_seq_ = WrSeq::R3_BYTE_0;
        else if (val & 0x10)
            wr_seq_ = WrSeq::R3_BYTE_1;
        else
            wr_seq_ = WrSeq::IDLE;
        return;
    }

    // Register 2: bit7=0, bits[2:0]=000
    if ((val & 0x87) == 0x00) {
        reg_temp_ = val;
        port_b_is_io_ = (val >> 3) & 1;
        port_b_addr_mode_ = (val >> 4) & 0x03;
        dma_log()->debug("R2: portB is_io={} addr_mode={}", port_b_is_io_, port_b_addr_mode_);

        if (val & 0x40)
            wr_seq_ = WrSeq::R2_BYTE_0;
        else
            wr_seq_ = WrSeq::IDLE;
        return;
    }

    // Register 1: bit7=0, bits[2:0]=100
    if ((val & 0x87) == 0x04) {
        reg_temp_ = val;
        port_a_is_io_ = (val >> 3) & 1;
        port_a_addr_mode_ = (val >> 4) & 0x03;
        dma_log()->debug("R1: portA is_io={} addr_mode={}", port_a_is_io_, port_a_addr_mode_);

        if (val & 0x40)
            wr_seq_ = WrSeq::R1_BYTE_0;
        else
            wr_seq_ = WrSeq::IDLE;
        return;
    }

    // Register 0: bit7=0, (bit1=1 or bit0=1)
    if ((val & 0x80) == 0 && (val & 0x03) != 0) {
        reg_temp_ = val;
        dir_a_to_b_ = (val >> 2) & 1;
        dma_log()->debug("R0: dir={}", dir_a_to_b_ ? "A->B" : "B->A");

        if (val & 0x08)
            wr_seq_ = WrSeq::R0_BYTE_0;
        else if (val & 0x10)
            wr_seq_ = WrSeq::R0_BYTE_1;
        else if (val & 0x20)
            wr_seq_ = WrSeq::R0_BYTE_2;
        else if (val & 0x40)
            wr_seq_ = WrSeq::R0_BYTE_3;
        else
            wr_seq_ = WrSeq::IDLE;
        return;
    }

    if (dma_log()->should_log(spdlog::level::trace))
        dma_log()->trace("DMA write: unrecognized base byte {:#04x}", val);
}

// ─── R6 command processing ───────────────────────────────────────────

void Dma::process_r6_command(uint8_t val) {
    wr_seq_ = WrSeq::IDLE;

    switch (val) {
    case 0xC3:  // RESET
        dma_log()->debug("R6: RESET");
        state_ = State::IDLE;
        phase_ = Phase::IDLE;
        cpu_busreq_n_ = true;
        cpu_bao_n_    = cpu_bai_n_;
        status_end_of_block_ = false;
        status_at_least_one_ = false;
        port_a_timing_ = 1;
        port_b_timing_ = 1;
        port_b_prescaler_ = 0;
        ce_wait_ = false;
        auto_restart_ = false;
        in_waiting_cycles_ = false;
        // zxnDDMA DDMA-R-01: the new registers clear too (the start addresses,
        // direction, port types, modes, length and read mask do not, R-02).
        ddma_flags_ = 0;
        active_flags_ = 0;
        port_a_ext_ = 0;
        port_b_ext_ = 0;
        row_len_ = 0;
        row_count_ = 0;
        stride_a_ = 0;
        stride_b_ = 0;
        transparent_ = 0;
        fill_ = 0;
        break;

    case 0xC7:  // Reset port A timing
        dma_log()->debug("R6: reset port A timing");
        port_a_timing_ = 1;
        break;

    case 0xCB:  // Reset port B timing
        dma_log()->debug("R6: reset port B timing");
        port_b_timing_ = 1;
        break;

    case 0xCF:  // LOAD
        dma_log()->debug("R6: LOAD");
        cmd_load();
        break;

    case 0xD3:  // CONTINUE (reload counter only, keep current addresses)
        dma_log()->debug("R6: CONTINUE");
        status_end_of_block_ = false;
        if (!z80_compat_)
            counter_ = 0;
        else
            counter_ = 0xFFFF;
        // zxnDDMA OP-03: the working addresses become the new row starts.
        row_pos_ = 0;
        row_idx_ = 0;
        src_row_ = (static_cast<uint32_t>(src_ext_) << 16) | src_;
        dst_row_ = (static_cast<uint32_t>(dst_ext_) << 16) | dst_;
        break;

    case 0xAF:  // Disable interrupts
        dma_log()->debug("R6: disable interrupts");
        break;

    case 0xAB:  // Enable interrupts
        dma_log()->debug("R6: enable interrupts");
        break;

    case 0xA3:  // Reset and disable interrupts
        dma_log()->debug("R6: reset+disable interrupts");
        break;

    case 0xB7:  // Enable after RETI
        dma_log()->debug("R6: enable after RETI");
        break;

    case 0xBF:  // Read status byte
        dma_log()->debug("R6: read status byte");
        rd_seq_ = RdSeq::STATUS;
        break;

    case 0x8B:  // Reinitialize status byte
        dma_log()->debug("R6: reinit status byte");
        status_end_of_block_ = false;
        status_at_least_one_ = false;
        break;

    case 0xA7:  // Initialize read sequence
        dma_log()->debug("R6: init read sequence");
        advance_read_seq(-1);
        break;

    case 0xB3:  // Force ready
        dma_log()->debug("R6: force ready");
        break;

    case 0x87:  // Enable DMA
        dma_log()->debug("R6: ENABLE DMA -> TRANSFERRING");
        // dma.vhd:724-725: START_DMA only; status_atleastone untouched (as R3).
        state_ = State::TRANSFERRING;
        phase_ = Phase::START_DMA;
        in_waiting_cycles_ = false;
        latch_ddma_flags_();                     // OP-23
        if (start_events_armed_ && debug_state_->armed())
            latch_start_();                      // §4.3 `Dma{Start}`, site 2/3
        break;

    case 0x83:  // Disable DMA
        dma_log()->debug("R6: DISABLE DMA -> IDLE");
        go_idle_();             // dma.vhd:727-728, then IDLE (:260-265)
        in_waiting_cycles_ = false;
        break;

    case 0xBB:  // Read mask follows
        dma_log()->debug("R6: read mask follows");
        wr_seq_ = WrSeq::R6_BYTE_0;
        break;

    default:
        // zxnDDMA commands: port 0x6B only, and only with the option (DDMA-G-02,
        // -G-03); everywhere else the byte is dropped as in 3.02.03. `$FB` is
        // ignored by the zxnDDMA too, with no follow byte (DDMA-C-08).
        if (ddma_enabled_ && !z80_compat_ && decode_ddma_command_(val)) break;
        if (dma_log()->should_log(spdlog::level::trace))
            dma_log()->trace("R6: unhandled command {:#04x}", val);
        break;
    }
}

// ─── zxnDDMA commands (GH #630) ──────────────────────────────────────

bool Dma::decode_ddma_command_(uint8_t val) {
    switch (val) {
    case 0xD7: ddma_seq_ = DdmaSeq::EXT_A;     return true;  // DDMA-C-02
    case 0xDB: ddma_seq_ = DdmaSeq::EXT_B;     return true;  // DDMA-C-03
    case 0xDF: ddma_seq_ = DdmaSeq::FLAGS;     return true;  // DDMA-C-04
    case 0xE3: ddma_seq_ = DdmaSeq::ROWLEN_LO; return true;  // DDMA-C-05
    case 0xE7: ddma_seq_ = DdmaSeq::ROWS_LO;   return true;
    case 0xEB: ddma_seq_ = DdmaSeq::STRA_LO;   return true;
    case 0xEF: ddma_seq_ = DdmaSeq::STRB_LO;   return true;
    case 0xF3: ddma_seq_ = DdmaSeq::TRANSP;    return true;  // DDMA-C-06
    case 0xF7: ddma_seq_ = DdmaSeq::FILL;      return true;  // DDMA-C-07
    default:   return false;
    }
}

void Dma::ddma_follow_(uint8_t val) {
    auto lo = [val](uint16_t cur) { return static_cast<uint16_t>((cur & 0xFF00) | val); };
    auto hi = [val](uint16_t cur) { return static_cast<uint16_t>((cur & 0x00FF) | (val << 8)); };
    switch (ddma_seq_) {
    case DdmaSeq::EXT_A:     port_a_ext_ = val;               ddma_seq_ = DdmaSeq::IDLE; break;
    case DdmaSeq::EXT_B:     port_b_ext_ = val;               ddma_seq_ = DdmaSeq::IDLE; break;
    case DdmaSeq::FLAGS:
        // DDMA-F-01: every `$DF` sets every flag; bits 7:6 are not kept (OP-06).
        // Bit 4 alone decides whether X low, X high and Y follow (DDMA-C-04).
        ddma_flags_ = val & 0x3F;
        ddma_seq_ = (val & kFlagXy) ? DdmaSeq::X_LO : DdmaSeq::IDLE;
        break;
    case DdmaSeq::X_LO:      ddma_cmd_x_ = val;               ddma_seq_ = DdmaSeq::X_HI; break;
    case DdmaSeq::X_HI:
        ddma_cmd_x_ = static_cast<uint16_t>((ddma_cmd_x_ & 0x00FF) | (val << 8));
        ddma_seq_ = DdmaSeq::Y;
        break;
    case DdmaSeq::Y:
        ddma_compute_xy_(ddma_cmd_x_, val);
        ddma_cmd_x_ = 0;
        ddma_seq_ = DdmaSeq::IDLE;
        break;
    case DdmaSeq::ROWLEN_LO: row_len_ = lo(row_len_);         ddma_seq_ = DdmaSeq::ROWLEN_HI; break;
    case DdmaSeq::ROWLEN_HI: row_len_ = hi(row_len_);         ddma_seq_ = DdmaSeq::IDLE; break;
    case DdmaSeq::ROWS_LO:   row_count_ = lo(row_count_);     ddma_seq_ = DdmaSeq::ROWS_HI; break;
    case DdmaSeq::ROWS_HI:   row_count_ = hi(row_count_);     ddma_seq_ = DdmaSeq::IDLE; break;
    case DdmaSeq::STRA_LO:   stride_a_ = lo(stride_a_);       ddma_seq_ = DdmaSeq::STRA_HI; break;
    case DdmaSeq::STRA_HI:   stride_a_ = hi(stride_a_);       ddma_seq_ = DdmaSeq::IDLE; break;
    case DdmaSeq::STRB_LO:   stride_b_ = lo(stride_b_);       ddma_seq_ = DdmaSeq::STRB_HI; break;
    case DdmaSeq::STRB_HI:   stride_b_ = hi(stride_b_);       ddma_seq_ = DdmaSeq::IDLE; break;
    case DdmaSeq::TRANSP:    transparent_ = val;              ddma_seq_ = DdmaSeq::IDLE; break;
    case DdmaSeq::FILL:      fill_ = val;                     ddma_seq_ = DdmaSeq::IDLE; break;
    case DdmaSeq::IDLE:      break;
    }
}

// DDMA-X-01..-06, OP-05: the Layer 2 X,Y address is worked out when the Y byte
// is written, from NR 0x12 / 0x13 / 0x70 as they are then, and written into the
// Port B start address and extended byte; the Port B stride becomes 256.
void Dma::ddma_compute_xy_(uint16_t x, uint8_t y) {
    Layer2XyInfo info;
    if (layer2_xy_info) info = layer2_xy_info();
    const uint32_t bank = (ddma_flags_ & kFlagHidden) ? info.shadow_bank : info.active_bank;
    const uint32_t base = 0x40000u + bank * 0x4000u;
    const uint32_t a = (info.mode == 0)
        ? base + static_cast<uint32_t>(y) * 256u + (x & 0xFFu)                    // row by row, X high ignored
        : base + static_cast<uint32_t>(x & 0x1FFu) * 256u + y;                    // column by column, 9-bit X
    port_b_addr_ = static_cast<uint16_t>(a & 0xFFFF);
    port_b_ext_  = static_cast<uint8_t>((a >> 16) & 0xFF);
    stride_b_    = 256;
}

// 1D completion is the block length; 2D completion is the row count (DDMA-D-01,
// OP-02: a 0 count acts as 1). Both `>=` so a hostile restored position ends the block.
bool Dma::block_done_() const {
    if (ddma_enabled_ && (active_flags_ & kFlagTwoD))
        return row_idx_ >= (row_count_ ? row_count_ : 1);
    return counter_ >= block_len_;
}

// ─── Read protocol ───────────────────────────────────────────────────

uint8_t Dma::read(bool z80_compat) {
    // zxnext.vhd:1816-1817: dma_mode <= port_0b_lsb on a READ of the DMA port
    // as well as on a write.
    z80_compat_ = z80_compat;

    uint8_t result = 0;

    switch (rd_seq_) {
    case RdSeq::STATUS:
        // Status byte from VHDL: "00" & status_endofblock_n & "1101" & status_atleastone
        // Bit layout: [7:6]=00, [5]=endofblock_n, [4:1]=1101, [0]=atleastone
        // Note: status_end_of_block_ stores the INVERTED sense (true = block ended),
        // but the VHDL outputs the _n signal directly (1 = NOT ended).
        result = static_cast<uint8_t>(
            (status_end_of_block_ ? 0x00 : 0x20) |  // bit 5: endofblock_n
            0x1A |                                    // bits [4:1] = 1101 = 0x1A
            (status_at_least_one_ ? 0x01 : 0x00)     // bit 0
        );
        break;

    case RdSeq::COUNTER_LO:
        result = counter_ & 0xFF;
        break;

    case RdSeq::COUNTER_HI:
        result = (counter_ >> 8) & 0xFF;
        break;

    case RdSeq::PORT_A_LO:
        // Port A is src when A->B, dst when B->A
        result = dir_a_to_b_ ? (src_ & 0xFF) : (dst_ & 0xFF);
        break;

    case RdSeq::PORT_A_HI:
        result = dir_a_to_b_ ? ((src_ >> 8) & 0xFF) : ((dst_ >> 8) & 0xFF);
        break;

    case RdSeq::PORT_B_LO:
        result = dir_a_to_b_ ? (dst_ & 0xFF) : (src_ & 0xFF);
        break;

    case RdSeq::PORT_B_HI:
        result = dir_a_to_b_ ? ((dst_ >> 8) & 0xFF) : ((src_ >> 8) & 0xFF);
        break;
    }

    // Advance to next read field based on read mask
    advance_read_seq(static_cast<int>(rd_seq_));

    if (dma_log()->should_log(spdlog::level::trace))
        dma_log()->trace("DMA read: {:#04x}", result);
    return result;
}

// ─── Read sequence advancement ───────────────────────────────────────

void Dma::advance_read_seq(int after_bit) {
    // Scan read_mask_ for the next set bit after 'after_bit'.
    // The bit positions map to:
    //   0 = STATUS, 1 = COUNTER_LO, 2 = COUNTER_HI,
    //   3 = PORT_A_LO, 4 = PORT_A_HI, 5 = PORT_B_LO, 6 = PORT_B_HI
    //
    // Wraps around; defaults to STATUS if nothing set.

    for (int i = 1; i <= 7; ++i) {
        int bit = (after_bit + i) % 7;
        if (read_mask_ & (1 << bit)) {
            rd_seq_ = static_cast<RdSeq>(bit);
            return;
        }
    }

    // Default fallback
    rd_seq_ = RdSeq::STATUS;
}

// ─── LOAD command ────────────────────────────────────────────────────

void Dma::cmd_load() {
    status_end_of_block_ = false;
    reload_addresses_and_counter_();

    dma_log()->debug("LOAD: src={:#06x} dst={:#06x} len={:#06x} dir={}",
                     src_, dst_, block_len_, dir_a_to_b_ ? "A->B" : "B->A");
}

// ─── Block completion (VHDL FINISH_DMA, dma.vhd:469-491) ─────────────

void Dma::reload_addresses_and_counter_() {
    if (dir_a_to_b_) {
        src_ = port_a_addr_;
        dst_ = port_b_addr_;
        src_ext_ = port_a_ext_;
        dst_ext_ = port_b_ext_;
    } else {
        src_ = port_b_addr_;
        dst_ = port_a_addr_;
        src_ext_ = port_b_ext_;
        dst_ext_ = port_a_ext_;
    }
    // zxnDDMA (DDMA-P-07, -S-01, OP-20): the extended bytes load with the
    // addresses and the rectangle restarts from its first row.
    src_row_ = (static_cast<uint32_t>(src_ext_) << 16) | src_;
    dst_row_ = (static_cast<uint32_t>(dst_ext_) << 16) | dst_;
    row_pos_ = 0;
    row_idx_ = 0;

    if (!z80_compat_)
        counter_ = 0;
    else
        counter_ = 0xFFFF;  // Z80 DMA loads -1
}

void Dma::finish_block_() {
    // FINISH_DMA: status_endofblock_n <= '0' (dma.vhd:471).
    status_end_of_block_ = true;
    dma_log()->debug("DMA transfer complete: {} bytes", counter_);

    // §4.3 `Dma{End}` — block completion, at the on_interrupt site.
    // Latched BEFORE the reload below, which resets `counter_` and the
    // addresses: an auto-restart is `End` THEN `Start`, and the End's
    // payload has to describe the block that just finished.
    if (end_events_armed_ && debug_state_->armed()) latch_end_();

    if (on_interrupt) {
        on_interrupt();
    }

    if (auto_restart_) {
        // dma.vhd:473-488: the restart reloads the addresses and the counter
        // ITSELF — it is not a LOAD, so status_endofblock_n stays '0' for the
        // rest of the looping transfer (GH #300 D2). Only LOAD, CONTINUE,
        // 0x8B and RESET set it back to '1' (dma.vhd:654, :671, :691, :639).
        reload_addresses_and_counter_();
        latch_ddma_flags_();            // OP-23: the restart is an enable
        phase_ = Phase::START_DMA;
        if (start_events_armed_ && debug_state_->armed())
            latch_start_();             // §4.3 `Dma{Start}`, 3/3
        dma_log()->debug("DMA auto-restart");
    } else {
        go_idle_();
    }
    in_waiting_cycles_ = false;
}

void Dma::go_idle_() {
    // dma.vhd:260-265 (IDLE): busreq released, bao pass-through, and
    // status_atleastone <= '0' on every clock spent there (GH #300 D1) —
    // so a block that ran to completion reads back atleastone = 0.
    state_ = State::IDLE;
    phase_ = Phase::IDLE;
    cpu_busreq_n_ = true;
    cpu_bao_n_    = cpu_bai_n_;
    status_at_least_one_ = false;
}

// ─── Transfer execution ─────────────────────────────────────────────

int Dma::execute_burst(int max_bytes) {
    // GH #106 — fresh accumulator per call so a caller reading
    // last_burst_read_wait_tstates() after a zero-transfer call sees 0.
    last_burst_read_wait_tstates_ = 0;
    last_burst_tstates_ = 0;
    last_burst_contention_tstates_ = 0;
    last_burst_stop_tstates_ = 0;

    if (state_ != State::TRANSFERRING) return 0;

    // VHDL dma.vhd:439-464 — while the state machine is in WAITING_CYCLES
    // it loops on itself until the prescaler comparison opens.  Model:
    // if we previously latched "waiting", keep returning 0 until a tick
    // has advanced DMA_timer_s enough for the gate to open.  The flag
    // (rather than prescaler_wait_active() alone) is what keeps the
    // VERY FIRST byte from being skipped: on enable, timer=0 but the
    // VHDL machine is at IDLE/START_DMA, not WAITING_CYCLES.
    if (in_waiting_cycles_) {
        if (prescaler_wait_active()) return 0;
        in_waiting_cycles_ = false;
        // dma.vhd:458-464: the wait that follows a block's last byte ends in
        // FINISH_DMA, not in another read (GH #300 D3).
        if (block_done_()) {
            finish_block_();
            return 0;
        }
    }

    // Progress the arbitration FSM (START_DMA -> WAITING_ACK -> TRANSFER).
    // Defaults on the external inputs let this complete in one call; tests
    // exercising deferral (15.3-15.6, 20.1) drive the inputs first.
    tick_arbitration();

    // If the bus has not been granted yet, no transfer this tick.
    if (phase_ != Phase::TRANSFER) return 0;

    // zxnDDMA (GH #630): a separate loop, entered only with the option and a
    // non-zero flag set, so the 3.02.03 loop below is untouched.
    if (ddma_enabled_ && active_flags_ != 0) return execute_burst_ddma_(max_bytes);

    int transferred = 0;

    // Read/write cycle counts are constant within a burst: dma_holds_bus()
    // silences the DMA ports, so nothing reprograms the timings mid-burst.
    const uint8_t rc = read_cycles();
    const uint8_t wc = write_cycles();

    // Determine source and destination properties
    bool src_is_io, dst_is_io;
    uint8_t src_mode, dst_mode;

    if (dir_a_to_b_) {
        src_is_io = port_a_is_io_;
        dst_is_io = port_b_is_io_;
        src_mode = port_a_addr_mode_;
        dst_mode = port_b_addr_mode_;
    } else {
        src_is_io = port_b_is_io_;
        dst_is_io = port_a_is_io_;
        src_mode = port_b_addr_mode_;
        dst_mode = port_a_addr_mode_;
    }

    while (transferred < max_bytes && state_ == State::TRANSFERRING
           && phase_ == Phase::TRANSFER) {
        // VHDL dma.vhd:309 — entering TRANSFERING_READ_1 clears DMA_timer_s.
        // Reset the timer at the START of each source-byte read so the
        // prescaler comparison measures the post-read elapsed time.
        dma_timer_s_ = 0;

        // Read byte from source
        uint8_t data;
        uint8_t w = 0;
        BusStretch rs;
        uint32_t spi_extra = 0;   // GH #635
        if (src_is_io) {
            // GH #634: the hook comes FIRST for an I/O read, so the read cycle's length (and the stretch on its
            // last clock) is known when the callback samples a time-dependent port: the DMA takes the byte in
            // the cycle's last clock (dma.vhd:163-170), not at the start of the burst. w = 0 for I/O.
            if (bus_cycle_contention)
                rs = bus_cycle_contention(src_, BusCycle::Io, rc, last_burst_tstates_);
            // GH #635: the SPI master's wait (bus_cycle_wait) can hold the cycle past its base length.
            const int32_t e0 = static_cast<int32_t>(last_burst_tstates_ - last_burst_stop_tstates_);
            const int32_t natural = e0 + rc + (rs.stop ? 0 : rs.lead + rs.tail);
            spi_extra = bus_cycle_wait ? static_cast<uint32_t>(bus_cycle_wait(src_, BusCycle::Io, e0, natural) - natural) : 0;
            io_cycle_edge_ = e0;
            io_cycle_natural_ = natural;
            const uint32_t len = rc + rs.lead + rs.tail + spi_extra;
            read_latch_clock_  = last_burst_tstates_ + len - 1;
            read_reload_clock_ = read_latch_clock_ - 1 - rs.last;
            if (read_io) {
                // Cleared on every way out, an exception included.
                struct Guard { bool& f; ~Guard() { f = false; } } guard{in_io_read_};
                in_io_read_ = true;
                data = read_io(src_);
            } else data = 0xFF;
        } else {
            if (read_memory) data = read_memory(src_);
            else data = 0xFF;
            // GH #106 — 28 MHz SRAM read wait on DMA-driven read cycles
            // (zxnext.vhd:3171-3181). During dma_holds_bus the DMA drives
            // cpu_mreq_n/cpu_rd_n/cpu_a (zxnext.vhd:1828-1835), so this
            // source memory read is a real MREQ+RD machine cycle and
            // stretches like a CPU read; the wait reaches the DMA via
            // dma_wait_n (zxnext.vhd:1839,1844). Memory source only:
            // I/O reads are IORQ cycles (sram_memcycle needs
            // cpu_mreq_n='0', zxnext.vhd:3144); the destination write
            // below never waits (cpu_rd_n='0' required, zxnext.vhd:3175).
            //
            // The pulse is low one clock after the request edge and the DMA
            // checks it through the falling-edge copy wait_n_s, only in
            // READ_4 (dma.vhd:140-145, :307-342; zxnext.vhd:3161-3181): a
            // 2-cycle read (READ_1 -> READ_4) sees it and stretches one
            // clock, a 3- or 4-cycle read reaches READ_4 after it is gone.
            if (rc == 2 && read_mem_wait_tstates)
                w = read_mem_wait_tstates(src_);
            last_burst_read_wait_tstates_ += w;
            // GH #634: ULA contention of the read cycle (the hook is null in a bare Dma).
            if (bus_cycle_contention)
                rs = bus_cycle_contention(src_, BusCycle::Memory, rc, last_burst_tstates_);
            if (bus_cycle_wait) {
                const int32_t e0 = static_cast<int32_t>(last_burst_tstates_ - last_burst_stop_tstates_);
                const int32_t natural = e0 + rc + w + (rs.stop ? 0 : rs.lead + rs.tail);
                spi_extra = static_cast<uint32_t>(bus_cycle_wait(src_, BusCycle::Memory, e0, natural) - natural);
            }
        }
        last_burst_tstates_ += rc + w + rs.lead + rs.tail + spi_extra;
        last_burst_contention_tstates_ += rs.lead + rs.tail;
        if (rs.stop) last_burst_stop_tstates_ += rs.lead + rs.tail;

        // Write byte to destination. The strobe acts after the clock-1 stretch (lead), before the tail.
        BusStretch ws;
        if (bus_cycle_contention)
            ws = bus_cycle_contention(dst_, dst_is_io ? BusCycle::Io : BusCycle::Memory, wc, last_burst_tstates_);
        // GH #635: the write cycle's first edge and the SPI wait (the strobe cycle on 0xEB included).
        const int32_t we0 = static_cast<int32_t>(last_burst_tstates_ - last_burst_stop_tstates_);
        uint32_t wspi_extra = 0;
        int32_t wnatural = 0;
        if (bus_cycle_wait) {
            wnatural = we0 + wc + (ws.stop ? 0 : ws.lead + ws.tail);
            wspi_extra = static_cast<uint32_t>(bus_cycle_wait(dst_, dst_is_io ? BusCycle::IoWrite : BusCycle::Memory,
                                                              we0, wnatural) - wnatural);
        }
        last_burst_tstates_ += ws.lead;
        if (ws.stop) last_burst_stop_tstates_ += ws.lead;
        if (dst_is_io) {
            // GH #230: copy before invoking. This is the outermost frame of
            // the one route by which a guest can destroy a live callable
            // through NR 0x02 bit 0 — an I/O destination of port 0x253B
            // reaches PortDispatch::write and then the NR 0x02 write handler,
            // which calls Emulator::soft_reset() -> Emulator::init(), and
            // init() reassigns dma_.write_io while this call is still on the
            // stack. Same fix and same reasoning as PortDispatch::write and
            // NextReg::write; the copy is allocation-free for the `[this]`
            // lambda Emulator::init() installs.
            if (write_io) {
                const auto io_write = write_io;
                // GH #634 (N3): the strobe clock, for a device that registers the write at its own edge.
                write_strobe_clock_ = last_burst_tstates_;
                io_cycle_edge_ = we0;
                io_cycle_natural_ = wnatural;
                struct Guard { bool& f; ~Guard() { f = false; } } guard{in_io_write_};
                in_io_write_ = true;
                io_write(dst_, data);
            }
        } else {
            if (write_memory) write_memory(dst_, data);
        }

        last_burst_tstates_ += wc + ws.tail + wspi_extra;
        last_burst_contention_tstates_ += ws.lead + ws.tail;
        if (ws.stop) last_burst_stop_tstates_ += ws.tail;

        // §4.3 `Dma{Byte}` — one per transferred byte, latched with the
        // addresses this byte USED, i.e. before the increments below move them.
        // Armed separately from Start/End (see set_events_armed): this is the
        // one DMA site whose cost scales with the transfer.
        if (byte_events_armed_ && debug_state_->armed())
            latch_byte_(src_, dst_, data, src_is_io, dst_is_io);

        // Increment counter (counts up, compared against block_len_)
        counter_++;
        transferred++;
        status_at_least_one_ = true;

        // Adjust source address
        if (src_mode == 0x01)       src_++;       // increment
        else if (src_mode == 0x00)  src_--;       // decrement
        // else: fixed (10 or 11)

        // Adjust destination address
        if (dst_mode == 0x01)       dst_++;
        else if (dst_mode == 0x00)  dst_--;

        // VHDL dma.vhd:423-436 (TRANSFERING_WRITE_4) tests the prescaler
        // wait FIRST, then the end of the block, then dma_delay_i. So the
        // last byte of a block is followed by a full prescaler wait like any
        // other, and the block only finishes when that wait ends
        // (WAITING_CYCLES, dma.vhd:458-464 -> FINISH_DMA) — GH #300 (D3).
        //
        // With the per-byte timer reset above, DMA_timer_s(13:5) is still 0
        // here, so any nonzero prescaler trips the wait gate. In burst mode
        // the CPU bus is released during the wait (:441-449) and phase_ moves
        // to WAITING_CYCLES so cpu_busreq_n() reflects it (:441-449); in other
        // modes the bus stays held. is_active() handles the burst vs non-burst
        // CPU-stall distinction.
        if (prescaler_wait_active()) {
            in_waiting_cycles_ = true;
            if (mode_ == 2) {
                // Burst: release the bus.
                phase_        = Phase::WAITING_CYCLES;
                cpu_busreq_n_ = true;
                cpu_bao_n_    = cpu_bai_n_;
            }
            break;
        }

        // Check for end of block
        if (counter_ >= block_len_) {
            finish_block_();
            break;
        }

        // VHDL dma.vhd:427-431: mid-transfer the FSM re-evaluates dma_delay_i
        // and drops back to START_DMA when it is asserted, releasing the bus.
        // Observable via cpu_busreq_n() returning true momentarily.
        if (dma_delay_) {
            phase_ = Phase::START_DMA;
            cpu_busreq_n_ = true;
            cpu_bao_n_    = cpu_bai_n_;
            break;
        }

        // Burst mode: one byte per enable even without prescaler.
        // VHDL loops back through START_DMA each byte, but with no prescaler
        // the bus is never released, so we keep phase_ = TRANSFER.
        if (mode_ == 2) {
            break;
        }
    }

    return transferred;
}

// ─── zxnDDMA transfer loop (GH #630) ─────────────────────────────────
//
// The default loop's per-byte order exactly (timer reset, read, write, Byte
// event, counter, address step, prescaler wait, end check, dma_delay_, burst
// break), with the zxnDDMA's additions (requirements doc IDs in brackets).
// Every per-byte decision reads active_flags_, the flags latched at enable
// (OP-23), never the live `$DF` register.
int Dma::execute_burst_ddma_(int max_bytes) {
    const uint8_t flags = active_flags_;
    const bool phys   = flags & kFlagPhysical;
    const bool two_d  = flags & kFlagTwoD;
    const bool transp = flags & kFlagTransp;
    const bool fill   = flags & kFlagFill;

    int transferred = 0;

    // Constant within a burst, as in the default loop.
    const uint8_t rc = read_cycles();
    const uint8_t wc = write_cycles();

    const bool src_is_io = dir_a_to_b_ ? port_a_is_io_ : port_b_is_io_;
    const bool dst_is_io = dir_a_to_b_ ? port_b_is_io_ : port_a_is_io_;
    const uint8_t src_mode = dir_a_to_b_ ? port_a_addr_mode_ : port_b_addr_mode_;
    const uint8_t dst_mode = dir_a_to_b_ ? port_b_addr_mode_ : port_a_addr_mode_;
    const uint16_t src_stride = dir_a_to_b_ ? stride_a_ : stride_b_;    // strides belong to ports (OP-01)
    const uint16_t dst_stride = dir_a_to_b_ ? stride_b_ : stride_a_;
    // A physical address applies to a MEMORY port only (OP-10): an I/O port
    // keeps its 16-bit port number and its 16-bit wrap.
    const bool src_phys = phys && !src_is_io;
    const bool dst_phys = phys && !dst_is_io;

    // One step of a port's working address: 24-bit with carry/borrow into the
    // extended byte for a physical memory port (DDMA-P-05), else 16-bit.
    auto step = [](uint16_t& addr, uint8_t& ext, uint8_t mode, bool phys_mem) {
        if (mode >= 2) return;                       // fixed
        const int d = (mode == 0x01) ? 1 : -1;
        if (phys_mem) {
            const uint32_t full = ((static_cast<uint32_t>(ext) << 16) | addr) + static_cast<uint32_t>(d);
            addr = static_cast<uint16_t>(full & 0xFFFF);
            ext  = static_cast<uint8_t>((full >> 16) & 0xFF);
        } else {
            addr = static_cast<uint16_t>(addr + d);
        }
    };
    // Row end: every port's row start moves by its OWN stride whatever its
    // address mode (OP-22), 24-bit in physical memory mode, 16-bit otherwise
    // (DDMA-D-02, -D-03); the working address becomes the new row start (OP-03).
    auto next_row = [](uint32_t& row, uint16_t stride, uint16_t& addr, uint8_t& ext, bool phys_mem) {
        if (phys_mem)
            row = (row + stride) & 0xFFFFFF;
        else
            row = (row & 0xFF0000) | ((row + stride) & 0xFFFF);
        addr = static_cast<uint16_t>(row & 0xFFFF);
        ext  = static_cast<uint8_t>((row >> 16) & 0xFF);
    };

    while (transferred < max_bytes && state_ == State::TRANSFERRING
           && phase_ == Phase::TRANSFER) {
        dma_timer_s_ = 0;                            // dma.vhd:309

        // Source: fill reads nothing at all, memory or I/O (DDMA-L-01), and so has
        // no read cycles (OP-19). The per-byte cycle order is the default loop's:
        // read cycles (+1 when the 28 MHz SRAM wait stretches a 2-cycle read, the
        // wait callback consulted only then), then the write cycles below.
        //
        // GH #634 wait sources, as the default loop takes them (OP-19: the zxnDMA's cycle model; the
        // requirements doc is silent on ULA contention, so a zxnDDMA bus cycle gets the zxnDMA's, via
        // bus_cycle_contention): an I/O read asks the hook first and is sampled at its latch edge; a
        // memory read asks it after the read. A fill byte has no read cycle, so no call. A PHYSICAL read
        // makes no call: physical mode bypasses the MMU (DDMA-P-03) and mem_contend derives from the MMU
        // page of cpu_a(15:13) (zxnext.vhd:2952-2959, :4489-4493), so no page contends it. KNOWN DIVERGENCE:
        // the 3.03.03 VHDL is unpublished (GH #632); the core may contend from (a) the MMU page of the
        // address's low 16 bits or (b) the bank the physical address falls in (OP-24).
        uint8_t data;
        uint8_t w = 0;
        BusStretch rs;
        uint32_t spi_extra = 0;   // GH #635: the SPI master's wait, as in the default loop
        if (fill) {
            data = fill_;
        } else if (src_is_io) {
            if (bus_cycle_contention)
                rs = bus_cycle_contention(src_, BusCycle::Io, rc, last_burst_tstates_);
            const int32_t e0 = static_cast<int32_t>(last_burst_tstates_ - last_burst_stop_tstates_);
            const int32_t natural = e0 + rc + (rs.stop ? 0 : rs.lead + rs.tail);
            spi_extra = bus_cycle_wait ? static_cast<uint32_t>(bus_cycle_wait(src_, BusCycle::Io, e0, natural) - natural) : 0;
            io_cycle_edge_ = e0;
            io_cycle_natural_ = natural;
            const uint32_t len = rc + rs.lead + rs.tail + spi_extra;
            read_latch_clock_  = last_burst_tstates_ + len - 1;
            read_reload_clock_ = read_latch_clock_ - 1 - rs.last;
            if (read_io) {
                struct Guard { bool& f; ~Guard() { f = false; } } guard{in_io_read_};
                in_io_read_ = true;
                data = read_io(src_);
            } else data = 0xFF;
        } else if (src_phys) {
            const uint32_t pa = (static_cast<uint32_t>(src_ext_ & 0x3F) << 16) | src_;   // DDMA-P-01
            data = read_phys ? read_phys(pa) : 0xFF;
            // A physical read is always an SRAM read (OP-15); the callback's gate is
            // ContentionModel::sram_wait28_armed() (GH #631), as for the memory read.
            if (rc == 2 && phys_read_wait_tstates)
                w = phys_read_wait_tstates();
        } else {
            data = read_memory ? read_memory(src_) : 0xFF;
            if (rc == 2 && read_mem_wait_tstates)
                w = read_mem_wait_tstates(src_);
            if (bus_cycle_contention)
                rs = bus_cycle_contention(src_, BusCycle::Memory, rc, last_burst_tstates_);
        }
        if (!fill && !src_is_io && bus_cycle_wait) {
            const int32_t e0 = static_cast<int32_t>(last_burst_tstates_ - last_burst_stop_tstates_);
            const int32_t natural = e0 + rc + w + (rs.stop ? 0 : rs.lead + rs.tail);
            spi_extra = static_cast<uint32_t>(bus_cycle_wait(src_, BusCycle::Memory, e0, natural) - natural);
        }
        last_burst_read_wait_tstates_ += w;
        if (!fill) {
            last_burst_tstates_ += rc + w + rs.lead + rs.tail + spi_extra;
            last_burst_contention_tstates_ += rs.lead + rs.tail;
            if (rs.stop) last_burst_stop_tstates_ += rs.lead + rs.tail;
        }

        // Destination. A transparent byte is not written and raises no event
        // (DDMA-K-01, OP-07, OP-08, OP-18); both addresses still move (K-02).
        //
        // GH #634: the write cycle takes its stretch from the hook whether or not the byte is written
        // (DDMA-K-03: a transparent transfer takes the same time as an opaque one, so a skipped byte pays
        // the same lead and tail); `lead` precedes the strobe. A physical destination makes no call (as the
        // physical read: no MMU page, DDMA-P-03, OP-24).
        BusStretch ws;
        if (bus_cycle_contention && !dst_phys)
            ws = bus_cycle_contention(dst_, dst_is_io ? BusCycle::Io : BusCycle::Memory, wc, last_burst_tstates_);
        // GH #635: the write cycle's first edge and the SPI wait (a transparent byte's cycle waits too).
        const int32_t we0 = static_cast<int32_t>(last_burst_tstates_ - last_burst_stop_tstates_);
        const bool skip = transp && data == transparent_;
        uint32_t wspi_extra = 0;
        int32_t wnatural = 0;
        if (bus_cycle_wait) {
            // A transparent byte writes nothing: no strobe reaches a device, but its cycle waits like any other.
            wnatural = we0 + wc + (ws.stop ? 0 : ws.lead + ws.tail);
            wspi_extra = static_cast<uint32_t>(
                bus_cycle_wait(dst_, dst_is_io && !skip ? BusCycle::IoWrite : BusCycle::Memory, we0, wnatural) - wnatural);
        }
        last_burst_tstates_ += ws.lead;
        if (ws.stop) last_burst_stop_tstates_ += ws.lead;
        if (!skip) {
            if (dst_is_io) {
                // GH #230: copy before invoking; see the default loop.
                if (write_io) {
                    const auto io_write = write_io;
                    write_strobe_clock_ = last_burst_tstates_;   // GH #634: as the default loop
                    io_cycle_edge_ = we0;
                    io_cycle_natural_ = wnatural;
                    struct Guard { bool& f; ~Guard() { f = false; } } guard{in_io_write_};
                    in_io_write_ = true;
                    io_write(dst_, data);
                }
            } else if (dst_phys) {
                if (write_phys)
                    write_phys((static_cast<uint32_t>(dst_ext_ & 0x3F) << 16) | dst_, data);
            } else {
                if (write_memory) write_memory(dst_, data);
            }

            if (byte_events_armed_ && debug_state_->armed())
                latch_byte_(src_, dst_, data, src_is_io, dst_is_io);   // OP-18: low 16 bits
        }
        last_burst_tstates_ += wc + ws.tail + wspi_extra;   // a transparent byte costs the same (DDMA-K-03)
        last_burst_contention_tstates_ += ws.lead + ws.tail;
        if (ws.stop) last_burst_stop_tstates_ += ws.tail;

        counter_++;
        transferred++;
        status_at_least_one_ = true;

        // Address step within the row (both ports), then the row end (2D).
        step(src_, src_ext_, src_mode, src_phys);
        step(dst_, dst_ext_, dst_mode, dst_phys);

        bool done;
        if (two_d) {
            row_pos_++;
            if (row_pos_ >= (row_len_ ? row_len_ : 1)) {
                row_pos_ = 0;
                row_idx_++;
                next_row(src_row_, src_stride, src_, src_ext_, src_phys);
                next_row(dst_row_, dst_stride, dst_, dst_ext_, dst_phys);
            }
            done = row_idx_ >= (row_count_ ? row_count_ : 1);
        } else {
            done = counter_ >= block_len_;
        }

        if (prescaler_wait_active()) {
            in_waiting_cycles_ = true;
            if (mode_ == 2) {
                phase_        = Phase::WAITING_CYCLES;
                cpu_busreq_n_ = true;
                cpu_bao_n_    = cpu_bai_n_;
            }
            break;
        }

        if (done) {
            finish_block_();
            break;
        }

        if (dma_delay_) {
            phase_ = Phase::START_DMA;
            cpu_busreq_n_ = true;
            cpu_bao_n_    = cpu_bai_n_;
            break;
        }

        if (mode_ == 2) break;
    }

    return transferred;
}

void Dma::tick_burst_wait(uint64_t cpu_clocks) {
    // VHDL dma.vhd:249-255 — DMA_timer_s increments per clock_i (= the CPU
    // clock, zxnext.vhd:1776) by a value that depends on turbo_i (= cpu_speed,
    // :1777): higher speed, smaller increment, so +1 per 28 MHz master cycle
    // at every speed and one prescaler unit (timer bits 13:5) = 32 master cycles:
    //   "00" 3.5MHz → +8, "01" 7MHz → +4, "10" 14MHz → +2, "11" 28MHz → +1
    uint16_t inc_per_clock;
    switch (turbo_ & 0x03) {
        case 0x00: inc_per_clock = 8; break;
        case 0x01: inc_per_clock = 4; break;
        case 0x02: inc_per_clock = 2; break;
        default:   inc_per_clock = 1; break;
    }
    // Accumulate in 32-bit, then mask to 14 bits to match the VHDL register
    // width (dma.vhd:129).  The maximum in-wait growth is prescaler*32 =
    // 255*32 = 8160 < 16384, so no in-wait wrap can confuse the gate.
    uint32_t next = static_cast<uint32_t>(dma_timer_s_) +
                    static_cast<uint32_t>(inc_per_clock) *
                    static_cast<uint32_t>(cpu_clocks);
    dma_timer_s_ = static_cast<uint16_t>(next & 0x3FFF);

    // When the burst-mode prescaler wait expires, the DMA must re-arbitrate
    // (VHDL dma.vhd:451-460 returns through START_DMA).  Test 12.5 observes
    // cpu_busreq_n() going back to false after the wait, so drive the
    // arbitration FSM with the current inputs as soon as the gate opens.
    // The wait after a block's LAST byte goes straight to FINISH_DMA with the
    // bus still released (dma.vhd:458-464); execute_burst() finishes it.
    if (phase_ == Phase::WAITING_CYCLES && !prescaler_wait_active()
        && !block_done_()) {
        phase_ = Phase::START_DMA;
        tick_arbitration();
    }
}

// NOTE: snapshot format changed with the cycle-accurate prescaler timer.
// The old `burst_wait_` u16 field has been removed; `turbo_` (u8),
// `dma_timer_s_` (u16), and `in_waiting_cycles_` (bool) are now appended
// at the end.  Old snapshots are not forward-compatible — this is an
// unreleased dev build and there is no schema version in StateReader/
// Writer, so the break is clean.

// GH #27 S5 — the ONE field list (design §9.2). Declaration order IS the
// binary stream order, so it must not be disturbed: the byte-identity gate
// (§17.1) pins these 43 bytes as block 13 of the 2 292 965-byte stream.
//
// The four enums are marshalled through a local `uint8_t`. These four ARE
// `: uint8_t`-backed, so a `reinterpret_cast<uint8_t&>` would work — it is
// not used, because the same idiom then reads identically where an enum has
// no fixed underlying type and is `int`-wide, where it would NOT work
// (`CtcChannel::State`). One idiom that is always right beats two that differ
// by a property of the enum a reader has to go and check.
void Dma::describe_state(jnext::save::StateDesc& d)
{
    d.boolean("dir_a_to_b", dir_a_to_b_);
    d.u16("port_a_addr", port_a_addr_);
    d.u16("block_len", block_len_);
    d.boolean("port_a_is_io", port_a_is_io_);
    d.u8("port_a_addr_mode", port_a_addr_mode_);
    d.u8("port_a_timing", port_a_timing_);
    d.boolean("port_b_is_io", port_b_is_io_);
    d.u8("port_b_addr_mode", port_b_addr_mode_);
    d.u8("port_b_timing", port_b_timing_);
    d.u8("port_b_prescaler", port_b_prescaler_);
    d.boolean("dma_en", dma_en_);
    d.u8("mode", mode_);
    d.u16("port_b_addr", port_b_addr_);
    d.boolean("ce_wait", ce_wait_);
    d.boolean("auto_restart", auto_restart_);
    d.u8("read_mask", read_mask_);
    {
        uint8_t state = static_cast<uint8_t>(state_);
        d.enum8("state", state, kStateNames);
        state_ = static_cast<State>(state);
    }
    d.u16("src", src_);
    d.u16("dst", dst_);
    d.u16("counter", counter_);
    d.boolean("status_at_least_one", status_at_least_one_);
    d.boolean("status_end_of_block", status_end_of_block_);
    {
        uint8_t wr = static_cast<uint8_t>(wr_seq_);
        d.enum8("wr_seq", wr, kWrSeqNames);
        wr_seq_ = static_cast<WrSeq>(wr);
    }
    {
        uint8_t rd = static_cast<uint8_t>(rd_seq_);
        d.enum8("rd_seq", rd, kRdSeqNames);
        rd_seq_ = static_cast<RdSeq>(rd);
    }
    d.u8("reg_temp", reg_temp_);
    d.boolean("z80_compat", z80_compat_);
    d.u8("turbo", turbo_);
    d.u16("dma_timer_s", dma_timer_s_);
    d.boolean("in_waiting_cycles", in_waiting_cycles_);

    // Bus arbitration (appended at the end).
    {
        uint8_t phase = static_cast<uint8_t>(phase_);
        d.enum8("phase", phase, kPhaseNames);
        phase_ = static_cast<Phase>(phase);
    }
    d.boolean("cpu_busreq_n", cpu_busreq_n_);
    d.boolean("cpu_bao_n", cpu_bao_n_);
    d.boolean("cpu_bai_n", cpu_bai_n_);
    d.boolean("bus_busreq_n", bus_busreq_n_);
    d.boolean("dma_delay", dma_delay_);
    d.boolean("daisy_busy", daisy_busy_);

    // zxnDDMA block (GH #630): present only with the option, a configuration
    // constant for the emulator's lifetime, so the 43-byte default block, its
    // pinned stream length and the default `.jns` do not change. Every field
    // declares its reset default, so a `.jns` written without the option loads
    // with it.
    if (ddma_enabled_) {
        d.u8("ddma_flags", ddma_flags_, 0);
        d.u8("ddma_active_flags", active_flags_, 0);
        d.u8("port_a_ext", port_a_ext_, 0);
        d.u8("port_b_ext", port_b_ext_, 0);
        d.u16("row_len", row_len_, 0);
        d.u16("row_count", row_count_, 0);
        d.u16("stride_a", stride_a_, 0);
        d.u16("stride_b", stride_b_, 0);
        d.u8("transparent", transparent_, 0);
        d.u8("fill", fill_, 0);
        d.u8("src_ext", src_ext_, 0);
        d.u8("dst_ext", dst_ext_, 0);
        d.u32("src_row", src_row_, 0);
        d.u32("dst_row", dst_row_, 0);
        d.u16("row_pos", row_pos_, 0);
        d.u16("row_idx", row_idx_, 0);
        {
            uint8_t sq = static_cast<uint8_t>(ddma_seq_);
            d.enum8("ddma_seq", sq, kDdmaSeqNames, 0);
            ddma_seq_ = static_cast<DdmaSeq>(sq);
        }
        d.u16("ddma_cmd_x", ddma_cmd_x_, 0);
    }
}

void Dma::save_state(StateWriter& w) const
{
    jnext::save::save_via_desc(*this, w, /*machine_level=*/false);
}

void Dma::load_state(StateReader& r)
{
    jnext::save::BinReadDesc d(r);
    describe_state(d);
    if (d.failed()) {
        // The only way this fires is an `enum8` ordinal the declaration does
        // not name — a stream and a build that disagree about one of the four
        // FSMs. The field keeps its pre-load value rather than taking a wrong
        // FSM state (§16.1: "a wrong FSM state is not a safe default"), the
        // stream stays in sync (the byte was consumed either way), and the
        // fault is named.
        dma_log()->error("Dma::load_state: the stream does not match this "
                         "build's declaration at '{}'",
                         d.failure() ? d.failure() : "?");
    }
    // The two RESTORE MASKS. They were part of the read expressions
    // (`turbo_ = r.read_u8() & 0x03`, `dma_timer_s_ = r.read_u16() & 0x3FFF`)
    // and a declaration has no room for them, so they move here — applied
    // after the walk, to the same two fields, with the same widths. `turbo_`
    // is the 2-bit cpu_speed (zxnext.vhd:1777; the emulator sets it from the
    // clock before every tick, so a loaded value is never used) and
    // `dma_timer_s_` is the 14-bit burst-mode prescaler timer of
    // device/dma.vhd, so a wider value in the stream is not a state the
    // hardware can be in.
    turbo_       = static_cast<uint8_t>(turbo_ & 0x03);
    dma_timer_s_ = static_cast<uint16_t>(dma_timer_s_ & 0x3FFF);
    // zxnDDMA restore masks (GH #630): bits 7:6 of the flags are not state the
    // hardware keeps (OP-06) and a row start is 24-bit.
    ddma_flags_   = static_cast<uint8_t>(ddma_flags_ & 0x3F);
    active_flags_ = static_cast<uint8_t>(active_flags_ & 0x3F);
    src_row_ &= 0xFFFFFF;
    dst_row_ &= 0xFFFFFF;
}

// ---------------------------------------------------------------------------
// GH #276 B2 §4.3 — the three DMA latches, out of line
//
// `direction` and `mode` are the DMA registers as they stand: R0's A->B flag and
// R4's mode field, which is what §4.3's "direction, mode" name. `src`/`dst` on a
// Start are the block's current addresses (the reload has already run for an
// auto-restart, which is why the End latch above precedes it).
// ---------------------------------------------------------------------------

void Dma::latch_start_() {
    jnext::dbg::LatchEntry e;
    e.kind        = jnext::dbg::EventKind::Dma;
    e.sub_kind    = static_cast<uint8_t>(jnext::dbg::DmaEventKind::Start);
    e.source      = jnext::dbg::EventSource::Dma;
    e.addr        = src_;
    e.page_or_aux = dst_;
    e.aux2        = block_len_;
    e.misc2       = dir_a_to_b_ ? 1 : 0;
    e.misc3       = mode_;
    // GH #26 WP3 (DSL finding F1, manager decision): a Start carries the
    // transfer's I/O endpoints too, as Byte does — which side is a port, in
    // the direction the block will run — so an `on dma start` rule can read
    // IO_SRC / IO_DST (dsl-frontend.md §2.3).
    e.flag_a      = dir_a_to_b_ ? port_a_is_io_ : port_b_is_io_;
    e.flag_b      = dir_a_to_b_ ? port_b_is_io_ : port_a_is_io_;
    debug_state_->latch_event(e);
}

void Dma::latch_end_() {
    jnext::dbg::LatchEntry e;
    e.kind        = jnext::dbg::EventKind::Dma;
    e.sub_kind    = static_cast<uint8_t>(jnext::dbg::DmaEventKind::End);
    e.source      = jnext::dbg::EventSource::Dma;
    e.addr        = src_;
    e.page_or_aux = dst_;
    e.aux2        = block_len_;
    // The BLOCK's total, not this execute_burst() call's: a block spans as many
    // bursts as the prescaler and the bus give it, and `transferred` is the
    // local count of the last one. `counter_` has ALREADY been incremented for
    // the byte that completed the block by the time this runs, so it is the
    // count itself and needs no adjustment.
    e.dma_bytes   = counter_;
    e.misc2       = dir_a_to_b_ ? 1 : 0;
    e.misc3       = mode_;
    debug_state_->latch_event(e);
}

void Dma::latch_byte_(uint16_t src, uint16_t dst, uint8_t val,
                      bool is_io_src, bool is_io_dst) {
    jnext::dbg::LatchEntry e;
    e.kind        = jnext::dbg::EventKind::Dma;
    e.sub_kind    = static_cast<uint8_t>(jnext::dbg::DmaEventKind::Byte);
    e.source      = jnext::dbg::EventSource::Dma;
    e.addr        = src;
    e.page_or_aux = dst;
    e.value       = val;
    e.flag_a      = is_io_src;
    e.flag_b      = is_io_dst;
    debug_state_->latch_event(e);
}
