#include "pi_uart_device.h"

#include <string>
#include <utility>

PiUartDevice::PiUartDevice(std::unique_ptr<JoyUartEndpoint> endpoint)
    : link_(std::move(endpoint), /*connector=*/0) {
    link_.set_byte_sink([this](uint8_t byte) {
        // The byte has finished arriving on the Pi's TX pin; it leaves its batch
        // whatever becomes of it.
        Batch b{0, pi_line_, pi_line_};
        if (!batches_.empty()) {
            b = batches_.front();
            if (b.count > 0 && --batches_.front().count == 0) batches_.pop_front();
        }
        // Whether UART 1 is listening to that pin is the NR 0xA0 GPIO mux's
        // decision; when it is not, the byte is lost on the wire, exactly as it
        // is on hardware.
        if (!connected()) {
            link_.note_dropped();
            return;
        }
        if (line_) {
            // Sent at the Pi's line of the reading before or after the batch
            // (class comment): it crosses when UART 1 matches either.
            const GuestLine l = line_();
            if (!carries(Direction::ToGuest, l, b.prev) && !carries(Direction::ToGuest, l, b.now)) {
                ++rx_line_mismatch_;
                return;
            }
        }
        send_to_guest(byte);
        link_.note_delivered();
    });
}

PiUartDevice::~PiUartDevice() = default;

void PiUartDevice::receive(uint8_t byte) {
    // The guest transmitted on UART 1. With the GPIO mux not routing it to the
    // Pi's RX pin, nothing on the far end hears it.
    if (!connected()) {
        ++tx_disconnected_;
        return;
    }
    if (line_) {
        const GuestLine l = line_();
        if (!carries(Direction::ToPi, l, pi_line_)) {
            ++tx_line_mismatch_;
            return;
        }
    }
    link_.send_to_host(byte);
}

namespace {

constexpr uint64_t kBaudClock = 4ull * PiUartDevice::kPl011Clock;   // baud = this / divisor

/// A frame's shape: data bits, parity (enabled, odd/even, stuck), stop bits.
struct Shape {
    unsigned d;
    bool     parity;
    bool     odd;
    bool     stick;
    unsigned stop;
    unsigned lead() const { return 1 + d + (parity ? 1 : 0); }   // bit slots before the stop bit(s)
};

// UART 1's framing register (port 0x163B): bits 4:3 data bits - 5, bit 2 parity,
// bit 1 odd, bit 0 second stop bit.
Shape next_shape(uint8_t f) {
    return {5u + ((f >> 3) & 3u), (f & 0x04) != 0, (f & 0x02) != 0, false, 1u + (f & 1u)};
}

// The PL011's LCR_H: bits 6:5 WLEN, bit 7 SPS, bit 3 STP2, bit 2 EPS, bit 1 PEN.
Shape pi_shape(uint8_t l) {
    return {5u + ((l >> 5) & 3u), (l & 0x02) != 0, (l & 0x04) == 0, (l & 0x80) != 0,
            1u + ((l >> 3) & 1u)};
}

bool has_speed(const PiLine& pi) { return pi.divisor >= 64; }

}  // namespace

uint32_t PiUartDevice::pi_baud(const PiLine& line) {
    return has_speed(line) ? static_cast<uint32_t>(kBaudClock / line.divisor) : 0;
}

std::string PiUartDevice::describe_format(const PiLine& line) {
    const Shape s = pi_shape(line.lcr_h);
    char par = 'N';
    if (s.parity) par = s.stick ? (s.odd ? 'M' : 'S') : (s.odd ? 'O' : 'E');
    return std::to_string(s.d) + par + std::to_string(s.stop);
}

uint32_t PiUartDevice::clk28_hz(uint8_t timing) {
    // nextreg.txt 0x11. 7 cannot be read (zxnext.vhd:5208-5217 stores "000" for it).
    static constexpr uint32_t hz[7] = {28000000, 28571429, 29464286, 30000000,
                                       31000000, 32000000, 33000000};
    const unsigned t = timing & 7u;
    return t < 7 ? hz[t] : hz[0];
}

uint32_t PiUartDevice::pi_byte_ticks(const PiLine& line, uint32_t clk28) {
    const Shape s = pi_shape(line.lcr_h);
    const uint64_t bits = s.lead() + s.stop;
    const uint64_t num  = bits * clk28 * static_cast<uint64_t>(line.divisor);
    const uint64_t t    = (num + kBaudClock / 2) / kBaudClock;
    return t == 0 ? 1 : static_cast<uint32_t>(t > 0xFFFFFFFFull ? 0xFFFFFFFFull : t);
}

bool PiUartDevice::carries(Direction d, const GuestLine& g, const PiLine& pi) {
    const uint64_t P = g.prescaler;
    const uint64_t M = g.clk28;
    const uint64_t D = pi.divisor;
    if (P == 0 || !has_speed(pi)) return false;
    const Shape n = next_shape(g.frame);
    const Shape p = pi_shape(pi.lcr_h);
    // One Pi bit is T = M*D / (4 * 48e6) ticks of the guest's clock; everything
    // below is compared as products of integers (kBaudClock * T = M * D).
    if (d == Direction::ToGuest) {
        // uart_rx.vhd re-centres on the sender's first edge of each period (line
        // 188) and samples the stop bit(s) after its start-bit half period. The
        // framing must agree, or the receiver samples the wrong bit.
        if (n.d != p.d || n.parity != p.parity || n.stop > p.stop) return false;
        if (n.parity && (p.stick || n.odd != p.odd)) return false;
        // Worst cases: byte 0x00 (no edge: the first stop sample at (lead + 0.5)
        // Next bits must be at or after the Pi's lead bits), byte 0xFF (one edge
        // at T: the last stop sample, (m - 0.5) Next bits on, must precede the
        // end of the Pi's stop bits).
        const uint64_t lead = n.lead();
        const uint64_t m    = lead + n.stop - 1;
        return (2 * lead + 1) * P * kBaudClock >= 2 * lead * M * D
            && (2 * m - 1) * P * kBaudClock < 2 * (lead + p.stop - 1) * M * D;
    }
    // Guest to Pi: the PL011 counts from the start edge with no mid-frame resync,
    // sampling the first stop bit at (lead + 0.5) of its own bit periods, which
    // must fall in the guest's bit of that number. Parity or stop errors on the
    // Pi do not lose the byte (Linux delivers it flagged), so only the data bits
    // must agree.
    if (n.d != p.d) return false;
    const uint64_t lead = p.lead();
    return 2 * lead * P * kBaudClock <= (2 * lead + 1) * M * D
        && (2 * lead + 1) * M * D < 2 * (lead + 1) * P * kBaudClock;
}

void PiUartDevice::poll() {
    const std::size_t before = link_.received();
    link_.poll();
    // The Pi's line is read AFTER the drain, every live frame (the bracket needs
    // the previous frame's reading), never while the replay gate holds the link.
    if (!inert_ && pi_probe_) {
        PiLine r;
        if (pi_probe_(r)) pi_line_ = r;
    }
    if (!link_.rx_pending()) {
        // Nothing left to pace: every earlier batch is consumed, or discarded
        // with the queue when the peer went away.
        batches_.clear();
    } else if (const std::size_t got = link_.received() - before; got > 0) {
        batches_.push_back({got, prev_line_, pi_line_});
    }
    prev_line_ = pi_line_;
    mirror_gate();
}

void PiUartDevice::tick(uint32_t master_cycles, uint32_t byte_ticks) {
    (void)byte_ticks;   // the Pi's rate, not the guest's: see the header
    // The head batch's line, the one UART 1 matches (earlier reading first).
    PiLine pace = pi_line_;
    uint32_t clk28 = 28000000;
    if (!batches_.empty()) {
        pace = batches_.front().now;
        if (line_) {
            const GuestLine l = line_();
            clk28 = l.clk28;
            if (carries(Direction::ToGuest, l, batches_.front().prev)) pace = batches_.front().prev;
        }
    } else if (line_) {
        clk28 = line_().clk28;
    }
    link_.tick(master_cycles, pi_byte_ticks(pace, clk28));
    mirror_gate();
}

void PiUartDevice::set_inert(bool inert) {
    inert_ = inert;
    link_.set_inert(inert);
    mirror_gate();
}
