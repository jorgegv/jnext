#include "pi_uart_device.h"

#include <utility>

PiUartDevice::PiUartDevice(std::unique_ptr<JoyUartEndpoint> endpoint)
    : link_(std::move(endpoint), /*connector=*/0) {
    link_.set_byte_sink([this](uint8_t byte) {
        // The byte has finished arriving on the Pi's TX pin. Whether UART 1 is
        // listening to that pin is the NR 0xA0 GPIO mux's decision; when it is
        // not, the byte is lost on the wire, exactly as it is on hardware.
        if (!connected()) {
            link_.note_dropped();
            return;
        }
        if (line_) {
            const GuestLine l = line_();
            if (!carries(Direction::ToGuest, l.prescaler, l.frame)) {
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
        if (!carries(Direction::ToPi, l.prescaler, l.frame)) {
            ++tx_line_mismatch_;
            return;
        }
    }
    link_.send_to_host(byte);
}

bool PiUartDevice::carries(Direction d, uint32_t prescaler, uint8_t frame) {
    constexpr uint64_t M = 28000000ull;
    constexpr uint64_t b = kConsoleBaud;
    const uint64_t P = prescaler;
    if (P == 0) return false;
    if (d == Direction::ToGuest) {
        // Pi sends (bit T = M/b ticks); uart_rx.vhd re-centres on the sender's
        // first edge of each period (line 188), so the worst cases are byte
        // 0x00 (no edge: stop sample at 9.5P must be >= 9T, so P >= 231) and
        // 0xFF (one edge at T: stop sample at T + 8.5P must be < 10T, so
        // 17*P*b < 18*M, P <= 257).
        if (!(18 * M <= 19 * P * b && 17 * P * b < 18 * M)) return false;
        // 8N1 only (bit 1, odd parity, is moot with parity off): parity or a
        // second stop bit makes uart_rx.vhd sample the wrong bit.
        return (frame & 0x1D) == 0x18;
    }
    // Guest sends (bit P ticks); the Pi's receiver counts from the start edge
    // with no mid-frame resync, sampling the stop bit at 9.5 of its own
    // M/b-tick periods: 9 <= 9.5*M/(b*P) < 10 guest bit periods.
    if (!(18 * P * b <= 19 * M && 19 * M < 20 * P * b)) return false;
    // The Pi needs 8 data bits (bits 4:3 = 11); parity or extra stop bits
    // leave the 8 data samples intact.
    return (frame & 0x18) == 0x18;
}

void PiUartDevice::poll() {
    link_.poll();
    mirror_gate();
}

void PiUartDevice::tick(uint32_t master_cycles, uint32_t byte_ticks) {
    (void)byte_ticks;   // the Pi's rate, not the guest's: see the header
    link_.tick(master_cycles, kConsoleFrameTicks);
    mirror_gate();
}

void PiUartDevice::set_inert(bool inert) {
    inert_ = inert;
    link_.set_inert(inert);
    mirror_gate();
}
