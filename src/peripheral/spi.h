#pragma once
#include <cstdint>
#include <array>

namespace jnext { namespace save { class StateDesc; } }

/// Pure virtual interface for SPI device backends (SD card, flash, etc.).
class SpiDevice {
public:
    virtual ~SpiDevice() = default;

    /// Exchange one byte: transmit tx, return the response byte.
    virtual uint8_t exchange(uint8_t tx) = 0;

    /// Receive a byte from host (command/data write path).
    /// Returns the MISO byte the device drives during this transfer
    /// (VHDL: full-duplex SPI — every write is also a read).
    /// Default implementation calls exchange() for compatibility.
    virtual uint8_t receive(uint8_t tx) { return exchange(tx); }

    /// Send next response byte to host (read path).
    /// Default implementation calls exchange(0xFF) for compatibility.
    virtual uint8_t send() { return exchange(0xFF); }

    /// Called when chip select is deasserted (CS goes high).
    /// Devices should reset their SPI protocol state.
    virtual void deselect() {}
};

/// SPI Master — byte-level exchange interface for SD card / flash access.
///
/// Emulates the hardware SPI master at the port level:
///   Port 0xE7 — chip select (active-low CS lines)
///   Port 0xEB — data register (write starts transfer, read returns result)
///
/// The VHDL implementation (serial/spi_master.vhd) shifts 8 bits MSB-first
/// with CPOL=0, CPHA=0.  For emulation purposes the transfer is instantaneous:
/// writing to the data port immediately performs the full byte exchange via
/// the attached device backend.  A begin stamp (GH #635) gives spi_wait_n()
/// and the DMA cycle length their time.
///
/// VHDL reference: serial/spi_master.vhd, zxnext.vhd (port decode)
class SpiMaster {
public:
    /// Maximum number of CS lines (devices) supported.
    static constexpr int kMaxDevices = 4;

    SpiMaster();

    void reset();

    /// Attach a device backend to a chip-select ID (0-3).
    /// The SpiMaster does NOT own the device — caller manages lifetime.
    void attach_device(int cs_id, SpiDevice* device);

    // ── Port handlers ─────────────────────────────────────────────

    /// Port 0xE7 write — set chip select state.
    /// Directly stores the CS register value.  Bit 0 active-low selects
    /// the SD card (cs_id 0).
    void write_cs(uint8_t val);

    /// Port 0xE7 read — return current CS state.
    uint8_t read_cs() const;

    // ── NR 0x0A bit 5: SD-card swap ───────────────────────────────
    /// When true, inverts the SD0/SD1 decoding on port 0xE7 writes
    /// (VHDL zxnext.vhd:3308-3322 — `cpu_do_swap` XORs bits 1:0 with
    /// `nr_0a_sd_swap` for the SD-select match only).
    void set_sd_swap(bool v);
    bool sd_swap() const { return sd_swap_; }

    // ── Flash-CS gate (NR 0x03 config_mode / NR 0x02 reset_type bit 2) ─
    /// VHDL zxnext.vhd:3319 gates the X"7F" Flash-select decode on
    /// `(nr_03_config_mode='1') OR (nr_02_reset_type(2)='1')`. Outside that
    /// gate, `cpu_do=X"7F"` is silently rewritten to "all deselected" (port
    /// _e7_reg => all-ones, line 3322). Producers (Emulator) must feed the
    /// composite gate via `set_flash_cs_enable` whenever either VHDL signal
    /// changes. Pass-8 verify-audit (2026-05-09): pre-fix dropped X"7F" to
    /// 0xFF unconditionally, blocking Flash access in config-mode (the only
    /// legal entry path the firmware actually uses for FPGA-flash IPL
    /// operations). Class-(b) → resolved.
    void set_flash_cs_enable(bool v) { flash_cs_enable_ = v; }
    bool flash_cs_enable() const { return flash_cs_enable_; }

    /// Port 0xEB write — start an SPI transfer.
    /// The byte is exchanged with the currently selected device (if any)
    /// and the received byte is stored for a subsequent read_data() call.
    /// `edge` is the CLK_CPU edge, counted from the start of the current slot, at which the
    /// master sees the strobe and begins (GH #635); 0 outside an instruction.
    ///
    /// KNOWN DIVERGENCE FROM VHDL (owner WONT, GH #201, ST-08): a CPU access that lands inside the
    /// 16-clock busy window of a running exchange is ignored by the hardware (spi_master.vhd:82,
    /// spi_begin needs idle or state_last). Here it still exchanges. Likewise a chip-select change inside
    /// a running exchange moves the remaining bits to the new slave on hardware; here the whole byte went
    /// to the slave selected at the begin.
    void write_data(uint8_t val, int32_t edge = 0);

    /// Port 0xEB read — triggers a new SPI transfer with MOSI=0xFF
    /// (matching VHDL: i_spi_rd starts a transfer) and returns the result.
    uint8_t read_data(int32_t edge = 0);

    // ── Time (GH #635) ────────────────────────────────────────────
    // The master is a byte-level model plus a begin stamp; there is no 16-step FSM (GH #201).
    // Time is counted in CLK_CPU rising edges (spi_master.vhd:89-100 runs on i_CLK_CPU), which excludes
    // the 48K/128K clock-stop stretches and includes WAIT clocks. Edges are numbered from the start of
    // the current slot; advance() moves the origin to the next slot.

    /// A slot of `edges` CLK_CPU edges has ended (the same count the DMA prescaler timer ticks).
    void advance(uint32_t edges);

    /// Edges from the latest begin to the current slot's first edge, saturated at kIdle.
    int32_t since_begin() const { return since_begin_; }

    /// Saturation value of since_begin(): the master is idle (state_last_d clear) from this on.
    static constexpr int32_t kIdle = 17;

    /// VHDL `o_spi_wait_n <= state_idle or state_last_d` (serial/spi_master.vhd:177): the level during the
    /// clock after edge `t`. The latest exchange began at L = -since_begin(); state_last is reached 16
    /// edges after, state_last_d one clock later.
    bool spi_wait_n(int32_t t = 0) const { return t >= 16 - since_begin_; }

    /// First edge at which a DMA cycle held by spi_wait_n may end: the edge after state_last (X + 1).
    int32_t wait_release_edge() const { return 17 - since_begin_; }

    /// DMA cycle on 0xEB starting at edge `start` whose end without the SPI is `natural` (both CLK_CPU edges,
    /// dma.vhd:147-155, 337-356, 407-436): the edge it ends at.
    /// - Idle master (the first edge that sees the strobe is past state_last): the strobe starts one exchange and,
    ///   still held at state_last, a second one (core 3.02.03; fixed by 3.02.04): 18 clocks.
    /// - Busy master, cycle already in READ_4/WRITE_4 at state_last (natural <= X + 1): one exchange begun at
    ///   state_last X, cycle ends at X + 1.
    /// - Busy master, longer cycle (natural > X + 1: reset timing "01" or "00" starting close to X): the strobe is
    ///   still held when state_last_d drops, so exchanges at X and X + 16 and the cycle ends at X + 17.
    int32_t dma_strobe_end(int32_t start, int32_t natural) const;

    /// DMA read / write cycle on 0xEB (see dma_strobe_end). A read returns the byte miso_dat holds at the latch.
    uint8_t dma_read_data(int32_t start, int32_t natural);
    void dma_write_data(uint8_t val, int32_t start, int32_t natural);

    void save_state(class StateWriter& w) const;
    void load_state(class StateReader& r);

    /// GH #27 S5 — the ONE field list (design §9.2). `save_state` /
    /// `load_state` are both a walk of this declaration, so the rewind
    /// stream and a `.jns` cannot disagree about which fields exist.
    void describe_state(jnext::save::StateDesc& d);

private:
    uint8_t cs_ = 0xFF;          // CS register — all lines deasserted (active-low)
    // V12-DIVMMC-01-NIT (Pass-12 fix-of-reviewer, 2026-05-10): align first-
    // boot default with VHDL signal-declaration initial value. VHDL
    // serial/spi_master.vhd:74 declares
    //   signal miso_dat : std_logic_vector(7 downto 0) := (others => '0');
    // which is the FPGA-bitstream-load initial value (0x00) — what real
    // hardware surfaces on the first port-0xEB read before any SPI transfer
    // has completed. The synchronous-reset clause at spi_master.vhd:159-168
    // would set miso_dat to all-ones on `i_reset='1'`, but zxnext.vhd:3285
    // hardwires `i_reset => '0'` so that clause never fires (see V12-
    // DIVMMC-01 fix in spi.cpp). Pre-fix member-init was 0xFF — diverged
    // from VHDL's bitstream-load default whenever a caller read port 0xEB
    // before issuing any SPI write. Practical impact on the boot path is
    // nil (firmware always issues a CMD before reading), but VHDL-
    // faithfulness was the wrong way around. Per the "0 pending of any
    // class" honest-convergence rule the NIT is now resolved.
    uint8_t rx_data_ = 0x00;     // last byte received from device (VHDL miso_dat init = 0x00)
    uint8_t rx_prev_ = 0x00;     // GH #635: miso_dat before the latest exchange's result landed
    int32_t since_begin_ = kIdle;  // GH #635: see since_begin()
    bool    sd_swap_ = false;    // NR 0x0A bit 5 — invert SD0/SD1 mapping
    bool    flash_cs_enable_ = false;  // VHDL zxnext.vhd:3319 composite gate

    std::array<SpiDevice*, kMaxDevices> devices_{};  // attached backends (non-owning)

    /// Return the device for the currently active CS, or nullptr if none.
    SpiDevice* active_device() const;

    /// One byte-level exchange: the result becomes rx_data_, the previous one rx_prev_.
    void exchange_(bool is_read, uint8_t val);
    /// The outcome of a DMA strobe on 0xEB: the end edge, the begin edge of the last exchange (the stamp), and
    /// whether two exchanges run.
    struct DmaStrobe { int32_t end; int32_t stamp; bool two; };
    DmaStrobe dma_strobe_(int32_t start, int32_t natural) const;
};
