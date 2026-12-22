#pragma once

#include "peripheral/pi_uart_device.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

/// The Pi's PL011 as seen from QEMU's QMP monitor: the speed NextPi has set.
///
/// `--nextpi` runs the Pi under QEMU's raspi0, whose console UART is the Pi end
/// of UART 1. What baud and format that UART runs at is whatever NextPi's
/// software set (stty, termios), and lives in the PL011's IBRD (0x20201024), FBRD
/// (0x20201028) and LCR_H (0x2020102C). This class reads those three words with
/// the HMP command `xp /3wx 0x20201024`, carried by QMP's
/// `human-monitor-command` (JSON with request ids: no prompt or echo to parse).
/// Design: doc/design/NEXTPI-DESIGN.md.
///
/// THE TRANSPORT is a byte stream the owner supplies: a FIFO pair under the
/// launcher's private directory on POSIX, QEMU's stdio pipes on Windows.
/// Non-blocking both ways.
///
/// BOUNDED. `pl011()` is called by the emulation thread once per frame and
/// never waits for more than `reply_wait_ms` (10 ms): a QEMU that does not
/// answer costs one such wait, and then nothing per frame, because one request
/// is outstanding at most and a frame that finds it unanswered just looks again.
/// Its late reply is consumed (matched by id, dropped because the request had timed out).
///
/// HOSTILE INPUT. The stream is data from QEMU, or from whatever binary the
/// user named as `qemu-system-arm`. A reply is trusted only when it is one
/// JSON object whose integer `id` is the outstanding request's and whose
/// `return` is exactly `<hex address>: 0x<h> 0x<h> 0x<h>` (words of at most 8
/// hex digits); anything else, events and greetings included, is skipped. Lines
/// are capped at 4 KiB (an over-long one is discarded to its newline), reads per
/// call at 64 KiB, and the register values are masked to their widths (IBRD 16
/// bits, FBRD 6, LCR_H 8).
///
/// ONE THREAD. The emulation thread calls `pl011()`; `quit()` runs from the
/// launcher's `stop()`, after every Emulator is gone.
class PiMonitor : public PiLineSource {
public:
    /// The byte stream to QEMU's QMP monitor. Both calls return at once.
    class Transport {
    public:
        virtual ~Transport() = default;
        /// At most `cap` bytes; 0 means nothing right now.
        virtual std::size_t read(uint8_t* buf, std::size_t cap) = 0;
        /// At most `len` bytes; the number taken (0: none right now).
        virtual std::size_t write(const uint8_t* buf, std::size_t len) = 0;
    };

    /// Longest line kept; read bytes per call.
    static constexpr std::size_t kMaxLine = 4096;
    static constexpr std::size_t kMaxRead = 64 * 1024;

    explicit PiMonitor(std::unique_ptr<Transport> transport);
    ~PiMonitor() override;

    PiMonitor(const PiMonitor&)            = delete;
    PiMonitor& operator=(const PiMonitor&) = delete;

    /// A fresh reading of the PL011, or false (QEMU not answering yet, or a
    /// reply that does not parse): the caller keeps the last one.
    bool pl011(PiLine& line) override;

    /// Ask QEMU to quit, orderly (the Windows stop). Best effort, bounded.
    void quit();

    /// Test seam: how long one `pl011()` waits for its reply (default 10 ms).
    void set_reply_wait_ms(int ms) { reply_wait_ms_ = ms; }

    /// The 3-word reply of `xp /3wx`, or false when it is not exactly that.
    /// Pure; exposed for tests.
    static bool parse_xp(const std::string& text, PiLine& line);

    /// Bytes buffered for the line being assembled (<= kMaxLine). For tests.
    std::size_t buffered() const { return rx_.size(); }

private:
    void pump();                                  ///< read what is there, handle whole lines
    void handle_line(const std::string& line);
    void flush();                                 ///< write what the transport takes
    void send(const std::string& json);

    std::unique_ptr<Transport> transport_;
    std::string tx_;                  ///< not yet taken by the transport
    std::string rx_;                  ///< the line being assembled
    bool        discarding_ = false;  ///< skipping the rest of an over-long line
    bool        ready_      = false;  ///< qmp_capabilities answered
    int         outstanding_ = -1;    ///< id of the request awaiting its reply, -1 none
    bool        timed_out_   = false; ///< outstanding_'s caller gave up: discard its reading
    int         next_id_     = 1;
    bool        have_       = false;
    PiLine      reading_{0, 0};
    bool        warned_     = false;
    int         reply_wait_ms_ = 10;
};
