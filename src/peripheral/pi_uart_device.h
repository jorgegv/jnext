#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "peripheral/joy_uart_link.h"
#include "peripheral/uart_device.h"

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
/// THE LINE SETTINGS. The Pi console listens and talks at 115200 baud, 8N1
/// (`kConsoleBaud`: jnext's own kernel line, pi_qemu.cpp). A UART 1 set to
/// anything else cannot exchange bytes with it: the far end samples every bit
/// at the wrong place. The device asks a probe for UART 1's prescaler and
/// framing and drops the byte, counting it, when `carries()` says no wire
/// would deliver it intact (`.pisend -q` tries 2,000,000 baud, which must not
/// reach the Pi as the `^C`s it sends). Dropping stands in for the garbage a
/// real wire would deliver. The Pi's bytes are paced at ITS rate
/// (`kConsoleFrameTicks`), not the guest's: the sender sets the rate on a wire.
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
        uint32_t prescaler;   ///< full 17-bit prescaler (baud = 28 MHz / prescaler)
        uint8_t  frame;       ///< framing register (port 0x163B)
    };
    using LineProbe = std::function<GuestLine()>;

    enum class Direction { ToPi, ToGuest };

    /// The Pi console's speed: the `console=ttyAMA0,<baud>` of pi_qemu.cpp's
    /// kernel line (row PI-73 pins that they agree). 8N1.
    static constexpr uint32_t kConsoleBaud = 115200;
    /// One Pi byte (10 bits) in 28 MHz ticks: 2431.
    static constexpr uint32_t kConsoleFrameTicks =
        static_cast<uint32_t>((10ull * 28000000ull + kConsoleBaud / 2) / kConsoleBaud);

    /// Would a byte sent in direction `d` reach the far end intact with UART 1
    /// at `prescaler` / `frame`? Pure; derivation in doc/testing/UART-I2C-TEST-PLAN-DESIGN.md
    /// Group 17 (PI-71/72). Baud: the receiver's stop-bit sample must fall
    /// inside the sender's stop bit. Pi to guest: uart_rx.vhd re-centres on the
    /// sender's edges (line 188), so bytes 0x00 and 0xFF bound P to 231..257;
    /// guest to Pi: the Pi samples 9.5 of its own bit periods after the start
    /// edge, P 231..256.
    static bool carries(Direction d, uint32_t prescaler, uint8_t frame);

    /// @param endpoint  the host-side descriptors. Never null.
    explicit PiUartDevice(std::unique_ptr<JoyUartEndpoint> endpoint);
    ~PiUartDevice() override;

    PiUartDevice(const PiUartDevice&)            = delete;
    PiUartDevice& operator=(const PiUartDevice&) = delete;

    void set_connected_probe(ConnectedProbe probe) { connected_ = std::move(probe); }

    /// Guest → Pi: one byte finished transmitting out of UART 1's TX FIFO.
    void receive(uint8_t byte) override;

    /// Once per frame from the host loop: flush and read the descriptors.
    void poll() override;

    /// Per Z80 instruction while host bytes are queued: pace them into UART 1's
    /// RX FIFO at the Pi's own rate. `byte_ticks` (the guest channel's baud) is
    /// deliberately ignored: the Pi transmits at `kConsoleFrameTicks` whatever
    /// UART 1 is set to.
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

private:
    bool connected() const { return !connected_ || connected_(); }

    /// Raise the per-instruction tick gate exactly while there is RX to pace.
    void mirror_gate() { set_tick_wanted(!inert_ && link_.rx_pending()); }

    JoyUartLink    link_;
    ConnectedProbe connected_;
    LineProbe      line_;
    std::size_t    tx_line_mismatch_ = 0;
    std::size_t    rx_line_mismatch_ = 0;
    std::size_t    tx_disconnected_ = 0;
    bool           inert_           = false;
};
