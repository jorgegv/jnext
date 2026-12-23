#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>

#include "peripheral/joy_uart_link.h"
#include "peripheral/uart_device.h"

/// The Pi's PL011 line as read: `divisor` = 64 * IBRD + FBRD, so the baud is
/// 4 * UARTCLK / divisor, and LCR_H (word length, parity, stop bits). A divisor
/// below 64 (IBRD 0) is a Pi whose UART is not set up yet: it has no speed and
/// nothing crosses in either direction.
struct PiLine {
    uint32_t divisor;
    uint8_t  lcr_h;
    bool operator==(const PiLine& o) const { return divisor == o.divisor && lcr_h == o.lcr_h; }
    bool operator!=(const PiLine& o) const { return !(*this == o); }
};

/// Reads the Pi's PL011 (core/pi_monitor.h implements it over QMP). True with
/// `line` filled for a fresh reading; false keeps the last one.
class PiLineSource {
public:
    virtual ~PiLineSource() = default;
    virtual bool pl011(PiLine& line) = 0;
};

/// The Raspberry Pi on the GPIO header, as a LIVE host endpoint on UART 1
/// (NextPi, `--nextpi`). Design: doc/design/NEXTPI-DESIGN.md.
///
/// The Next talks to its Raspberry Pi (NextPi) over UART 1, whose module
/// end is the Pi GPIO header (uart_device.h: UART 0 is the ESP, UART 1 the Pi).
/// jnext does not emulate the Pi; it hands the wire to the host, where a real
/// NextPi — on real hardware or under QEMU — or any serial program can answer.
///
/// IT IS A `UartDevice`, unlike the joystick cable it borrows its plumbing from.
/// `JoyUartLink`'s header explains why that cable cannot be one: it has no
/// channel of its own. The Pi has exactly one, so it attaches like the ESP does
/// and inherits that seam whole — TX at byte boundaries through `receive()`,
/// paced RX through `tick()`, the joystick mux's isolation of UART 1
/// (`Uart::attach_device`'s sink drops what the Pi sends while NR 0x0B gives
/// the channel to the joystick connector), and no loopback while attached.
///
/// THE HOST HALF IS `JoyUartLink`, reused rather than copied: the non-blocking
/// descriptors, the bounded queues, peer loss and the replay gate are the
/// same problem with the same
/// answer, and that class is already tested against real FIFOs and ptys. Its
/// `connector` is meaningless here and fixed at 0.
///
/// THE GPIO GATE. The Pi's pins reach UART 1 only through the NR 0xA0 GPIO mux:
/// bit 4 and bit 5 select whether UART 1 is on GPIO 14/15 at all and which way
/// round its RX and TX are wired. A Pi needs them crossed against a Pi HAT's
/// orientation, and NextPi's own tools (`.pisend`) write NR 0xA0 = 0x30 before
/// talking to it. So the device asks a probe — installed by the owner, which
/// knows NR 0xA0 — whether the wire is connected, and drops bytes in both
/// directions when it is not, counting them so the loss is visible. With no
/// probe installed the wire is always connected, which is what a unit test of
/// the plumbing wants.
///
/// THE LINE SETTINGS. The Pi's end of the cable is the PL011 of QEMU's raspi0,
/// and it keeps whatever speed and format NextPi's software sets (stty,
/// termios). jnext reads the PL011's IBRD, FBRD and LCR_H over QEMU's QMP
/// monitor (`PiLineSource`, core/pi_monitor.h), once per frame, and models the
/// wire between the two UARTs: a byte crosses only when the receiver samples it
/// inside the sender's frame (`carries()`), judged with the Next's UART 1 as
/// the guest programmed it, its clock being the one of the current video timing
/// (NR 0x11). A byte that would arrive garbled is dropped and counted: dropping
/// stands in for the garbage a real wire would deliver (`.pisend -q` tries
/// 2,000,000 baud, which must not reach a Pi at 115200 as the `^C`s it sends).
/// Until the first reading, and whenever there is no monitor (unit tests, a
/// hand-built config), the Pi is at `kBootLine`, the kernel's console line.
/// The Pi's bytes are paced at ITS rate (`pi_byte_ticks`), not the guest's: the
/// sender sets the rate on a wire.
///
/// THE ORDER OF THE READING. Each frame drains the pipe FIRST and reads the
/// registers AFTER. The bytes drained at frame k were sent after reading k-1
/// and before reading k, so each batch is judged against the readings on both
/// sides of it (`Batch`): exact when they agree, which is every frame but the
/// one of a speed change, where a byte that crosses at either speed is let
/// through. One reading per batch cannot order a switch against bytes that
/// arrived in the same frame interval (a debugger pause between a reply and the
/// switch that follows it would drop the reply).
///
/// NOTHING HERE IS SERIALISED, for the reasons `JoyUartLink` and
/// `EspUartAdapter::set_inert` give: a live peer cannot be snapshotted or
/// rewound. The owner holds the device INERT while a replay re-executes frames.
class PiUartDevice : public UartDevice {
public:
    /// "Is the wire between UART 1 and the Pi connected right now?"
    using ConnectedProbe = std::function<bool()>;

    /// UART 1's line settings as the guest programmed them.
    struct GuestLine {
        uint32_t prescaler;   ///< full 17-bit prescaler (baud = clk28 / prescaler)
        uint8_t  frame;       ///< framing register (port 0x163B)
        uint32_t clk28;       ///< the system clock of the current video timing (NR 0x11), Hz
    };
    using LineProbe = std::function<GuestLine()>;

    enum class Direction { ToPi, ToGuest };

    /// The clock the guest kernel programs the PL011 divisor for (raspi0's UART clock).
    static constexpr uint32_t kPl011Clock = 48000000;
    /// The Pi console's speed: the `console=ttyAMA0,<baud>` of pi_qemu.cpp's
    /// kernel line (row PI-73 pins that they agree). 8N1.
    static constexpr uint32_t kConsoleBaud = 115200;
    /// LCR_H of a 8N1 line with the FIFOs on, which Linux's pl011 driver writes.
    static constexpr uint8_t kLcrh8N1 = 0x70;
    /// The Pi's line until it is read, and without a monitor: Linux's divisor for
    /// `console=ttyAMA0,115200` (DIV_ROUND_CLOSEST(4 * 48e6, 115200) = 1667, IBRD 26
    /// FBRD 3), 8N1.
    static constexpr PiLine kBootLine = {
        static_cast<uint32_t>((4ull * kPl011Clock + kConsoleBaud / 2) / kConsoleBaud), kLcrh8N1};
    /// One Pi byte at the boot line in 28 MHz ticks: 2431.
    static constexpr uint32_t kConsoleFrameTicks = 2431;

    /// The PL011's own baud for `line` (floor; 0 for a Pi with no speed).
    static uint32_t pi_baud(const PiLine& line);
    /// "8N1", "7E1", "8O2": the format `line.lcr_h` selects.
    static std::string describe_format(const PiLine& line);

    /// The system clock (Hz) of NR 0x11's video timing `timing & 7`: nextreg.txt
    /// 0x11 (zxnext.vhd:5208-5217 makes 7 unreachable; mapped to the base 28 MHz).
    static uint32_t clk28_hz(uint8_t timing);

    /// One Pi byte (start, data, parity, stop bits) in 28 MHz ticks of a clock of
    /// `clk28` Hz, rounded, at least 1.
    static uint32_t pi_byte_ticks(const PiLine& line, uint32_t clk28);

    /// Would a byte sent in direction `d` reach the far end intact, with UART 1 as
    /// `g` and the Pi's UART as `pi`? Pure; derivation in
    /// doc/testing/UART-I2C-TEST-PLAN-DESIGN.md Group 17 (PI-71/72, PI-77..81).
    /// Pi to guest: uart_rx.vhd re-centres on the sender's edges (line 188), so
    /// bytes 0x00 and 0xFF bound the window; the framing must be the same (data
    /// bits, parity, its sense), the Next's stop bits no more than the Pi's.
    /// Guest to Pi: the PL011 samples from the start edge with no resync, so the
    /// stop sample of its own frame must fall in the matching bit of the guest's;
    /// only the data bits must agree (a parity or stop error does not lose the
    /// byte on the Pi).
    static bool carries(Direction d, const GuestLine& g, const PiLine& pi);

    /// @param endpoint  the host-side descriptors. Never null.
    explicit PiUartDevice(std::unique_ptr<JoyUartEndpoint> endpoint);
    ~PiUartDevice() override;

    PiUartDevice(const PiUartDevice&)            = delete;
    PiUartDevice& operator=(const PiUartDevice&) = delete;

    void set_connected_probe(ConnectedProbe probe) { connected_ = std::move(probe); }

    /// Guest → Pi: one byte finished transmitting out of UART 1's TX FIFO.
    void receive(uint8_t byte) override;

    /// Once per frame from the host loop: flush and read the descriptors, THEN
    /// read the Pi's line (see the class comment for the order).
    void poll() override;

    /// Per Z80 instruction while host bytes are queued: pace them into UART 1's
    /// RX FIFO at the Pi's own rate. `byte_ticks` (the guest channel's baud) is
    /// deliberately ignored: the Pi transmits at `pi_byte_ticks()` of its line
    /// whatever UART 1 is set to. A batch boundary inside one call paces at most
    /// one byte (under one instruction's time) at the previous batch's rate.
    void tick(uint32_t master_cycles, uint32_t byte_ticks) override;

    /// REPLAY GATE — see `JoyUartLink::set_inert`. Also holds the tick gate down.
    void set_inert(bool inert);

    /// "pty <slave path>" or "FIFO pair ...", for the startup log line.
    const std::string& describe() const { return link_.describe(); }

    /// The host link, for counters and fault reporting. Its `dropped()` counts
    /// Pi bytes that arrived while the GPIO gate was CLOSED, i.e. lost on a wire
    /// the Next was not listening to; `delivered()` counts those handed to UART 1.
    const JoyUartLink& link() const { return link_; }

    /// Guest bytes the Pi never heard because the GPIO gate was closed.
    std::size_t tx_disconnected() const { return tx_disconnected_; }

    /// Guest bytes dropped because UART 1's baud or framing was not the Pi's
    /// (gate open). Counted after, never instead of, `tx_disconnected()`.
    std::size_t tx_line_mismatch() const { return tx_line_mismatch_; }
    /// Pi bytes dropped for the same reason in the other direction.
    std::size_t rx_line_mismatch() const { return rx_line_mismatch_; }

    /// Without a probe the line always carries (unit tests of the plumbing).
    void set_line_probe(LineProbe probe) { line_ = std::move(probe); }

    /// "Read the Pi's PL011 now" (true = a fresh reading). Without one the Pi
    /// stays at `kBootLine`.
    using PiLineProbe = std::function<bool(PiLine&)>;
    void set_pi_line_probe(PiLineProbe probe) { pi_probe_ = std::move(probe); }

    /// The Pi's line as last read (`kBootLine` before the first reading).
    const PiLine& pi_line() const { return pi_line_; }

private:
    bool connected() const { return !connected_ || connected_(); }

    /// Raise the per-instruction tick gate exactly while there is RX to pace.
    void mirror_gate() { set_tick_wanted(!inert_ && link_.rx_pending()); }

    /// The bytes one poll drained, with the Pi's line read before and after.
    struct Batch {
        std::size_t count;
        PiLine      prev;
        PiLine      now;
    };

    JoyUartLink    link_;
    ConnectedProbe connected_;
    LineProbe      line_;
    PiLineProbe    pi_probe_;
    PiLine         pi_line_ = kBootLine;
    PiLine         prev_line_ = kBootLine;
    std::deque<Batch> batches_;   ///< oldest first; counts sum to the link's queue
    std::size_t    tx_line_mismatch_ = 0;
    std::size_t    rx_line_mismatch_ = 0;
    std::size_t    tx_disconnected_ = 0;
    bool           inert_           = false;
};
