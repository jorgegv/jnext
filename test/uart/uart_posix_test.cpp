// UART integration rows that need POSIX facilities (GH #214).
//
// The rows that used to close uart_integration_test and have no Windows
// counterpart live here, `# os: posix` in test/unit-tests.conf:
//
//   * JOY-15..22  the joystick-port cable over real FIFOs and a pty
//                 (--joy-uart-rx/-tx, --joy-uart-pty), which joy_uart_link.cpp
//                 refuses on Windows;
//   * PI-*        the live Raspberry Pi serial link (--nextpi): FIFOs, a
//                 stand-in qemu-system-arm started as a child process, file
//                 descriptor inheritance, kill(2), signals.
//
// Rows, IDs and assertions are unchanged; the scaffolding is shared with
// uart_integration_test through uart_integration_includes.h + uart_integration_helpers.h.
//
// Run: ./build/test/uart_posix_test

#include "uart_integration_includes.h"

// ── Test infrastructure ───────────────────────────────────────────────

namespace {

int g_pass  = 0;
int g_fail  = 0;
int g_total = 0;

struct Result {
    std::string group;
    std::string id;
    std::string desc;
    bool        passed;
    std::string detail;
};

std::vector<Result> g_results;
std::string         g_group;

struct SkipNote {
    const char* id;
    const char* reason;
};
std::vector<SkipNote> g_skipped;

void set_group(const char* name) { g_group = name; }

void check(const char* id, const char* desc, bool cond,
           const std::string& detail = {}) {
    report_row_id(id);
    ++g_total;
    Result r{g_group, id, desc, cond, detail};
    g_results.push_back(r);
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("  FAIL %s: %s", id, desc);
        if (!detail.empty()) std::printf(" [%s]", detail.c_str());
        std::printf("\n");
    }
}

// printf-style detail formatter for check() callers that need runtime values.
static std::string fmt(const char* f, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(buf, sizeof(buf), f, ap);
    va_end(ap);
    return std::string(buf);
}

std::string hex2(uint8_t v) {
    char buf[8];
    std::snprintf(buf, sizeof(buf), "0x%02x", v);
    return buf;
}

// Space-separated hex render of a byte stream, for JOY-* failure details.
std::string bytes_hex(const std::vector<uint8_t>& bytes) {
    std::string out;
    for (uint8_t b : bytes) {
        if (!out.empty()) out += ' ';
        out += hex2(b);
    }
    return out;
}

} // namespace

#include "uart_integration_helpers.h"
#include "audio_log_capture.h"
#include "nextpi_support.h"   // nxs::UartLogCapture

static void test_joy_uart_cable_posix() {
    set_group("JOY");

    // ── JOY-15 — THE TWO DIRECTIONS ARE GATED DIFFERENTLY, and that asymmetry
    // is the VHDL's:
    //
    //   * RX is connector-selected. `joy_uart_rx <= ((not nr_0b_joy_iomode(0))
    //     and not i_JOY_LEFT(5)) or (nr_0b_joy_iomode(0) and not
    //     i_JOY_RIGHT(5))` (zxnext.vhd:3538) — bit 4 picks ONE socket's pin to
    //     listen on.
    //   * TX is not. `o_JOY_IO_MODE_PIN_7` (zxnext.vhd:1593) has no connector
    //     selection anywhere in it; the board presents it to whichever socket
    //     `o_joy_select` currently points at, and in io mode that free-runs
    //     (`state <= "1111100" & state_next(1 downto 0)`, o_joy_select <=
    //     state(1) — md6_joystick_connector_x2.vhd:109,117), alternating every
    //     two CLK_28 ticks while one bit at 115200 lasts 243 of them. Both
    //     sockets therefore see the transmitted bit.
    //
    // So a cable in the socket bit 4 does NOT select can still HEAR the Next
    // while being unable to be heard by it. Copying the RX gate onto the TX
    // path — the obvious-looking symmetry — would silently half-break exactly
    // that rig, and nothing else in this suite would notice.
    {
        TempFifoCable cable("asym");
        Emulator emu;
        emu.init(link_config(cable.base(), /*connector=*/0));      // cable in joy 1
        const bool attached = cable.attach();

        // NR 0x0B bit 4 = 1 selects joy 2 — the OTHER socket.
        cable.send({0x11, 0x22});
        guest_transmit_frame(emu, 0xB0, 0, 0x99);
        emu.nextreg().write(0x0B, 0xB0);
        emu.run_frame();

        const JoyUartLink* link = emu.joy_uart_link();
        const std::vector<uint8_t> heard_by_host = cable.drain();
        const bool rx_dropped = link && link->delivered() == 0 && link->dropped() > 0;
        const bool rx_fifo_empty = emu.uart().channel(0).rx_empty();
        const bool tx_arrived = (heard_by_host.size() == 1) && (heard_by_host[0] == 0x99);

        check("JOY-15",
              "zxnext.vhd:3538 vs :1593 + md6_joystick_connector_x2.vhd:109,117 "
              "— NR 0x0B bit 4 selects which socket is LISTENED to, while pin 7 "
              "is presented to both sockets in turn, so a cable in the "
              "unselected socket is not heard by the Next yet still hears it",
              attached && rx_dropped && rx_fifo_empty && tx_arrived,
              fmt("attached=%d rx_dropped=%d rx_fifo_empty=%d tx_arrived=%d "
                  "(all want 1); delivered=%zu dropped=%zu; host heard [%s] "
                  "(want 99)",
                  attached ? 1 : 0, rx_dropped ? 1 : 0, rx_fifo_empty ? 1 : 0,
                  tx_arrived ? 1 : 0, link ? link->delivered() : 0,
                  link ? link->dropped() : 0, bytes_hex(heard_by_host).c_str()));
    }

    // ── JOY-16 — THE FEATURE. A live FIFO cable carries both directions of a
    // conversation while the machine runs: the host's bytes cross the
    // zxnext.vhd:3340-3341 RX mux into the channel the guest reads at port
    // 0x143B, and the guest's bytes come back out of the zxnext.vhd:3526-3531
    // TX mux onto a descriptor the host reads.
    //
    // Real descriptors, real `mkfifo`, real `open`. That is the point: the
    // one-way path this replaces failed not in its arithmetic but at `open()`
    // — a FIFO blocked until its writer closed and a socket returned ENXIO —
    // and no amount of in-memory stubbing would have found either.
    {
        TempFifoCable cable("duplex");
        Emulator emu;
        emu.init(link_config(cable.base(), /*connector=*/1));      // cable in joy 2
        const bool attached = cable.attach();

        const std::vector<uint8_t> from_host = {0x4A, 0x4E, 0x58, 0x54};
        cable.send(from_host);

        std::vector<uint8_t> to_guest;
        for (int f = 0; f < 3; ++f) {
            emu.nextreg().write(0x0B, 0xB0);      // mux on, channel 0, joy 2
            emu.run_frame();
            emu.port().out(0x153B, 0x00);
            while (!emu.uart().channel(0).rx_empty())
                to_guest.push_back(emu.port().in(0x143B));
        }

        const std::vector<uint8_t> from_guest = {0x01, 0x02, 0x03};
        for (uint8_t b : from_guest) guest_transmit_frame(emu, 0xB0, 0, b);
        const std::vector<uint8_t> to_host = cable.drain();

        const JoyUartLink* link = emu.joy_uart_link();

        check("JOY-16",
              "GH #252 — a live joystick-port cable carries both directions at "
              "once: the host's bytes reach port 0x143B through the "
              "zxnext.vhd:3340-3341 RX mux and the guest's reach the host "
              "through the zxnext.vhd:3526-3531 pin-7 TX mux, over real FIFOs "
              "opened while the machine runs",
              attached && to_guest == from_host && to_host == from_guest
                  && link && link->dropped() == 0 && link->unsent() == 0,
              fmt("attached=%d; guest got [%s] (want [4A 4E 58 54]); host got "
                  "[%s] (want [01 02 03]); delivered=%zu dropped=%zu sent=%zu "
                  "unsent=%zu",
                  attached ? 1 : 0, bytes_hex(to_guest).c_str(),
                  bytes_hex(to_host).c_str(),
                  link ? link->delivered() : 0, link ? link->dropped() : 0,
                  link ? link->sent() : 0, link ? link->unsent() : 0));
    }

    // ── JOY-17 — the live cable's RX is PACED at the receiving channel's byte
    // time, not handed over as fast as the host supplies it.
    //
    // uart_rx.vhd clocks one frame per `prescaler * frame_bits` CLK_28 ticks
    // (uart.vhd:404 wires the channel's own prescaler into its receiver), and
    // the Next-side RX FIFO is 512 entries with drop-newest overflow. A host
    // that writes 3000 bytes in one go — one DeZog memory-read response — would
    // therefore lose 5/6 of them to the FIFO before the guest's first read if
    // the cable simply dumped what it had. The count below is the elapsed
    // master cycles over the channel's byte time, ±1 for where the run's edges
    // fall, which is three thousand away from "everything at once".
    {
        TempFifoCable cable("pace");
        Emulator emu;
        emu.init(link_config(cable.base(), /*connector=*/1));
        const bool attached = cable.attach();

        std::vector<uint8_t> burst(3000);
        for (std::size_t i = 0; i < burst.size(); ++i)
            burst[i] = static_cast<uint8_t>((i * 11 + 3) & 0xFF);
        const std::size_t offered = cable.send(burst);

        const uint64_t start = emu.clock().get();
        std::vector<uint8_t> got;
        for (int f = 0; f < 2; ++f) {
            emu.nextreg().write(0x0B, 0xB0);
            emu.run_frame();
            emu.port().out(0x153B, 0x00);
            while (!emu.uart().channel(0).rx_empty())
                got.push_back(emu.port().in(0x143B));
        }
        const uint64_t cycles     = emu.clock().get() - start;
        const uint32_t byte_ticks = emu.uart().channel(0).byte_transfer_ticks();
        const uint64_t want       = cycles / byte_ticks;

        // The prefix must be the stream's, in order — a paced-but-scrambled
        // delivery would satisfy a bare count.
        bool prefix_ok = got.size() <= burst.size();
        for (std::size_t i = 0; prefix_ok && i < got.size(); ++i)
            prefix_ok = (got[i] == burst[i]);

        check("JOY-17",
              "uart.vhd:404 / uart_rx.vhd — the live cable delivers at the "
              "receiving channel's byte time (prescaler * frame_bits), so a "
              "3000-byte host burst arrives over many frames in order rather "
              "than overflowing the 512-entry RX FIFO in one",
              attached && offered >= burst.size() && prefix_ok
                  && got.size() + 1 >= want && got.size() <= want + 1
                  && got.size() < burst.size(),
              fmt("attached=%d offered=%zu (want 3000); got %zu byte(s) (want "
                  "%llu±1 and < 3000); in-order prefix=%d; byte_ticks=%u over "
                  "%llu cycles",
                  attached ? 1 : 0, offered, got.size(),
                  static_cast<unsigned long long>(want), prefix_ok ? 1 : 0,
                  byte_ticks, static_cast<unsigned long long>(cycles)));
    }

    // ── JOY-18 — NOTHING BLOCKS WHEN THERE IS NO FAR END, and a far end that
    // turns up late is picked up.
    //
    // This is the defect GH #252 reports, in its most literal form: the
    // Next→host FIFO cannot be opened at all until something is reading it
    // (`O_WRONLY | O_NONBLOCK` gives ENXIO), so an eager open would either fail
    // the run or — with the blocking form — wedge the emulator before the first
    // frame. The cable opens that side LAZILY and retries it on every flush, so
    // a debugger started after the emulator still gets the traffic that was
    // queued while it was not there.
    {
        TempFifoCable cable("late");
        Emulator emu;
        emu.init(link_config(cable.base(), /*connector=*/1));
        const bool attached = cable.attach(/*open_tx_reader=*/false);

        const std::vector<uint8_t> markers = {0x71, 0x72, 0x73};
        for (uint8_t b : markers) guest_transmit_frame(emu, 0xB0, 0, b);

        const JoyUartLink* link = emu.joy_uart_link();
        const bool nothing_sent_yet = link && link->sent() == 0
                                   && link->unsent() == 0 && link->faults() == 0;

        const bool reader_opened = cable.open_tx_reader_now();
        emu.nextreg().write(0x0B, 0xB0);
        emu.run_frame();                        // the frame seam retries the open
        const std::vector<uint8_t> got = cable.drain();

        check("JOY-18",
              "GH #252 — the Next->host FIFO is opened lazily because "
              "O_WRONLY|O_NONBLOCK on a FIFO with no reader is ENXIO: with no "
              "peer the run proceeds and nothing is lost or faulted, and a "
              "reader that attaches later receives what was queued",
              attached && nothing_sent_yet && reader_opened && got == markers,
              fmt("attached=%d nothing_sent_yet=%d reader_opened=%d (all want "
                  "1); got [%s] (want [71 72 73]); sent=%zu unsent=%zu faults=%zu",
                  attached ? 1 : 0, nothing_sent_yet ? 1 : 0,
                  reader_opened ? 1 : 0, bytes_hex(got).c_str(),
                  link ? link->sent() : 0, link ? link->unsent() : 0,
                  link ? link->faults() : 0));
    }

    // ── JOY-19 — THE FAR END DISAPPEARS MID-SESSION, and comes back.
    //
    // Closing the read end of a FIFO makes the next write fail with EPIPE —
    // and, with the default signal disposition, raise SIGPIPE and KILL the
    // process. jnext ignores SIGPIPE when it opens the endpoint, takes the
    // EPIPE, and then DISCARDS what is queued: those bytes are half of a
    // conversation with a process that has exited, and giving the remains of
    // them to whatever connects next would hand that peer a truncated message
    // it cannot recognise as stale. The loss is counted rather than silent, and
    // the cable re-opens for the next peer.
    {
        TempFifoCable cable("bounce");
        Emulator emu;
        emu.init(link_config(cable.base(), /*connector=*/1));
        const bool attached = cable.attach();

        guest_transmit_frame(emu, 0xB0, 0, 0xA1);
        const std::vector<uint8_t> before = cable.drain();

        cable.close_host_tx_reader();
        guest_transmit_frame(emu, 0xB0, 0, 0xA2);      // EPIPE: lost with the peer

        const JoyUartLink* link = emu.joy_uart_link();
        const bool survived   = (link != nullptr);
        const bool loss_seen  = link && link->unsent() == 1 && link->sent() == 1;

        const bool reopened = cable.open_tx_reader_now();
        guest_transmit_frame(emu, 0xB0, 0, 0xA3);
        const std::vector<uint8_t> after = cable.drain();

        check("JOY-19",
              "GH #252 — a peer that closes mid-session makes the next write "
              "EPIPE (SIGPIPE is ignored, so the emulator survives it); the "
              "stale queue is discarded and counted rather than delivered to "
              "the next peer, and the cable re-opens for one that reconnects",
              attached && survived && before == std::vector<uint8_t>{0xA1}
                  && loss_seen && reopened && after == std::vector<uint8_t>{0xA3},
              fmt("attached=%d survived=%d loss_seen=%d reopened=%d (all want "
                  "1); before=[%s] (want A1) after=[%s] (want A3); sent=%zu "
                  "unsent=%zu faults=%zu",
                  attached ? 1 : 0, survived ? 1 : 0, loss_seen ? 1 : 0,
                  reopened ? 1 : 0, bytes_hex(before).c_str(),
                  bytes_hex(after).c_str(), link ? link->sent() : 0,
                  link ? link->unsent() : 0, link ? link->faults() : 0));
    }

    // ── JOY-20 — THE REPLAY GATE. A live descriptor is not snapshottable and
    // nothing about this cable rides in the state stream, which is the opposite
    // of the GH #251 recording (JOY-10/11) and for a reason the recording does
    // not have: bytes already handed to the peer cannot be unsent.
    //
    // So while `replay_mode_` holds — rewind fast-forward and RZX playback both
    // re-execute instructions the guest already ran — the cable is INERT, the
    // `EspUartAdapter::set_inert` posture. Two halves, and the second is the one
    // a naive gate gets wrong: a replayed frame must not re-transmit (the peer
    // would see the byte twice), and it must not READ either, because the host
    // bytes it consumed would be gone from the timeline that resumes afterwards.
    {
        TempFifoCable cable("replay");
        Emulator emu;
        emu.init(link_config(cable.base(), /*connector=*/1));
        const bool attached = cable.attach();

        guest_transmit_frame(emu, 0xB0, 0, 0xD1);
        const std::vector<uint8_t> live_before = cable.drain();

        emu.set_replay_mode(true);
        cable.send({0xE1, 0xE2});                   // host talks during the replay
        guest_transmit_frame(emu, 0xB0, 0, 0xD2);   // guest re-transmits
        const std::vector<uint8_t> during = cable.drain();
        const JoyUartLink* link = emu.joy_uart_link();
        const bool not_read = link && link->received() == 0;

        emu.set_replay_mode(false);
        std::vector<uint8_t> to_guest;
        for (int f = 0; f < 3; ++f) {
            emu.nextreg().write(0x0B, 0xB0);
            emu.run_frame();
            emu.port().out(0x153B, 0x00);
            while (!emu.uart().channel(0).rx_empty())
                to_guest.push_back(emu.port().in(0x143B));
        }
        guest_transmit_frame(emu, 0xB0, 0, 0xD3);
        const std::vector<uint8_t> live_after = cable.drain();

        check("JOY-20",
              "GH #252 — the live cable is held inert while replay_mode_ holds "
              "(the EspUartAdapter::set_inert posture): a re-executed frame "
              "neither re-transmits to the peer nor consumes the host bytes the "
              "resumed timeline still needs, and both directions return when "
              "the gate lifts",
              attached && live_before == std::vector<uint8_t>{0xD1}
                  && during.empty() && not_read
                  && to_guest == std::vector<uint8_t>({0xE1, 0xE2})
                  && live_after == std::vector<uint8_t>{0xD3},
              fmt("attached=%d not_read=%d (both want 1); before=[%s] (want D1) "
                  "during=[%s] (want empty) after=[%s] (want D3); guest got [%s] "
                  "(want [E1 E2]); received=%zu",
                  attached ? 1 : 0, not_read ? 1 : 0,
                  bytes_hex(live_before).c_str(), bytes_hex(during).c_str(),
                  bytes_hex(live_after).c_str(), bytes_hex(to_guest).c_str(),
                  link ? link->received() : 0));
    }

    // ── JOY-21 — the PTY form of the same cable, end to end.
    //
    // A pty is what the consumer this issue names can actually open: DeZog's
    // serial remote wants one serial DEVICE, not a pair of pipes, so without
    // this transport the feature reaches a shell script and stops. It is also
    // the form with a different failure surface — one descriptor for both
    // directions, a line discipline that echoes and mangles CR/LF unless the
    // termios is put in raw mode, and a master that survives its slave closing
    // — so exercising it through the FIFO's rows would prove nothing about it.
    //
    // The slave path is read back from the cable's own description, which is
    // also the only way a user learns it.
    {
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type                 = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        cfg.joy_uart_pty         = true;
        cfg.joy_uart_connector   = 1;
        emu.init(cfg);

        const JoyUartLink* link = emu.joy_uart_link();
        std::string slave;
        if (link) {
            const std::string& d = link->describe();
            const std::size_t at = d.find("pty ");
            if (at != std::string::npos) slave = d.substr(at + 4);
        }

        int slave_fd = -1;
#ifndef _WIN32
        if (!slave.empty())
            slave_fd = ::open(slave.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK);
#endif
        const bool opened = slave_fd >= 0;

        std::vector<uint8_t> to_guest;
        std::vector<uint8_t> to_host;
        if (opened) {
#ifndef _WIN32
            const uint8_t out[] = {0x31, 0x32};
            (void)!::write(slave_fd, out, sizeof(out));
#endif
            for (int f = 0; f < 3; ++f) {
                emu.nextreg().write(0x0B, 0xB0);
                emu.run_frame();
                emu.port().out(0x153B, 0x00);
                while (!emu.uart().channel(0).rx_empty())
                    to_guest.push_back(emu.port().in(0x143B));
            }
            guest_transmit_frame(emu, 0xB0, 0, 0x7E);
            guest_transmit_frame(emu, 0xB0, 0, 0x0D);   // CR: raw mode must not translate it
#ifndef _WIN32
            uint8_t buf[64];
            for (int tries = 0; tries < 4 && to_host.size() < 2; ++tries) {
                const ssize_t n = ::read(slave_fd, buf, sizeof(buf));
                if (n > 0) to_host.insert(to_host.end(), buf, buf + n);
                emu.nextreg().write(0x0B, 0xB0);
                emu.run_frame();
            }
            ::close(slave_fd);
#endif
        }

        check("JOY-21",
              "GH #252 — the pty transport carries the same zxnext.vhd:3340-3341 "
              "/ :3526-3531 mux in both directions over one descriptor, with the "
              "termios in raw mode so a 0x0D is delivered as a byte rather than "
              "translated by the line discipline",
              opened && to_guest == std::vector<uint8_t>({0x31, 0x32})
                  && to_host == std::vector<uint8_t>({0x7E, 0x0D}),
              fmt("slave='%s' opened=%d; guest got [%s] (want [31 32]); host got "
                  "[%s] (want [7E 0D])",
                  slave.c_str(), opened ? 1 : 0, bytes_hex(to_guest).c_str(),
                  bytes_hex(to_host).c_str()));
    }

    // ── JOY-22 — the peer-loss discard throws away the RECEIVE queue too, and
    // that half is invisible from outside unless a row puts bytes in it.
    //
    // `flush_tx()` clears BOTH queues when a write reports EPIPE, because both
    // hold half of an exchange with a process that has exited. JOY-19 covers
    // the transmit half — it is the one the counters show. The receive half is
    // host bytes already pulled off the descriptor and not yet clocked into the
    // guest, and nothing about them is visible at the moment they are dropped:
    // deleting `rx_queue_.clear()` left the whole suite green, so that half of
    // the documented decision lived only in a comment.
    //
    // The shape that makes it observable is a burst BIGGER than one frame's
    // worth of pacing. 2000 bytes at the 115200 default is ~230 per frame, so
    // after one frame ~1770 are still queued when the peer goes away — and if
    // they were kept, the frames after it would go on delivering them.
    {
        TempFifoCable cable("rxdiscard");
        Emulator emu;
        emu.init(link_config(cable.base(), /*connector=*/1));
        const bool attached = cable.attach();

        std::vector<uint8_t> burst(2000);
        for (std::size_t i = 0; i < burst.size(); ++i)
            burst[i] = static_cast<uint8_t>((i * 5 + 9) & 0xFF);
        const std::size_t offered = cable.send(burst);

        // One frame: the whole burst comes off the descriptor into the queue,
        // and only a frame's worth of it reaches the guest. The guest also
        // TRANSMITS here, and that is not decoration — the Next->host FIFO is
        // opened lazily, so until a byte has actually gone out jnext holds no
        // write descriptor and a peer closing is indistinguishable from one
        // that never attached (JOY-18's case, where nothing is discarded
        // because nothing was lost). Writing the row without this step made it
        // fail against correct code, which is how the distinction was found.
        std::vector<uint8_t> before;
        guest_transmit_frame(emu, 0xB0, 0, 0xA1);
        emu.port().out(0x153B, 0x00);
        while (!emu.uart().channel(0).rx_empty())
            before.push_back(emu.port().in(0x143B));
        const bool peer_was_attached = cable.drain() == std::vector<uint8_t>{0xA1};

        // NOW the peer goes away, and the guest's next transmitted byte is what
        // discovers it (EPIPE). Everything still queued dies with it.
        cable.close_host_tx_reader();
        guest_transmit_frame(emu, 0xB0, 0, 0xA2);

        const JoyUartLink* link = emu.joy_uart_link();
        const std::size_t delivered_at_loss = link ? link->delivered() : 0;
        // Bytes that came off the descriptor and never reached the sink: the
        // remainder that was in the queue at the instant of the loss. If this
        // is 0 the row is asserting nothing.
        const std::size_t abandoned = link
            ? link->received() - link->delivered() - link->dropped() : 0;

        // ...and now nothing more may arrive, however long the machine runs.
        std::vector<uint8_t> after;
        for (int f = 0; f < 3; ++f) {
            emu.nextreg().write(0x0B, 0xB0);
            emu.run_frame();
            emu.port().out(0x153B, 0x00);
            while (!emu.uart().channel(0).rx_empty())
                after.push_back(emu.port().in(0x143B));
        }

        // `dropped() == 0` throughout, so "nothing arrived" cannot be the mux
        // having stopped routing rather than the queue having been discarded.
        const bool still_routed = link && link->dropped() == 0;

        check("JOY-22",
              "GH #252 — a peer lost mid-session takes the RECEIVE queue with "
              "it as well as the transmit one: host bytes already read off the "
              "descriptor but not yet clocked into the guest are discarded, so "
              "the next peer's session does not begin with the tail of the "
              "previous one's message",
              attached && peer_was_attached && offered >= burst.size()
                  && !before.empty() && abandoned > 0 && after.empty()
                  && link->delivered() == delivered_at_loss && still_routed,
              fmt("attached=%d peer_was_attached=%d offered=%zu (want 2000); "
                  "before the loss the guest read %zu byte(s) (want >0) and %zu "
                  "were left queued (want >0); after it read %zu (want 0); "
                  "delivered %zu -> %zu (want unchanged); dropped=%zu (want 0)",
                  attached ? 1 : 0, peer_was_attached ? 1 : 0, offered,
                  before.size(), abandoned, after.size(), delivered_at_loss,
                  link ? link->delivered() : 0, link ? link->dropped() : 0));
    }
}

// jnext boots with NR 0x11 = 3 (30 MHz); the rows below are written for the
// 28 MHz window, so they select timing 0 (writable in config mode) first.
static void pi_timing_28mhz(Emulator& emu) {
    emu.nextreg().write(0x03, 0x07);
    emu.nextreg().write(0x11, 0x00);
}

static void test_pi_uart_link() {
    set_group("PI");

    // ── PI-01 — THE FEATURE. With NR 0xA0 = 0x30 (UART 1 on GPIO 14/15, wired
    // for a Pi — what `.pisend` writes) a live link carries both directions:
    // the host's bytes are read by the guest at port 0x143B on UART 1, and the
    // guest's UART 1 transmissions reach the host. UART 0 hears none of it.
    {
        TempFifoCable cable("pi-duplex");
        Emulator emu;
        emu.init(pi_config(cable.base()));
        pi_timing_28mhz(emu);
        const bool attached = cable.attach();

        const std::vector<uint8_t> from_host = {0x53, 0x55, 0x50, 0x3E};   // "SUP>"
        cable.send(from_host);
        std::vector<uint8_t> to_guest;
        for (int f = 0; f < 3; ++f) {
            const std::vector<uint8_t> got = pi_frame(emu, 0x30);
            to_guest.insert(to_guest.end(), got.begin(), got.end());
        }

        const std::vector<uint8_t> from_guest = {0x0D, 0x03, 0x03};       // CR ^C ^C
        for (uint8_t b : from_guest) pi_transmit_frame(emu, 0x30, b);
        const std::vector<uint8_t> to_host = cable.drain();

        const PiUartDevice* pi = emu.pi_uart();
        const bool uart0_quiet = emu.uart().channel(0).rx_empty();

        check("PI-01",
              "the Raspberry Pi link carries both directions over UART 1 while NR "
              "0xA0 = 0x30 connects it to the Pi GPIO pins (zxnext.vhd:2278-2281): "
              "host bytes reach port 0x143B on UART 1, the guest's UART 1 bytes "
              "reach the host, and UART 0 hears nothing",
              pi && attached && to_guest == from_host && to_host == from_guest
                  && uart0_quiet && pi->link().dropped() == 0
                  && pi->tx_disconnected() == 0,
              fmt("pi=%d attached=%d; guest got [%s] (want [53 55 50 3E]); host got "
                  "[%s] (want [0D 03 03]); uart0_quiet=%d dropped=%zu "
                  "tx_disconnected=%zu",
                  pi ? 1 : 0, attached ? 1 : 0, bytes_hex(to_guest).c_str(),
                  bytes_hex(to_host).c_str(), uart0_quiet ? 1 : 0,
                  pi ? pi->link().dropped() : 0, pi ? pi->tx_disconnected() : 0));
    }

    // ── PI-02 — THE GPIO GATE. Bits 5 and 4 of NR 0xA0 put UART 1 on GPIO 14/15
    // and choose which way round RX and TX are wired; only both set reaches a Pi.
    // With either clear (0x00 = reset, 0x10, 0x20) the Pi's bytes are lost on a
    // pin the Next is not reading and the guest's never reach the Pi — counted,
    // not queued. Opening the gate afterwards proves the link itself was alive.
    {
        TempFifoCable cable("pi-gate");
        Emulator emu;
        emu.init(pi_config(cable.base()));
        pi_timing_28mhz(emu);
        const bool attached = cable.attach();

        bool all_closed_silent = true;
        std::string detail;
        int closed_tx = 0;
        for (uint8_t a0 : {uint8_t{0x00}, uint8_t{0x10}, uint8_t{0x20}}) {
            cable.send({0xE0});
            std::vector<uint8_t> heard;
            for (int f = 0; f < 2; ++f) {
                const std::vector<uint8_t> got = pi_frame(emu, a0);
                heard.insert(heard.end(), got.begin(), got.end());
            }
            pi_transmit_frame(emu, a0, 0xF0);
            ++closed_tx;
            const std::vector<uint8_t> host = cable.drain();
            if (!heard.empty() || !host.empty()) all_closed_silent = false;
            detail += fmt("a0=%02X guest[%s] host[%s]; ", a0, bytes_hex(heard).c_str(),
                          bytes_hex(host).c_str());
        }

        const PiUartDevice* pi = emu.pi_uart();
        const std::size_t dropped_closed = pi ? pi->link().dropped() : 0;
        const std::size_t tx_lost_closed = pi ? pi->tx_disconnected() : 0;

        cable.send({0x31});
        std::vector<uint8_t> open_heard;
        for (int f = 0; f < 2; ++f) {
            const std::vector<uint8_t> got = pi_frame(emu, 0x30);
            open_heard.insert(open_heard.end(), got.begin(), got.end());
        }
        pi_transmit_frame(emu, 0x30, 0x32);
        const std::vector<uint8_t> open_host = cable.drain();

        check("PI-02",
              "NR 0xA0 bits 5:4 gate the Pi link both ways (zxnext.vhd:2278-2281): "
              "with 0x00, 0x10 or 0x20 the Pi is not heard and does not hear, and "
              "the loss is counted; 0x30 then carries traffic again",
              pi && attached && all_closed_silent && dropped_closed == 3
                  && tx_lost_closed == static_cast<std::size_t>(closed_tx)
                  && open_heard == std::vector<uint8_t>({0x31})
                  && open_host == std::vector<uint8_t>({0x32}),
              fmt("pi=%d attached=%d; %sdropped=%zu (want 3) tx_disconnected=%zu "
                  "(want 3); open: guest [%s] (want 31) host [%s] (want 32)",
                  pi ? 1 : 0, attached ? 1 : 0, detail.c_str(), dropped_closed,
                  tx_lost_closed, bytes_hex(open_heard).c_str(),
                  bytes_hex(open_host).c_str()));
    }

    // ── PI-03 — NO LOOPBACK. An unattached UART 1 loops its TX back into its own
    // RX FIFO (uart.h); with the Pi attached the byte goes to the Pi and the
    // guest must not read its own transmission back.
    {
        TempFifoCable cable("pi-noloop");
        Emulator emu;
        emu.init(pi_config(cable.base()));
        pi_timing_28mhz(emu);
        const bool attached = cable.attach();

        pi_transmit_frame(emu, 0x30, 0x55);
        const std::vector<uint8_t> echoed = pi_frame(emu, 0x30);
        const std::vector<uint8_t> to_host = cable.drain();

        check("PI-03",
              "with the Pi link attached, a UART 1 transmission goes to the Pi "
              "only — UART 1's unattached loopback is off, so the guest does not "
              "read its own byte back",
              emu.pi_uart() && attached && echoed.empty()
                  && to_host == std::vector<uint8_t>({0x55}),
              fmt("pi=%d attached=%d; guest read back [%s] (want empty); host got "
                  "[%s] (want 55)",
                  emu.pi_uart() ? 1 : 0, attached ? 1 : 0,
                  bytes_hex(echoed).c_str(), bytes_hex(to_host).c_str()));
    }

    // ── PI-04 — THE JOYSTICK MUX STILL WINS. NR 0x0B = 0xB1 (UART mode, bits 7
    // and 5, channel bit 0 = UART 1) gives UART 1's RX to the joystick
    // connector (zxnext.vhd:3340-3341: `uart1_rx <= joy_uart_rx`, not
    // `pi_uart_rx`) and its TX to pin 7 (:3526-3531), so the Pi is neither heard
    // nor spoken to even with NR 0xA0 = 0x30. With NR 0x0B cleared it is again.
    {
        TempFifoCable cable("pi-joymux");
        Emulator emu;
        emu.init(pi_config(cable.base()));
        pi_timing_28mhz(emu);
        const bool attached = cable.attach();

        cable.send({0xA1});
        std::vector<uint8_t> muxed_heard;
        for (int f = 0; f < 2; ++f) {
            const std::vector<uint8_t> got = pi_frame(emu, 0x30, 0xB1);
            muxed_heard.insert(muxed_heard.end(), got.begin(), got.end());
        }
        pi_transmit_frame(emu, 0x30, 0xA2, 0xB1);
        const std::vector<uint8_t> muxed_host = cable.drain();

        cable.send({0xA3});
        std::vector<uint8_t> free_heard;
        for (int f = 0; f < 2; ++f) {
            const std::vector<uint8_t> got = pi_frame(emu, 0x30, 0x00);
            free_heard.insert(free_heard.end(), got.begin(), got.end());
        }
        pi_transmit_frame(emu, 0x30, 0xA4, 0x00);
        const std::vector<uint8_t> free_host = cable.drain();

        check("PI-04",
              "while NR 0x0B routes UART 1 to the joystick connector "
              "(zxnext.vhd:3340-3341, :3526-3531) the Pi link is isolated in both "
              "directions; with the mux off it carries traffic again",
              emu.pi_uart() && attached && muxed_heard.empty() && muxed_host.empty()
                  && free_heard == std::vector<uint8_t>({0xA3})
                  && free_host == std::vector<uint8_t>({0xA4}),
              fmt("pi=%d attached=%d; muxed: guest [%s] host [%s] (want both "
                  "empty); free: guest [%s] (want A3) host [%s] (want A4)",
                  emu.pi_uart() ? 1 : 0, attached ? 1 : 0,
                  bytes_hex(muxed_heard).c_str(), bytes_hex(muxed_host).c_str(),
                  bytes_hex(free_heard).c_str(), bytes_hex(free_host).c_str()));
    }

    // ── PI-05 — A SOFT RESET DOES NOT UNPLUG THE PI. It resets the Next-side
    // UART and NR 0xA0 (to 0x00, zxnext.vhd:5080), not the Pi on the far end:
    // the same link object stays attached and carries traffic once the guest
    // routes UART 1 to the Pi again.
    {
        TempFifoCable cable("pi-softreset");
        Emulator emu;
        emu.init(pi_config(cable.base()));
        pi_timing_28mhz(emu);
        const bool attached = cable.attach();
        const PiUartDevice* before = emu.pi_uart();

        emu.soft_reset();
        const PiUartDevice* after = emu.pi_uart();
        const bool same_device = before && before == after
                                 && emu.uart().device(1) == static_cast<const UartDevice*>(after);
        const uint8_t a0_after_reset = static_cast<uint8_t>(emu.nextreg().read(0xA0));

        cable.send({0x5A});
        std::vector<uint8_t> heard;
        for (int f = 0; f < 2; ++f) {
            const std::vector<uint8_t> got = pi_frame(emu, 0x30);
            heard.insert(heard.end(), got.begin(), got.end());
        }
        pi_transmit_frame(emu, 0x30, 0x5B);
        const std::vector<uint8_t> to_host = cable.drain();

        check("PI-05",
              "a soft reset keeps the Pi link attached to UART 1 (the Pi does not "
              "see a Next-side reset) while NR 0xA0 returns to 0x00 "
              "(zxnext.vhd:5080); traffic flows again once it is set",
              attached && same_device && a0_after_reset == 0x00
                  && heard == std::vector<uint8_t>({0x5A})
                  && to_host == std::vector<uint8_t>({0x5B}),
              fmt("attached=%d same_device=%d nr_a0=%02X (want 00); guest [%s] "
                  "(want 5A) host [%s] (want 5B)",
                  attached ? 1 : 0, same_device ? 1 : 0, a0_after_reset,
                  bytes_hex(heard).c_str(), bytes_hex(to_host).c_str()));
    }
}

// Program UART 1's prescaler the way `.pisend` does: select channel 1 (bits 2:0
// are the prescaler's top 3 bits), then write the low 7 bits and the middle 7.
// pi_frame()/pi_transmit_frame() re-select channel 1 with top bits 0, so this
// is only for values below 16384.
static void pi_set_prescaler(Emulator& emu, uint32_t prescaler) {
    emu.port().out(0x153B, 0x40);
    emu.port().out(0x143B, static_cast<uint8_t>(prescaler & 0x7F));
    emu.port().out(0x143B, static_cast<uint8_t>(0x80 | ((prescaler >> 7) & 0x7F)));
}

static void test_pi_line_settings() {
    set_group("PI");

    // PI-67 - THE ISSUE'S SEQUENCE. `.pisend -q` probes 2,000,000 baud (prescaler 14)
    // and sends CR ^C ^C CR ^D ^D. A 2 Mbaud frame ends before a 115200 receiver's
    // first data sample, so the Pi never gets those bytes (as a ^C that aborts its
    // Supervisor's rcfile). Back at prescaler 243 a byte reaches it again.
    {
        TempFifoCable cable("pi-line-tx");
        Emulator emu;
        emu.init(pi_config(cable.base()));
        pi_timing_28mhz(emu);
        const bool attached = cable.attach();

        emu.nextreg().write(0xA0, 0x30);
        pi_set_prescaler(emu, 14);
        for (uint8_t b : {uint8_t{0x0D}, uint8_t{0x03}, uint8_t{0x03}, uint8_t{0x0D},
                          uint8_t{0x04}, uint8_t{0x04}})
            pi_transmit_frame(emu, 0x30, b);
        const std::vector<uint8_t> at_2m = cable.drain();
        const PiUartDevice* pi = emu.pi_uart();
        const std::size_t lost = pi ? pi->tx_line_mismatch() : 0;
        const std::size_t disc = pi ? pi->tx_disconnected() : 0;

        pi_set_prescaler(emu, 243);
        pi_transmit_frame(emu, 0x30, 0x0D);
        const std::vector<uint8_t> at_115k = cable.drain();

        check("PI-67",
              "guest bytes sent while UART 1 is at 2,000,000 baud never reach the Pi, whose "
              "receiver at 115200 samples after the 2 Mbaud frame has ended (uart_rx.vhd "
              "stop-bit sampling); at prescaler 243 a byte crosses again",
              pi && attached && at_2m.empty() && lost == 6 && disc == 0
                  && at_115k == std::vector<uint8_t>({0x0D}),
              fmt("pi=%d attached=%d; host heard [%s] at 2M (want none) mismatch=%zu "
                  "(want 6) disconnected=%zu (want 0); at 115200 [%s] (want 0x0d)",
                  pi ? 1 : 0, attached ? 1 : 0, bytes_hex(at_2m).c_str(), lost, disc,
                  bytes_hex(at_115k).c_str()));
    }

    // PI-68 - THE OTHER WAY. The Pi's "SUP> " arrives at a receiver set to 2 Mbaud,
    // which samples the stop bit 133 ticks after the start edge, inside the Pi's
    // 243-tick start bit: every frame errors and uart_rx.vhd discards the byte.
    // Nothing is queued for later either.
    {
        TempFifoCable cable("pi-line-rx");
        Emulator emu;
        emu.init(pi_config(cable.base()));
        pi_timing_28mhz(emu);
        const bool attached = cable.attach();

        emu.nextreg().write(0xA0, 0x30);
        pi_set_prescaler(emu, 14);
        cable.send({0x53, 0x55, 0x50, 0x3E, 0x20});
        std::vector<uint8_t> at_2m;
        for (int f = 0; f < 3; ++f) {
            const std::vector<uint8_t> got = pi_frame(emu, 0x30);
            at_2m.insert(at_2m.end(), got.begin(), got.end());
        }
        const PiUartDevice* pi = emu.pi_uart();
        const std::size_t lost      = pi ? pi->rx_line_mismatch() : 0;
        const std::size_t dropped   = pi ? pi->link().dropped() : 0;
        const std::size_t delivered = pi ? pi->link().delivered() : 0;

        pi_set_prescaler(emu, 243);
        cable.send({0x41});
        std::vector<uint8_t> at_115k;
        for (int f = 0; f < 3; ++f) {
            const std::vector<uint8_t> got = pi_frame(emu, 0x30);
            at_115k.insert(at_115k.end(), got.begin(), got.end());
        }

        check("PI-68",
              "Pi bytes arriving while UART 1 is at 2,000,000 baud are lost: the receiver "
              "samples the stop bit 133 ticks after the start edge, inside the Pi's 243-tick "
              "start bit, so uart_rx.vhd throws every frame away; none is kept for later",
              pi && attached && at_2m.empty() && lost == 5 && dropped == 0 && delivered == 0
                  && at_115k == std::vector<uint8_t>({0x41}),
              fmt("pi=%d attached=%d; guest read [%s] at 2M (want none) mismatch=%zu (want 5) "
                  "dropped=%zu delivered=%zu (want 0, 0); at 115200 [%s] (want 0x41)",
                  pi ? 1 : 0, attached ? 1 : 0, bytes_hex(at_2m).c_str(), lost, dropped,
                  delivered, bytes_hex(at_115k).c_str()));
    }

    // PI-69 - THE PI SETS THE RATE. 1000 queued Pi bytes are consumed in one frame at
    // the Pi's own 115200 8N1 pace (10 * 28e6/115200 = 2431 ticks a byte), whatever
    // UART 1's prescaler: the same count whether they are delivered (243) or lost (14).
    {
        std::size_t consumed[2] = {0, 0};
        uint64_t    frame_ticks = 0;
        bool        ok          = true;
        const uint32_t ps[2]    = {243, 14};
        for (int i = 0; i < 2; ++i) {
            TempFifoCable cable(i == 0 ? "pi-pace-a" : "pi-pace-b");
            Emulator emu;
            emu.init(pi_config(cable.base()));
            pi_timing_28mhz(emu);
            ok = cable.attach() && ok;
            emu.nextreg().write(0xA0, 0x30);
            pi_set_prescaler(emu, ps[i]);
            cable.send(std::vector<uint8_t>(1000, 0x55));
            pi_frame(emu, 0x30);
            const PiUartDevice* pi = emu.pi_uart();
            if (!pi) { ok = false; continue; }
            consumed[i] = pi->link().delivered() + pi->rx_line_mismatch();
            frame_ticks = emu.timing().master_cycles_per_frame;
        }
        const long want = static_cast<long>(frame_ticks / PiUartDevice::kConsoleFrameTicks);
        const long a = static_cast<long>(consumed[0]);
        const long b = static_cast<long>(consumed[1]);
        check("PI-69",
              "Pi bytes leave the link at the Pi's own 115200 8N1 rate (2431 ticks a byte), "
              "not at UART 1's baud: one frame consumes the same number of 1000 queued "
              "bytes at prescaler 243 and at 14",
              ok && frame_ticks > 0 && a - b <= 1 && b - a <= 1
                  && a >= want - 2 && a <= want + 2,
              fmt("ok=%d consumed %ld at 243, %ld at 14 (want equal +-1, near %ld = "
                  "%llu ticks / 2431)",
                  ok ? 1 : 0, a, b, want, static_cast<unsigned long long>(frame_ticks)));
    }

    // PI-70 - THE CLOSED GATE COMES FIRST. With NR 0xA0 not connecting UART 1 to the Pi
    // (zxnext.vhd:2278-2281) there is no wire, hence no line to be mismatched: the loss is
    // counted as a gate loss even at a wrong speed.
    {
        TempFifoCable cable("pi-line-gate");
        Emulator emu;
        emu.init(pi_config(cable.base()));
        pi_timing_28mhz(emu);
        const bool attached = cable.attach();

        pi_set_prescaler(emu, 14);
        cable.send({0xE0});
        for (int f = 0; f < 2; ++f) pi_frame(emu, 0x00);
        pi_transmit_frame(emu, 0x00, 0xF0);
        const PiUartDevice* pi = emu.pi_uart();

        check("PI-70",
              "with NR 0xA0 = 0x00 the loss at a wrong UART 1 speed is counted as a closed "
              "gate (zxnext.vhd:2278-2281), not as a line mismatch",
              pi && attached && pi->link().dropped() == 1 && pi->tx_disconnected() == 1
                  && pi->tx_line_mismatch() == 0 && pi->rx_line_mismatch() == 0,
              fmt("pi=%d attached=%d dropped=%zu (want 1) tx_disconnected=%zu (want 1) "
                  "tx_mismatch=%zu rx_mismatch=%zu (want 0, 0)",
                  pi ? 1 : 0, attached ? 1 : 0, pi ? pi->link().dropped() : 0,
                  pi ? pi->tx_disconnected() : 0, pi ? pi->tx_line_mismatch() : 0,
                  pi ? pi->rx_line_mismatch() : 0));
    }

    // PI-74 - SAID ONCE. The first loss to a wrong line setting is logged, once, naming the
    // speed the Pi listens at; the same traffic at prescaler 243 logs nothing of the kind.
    // A jnext diagnostic, no VHDL counterpart.
    {
        auto lines_naming_line = [](const std::string& text) {
            int n = 0;
            std::size_t pos = 0;
            while (pos < text.size()) {
                std::size_t end = text.find('\n', pos);
                if (end == std::string::npos) end = text.size();
                const std::string line = text.substr(pos, end - pos);
                if (line.find("115176") != std::string::npos
                        && line.find("UART 1") != std::string::npos)
                    ++n;
                pos = end + 1;
            }
            return n;
        };
        int seen[2] = {-1, -1};
        const uint32_t ps[2] = {14, 243};
        for (int i = 0; i < 2; ++i) {
            nxs::UartLogCapture log;
            TempFifoCable cable(i == 0 ? "pi-log-a" : "pi-log-b");
            Emulator emu;
            emu.init(pi_config(cable.base()));
            pi_timing_28mhz(emu);
            cable.attach();
            emu.nextreg().write(0xA0, 0x30);
            pi_set_prescaler(emu, ps[i]);
            cable.send({0x41, 0x42});
            for (int f = 0; f < 3; ++f) pi_frame(emu, 0x30);
            pi_transmit_frame(emu, 0x30, 0x43);
            pi_transmit_frame(emu, 0x30, 0x44);
            cable.drain();
            seen[i] = lines_naming_line(log.text());
        }
        check("PI-74",
              "the first byte lost to a wrong UART 1 speed is logged once, naming the Pi's "
              "115176 baud (its PL011 divisor for the 115200 console); the same traffic at "
              "prescaler 243 logs nothing of the kind",
              seen[0] == 1 && seen[1] == 0,
              fmt("lines at prescaler 14: %d (want 1); at 243: %d (want 0)", seen[0], seen[1]));
    }
    // PI-75 - EACH DIRECTION HAS ITS OWN RULE. At prescaler 243 with parity on (framing 0x1C)
    // the Pi still hears the guest (8 data bits) but the guest's receiver drops the Pi's
    // frames (S_PARITY samples the Pi's stop bit). At prescaler 257 with 8N1 the opposite:
    // uart_rx.vhd's edge resync still receives the Pi's bytes (window 231..257), the Pi
    // does not hear a prescaler beyond 256.
    {
        TempFifoCable cable("pi-line-dir");
        Emulator emu;
        emu.init(pi_config(cable.base()));
        pi_timing_28mhz(emu);
        const bool attached = cable.attach();
        emu.nextreg().write(0xA0, 0x30);

        emu.port().out(0x153B, 0x40);
        emu.port().out(0x163B, 0x1C);
        cable.send({0x42});
        std::vector<uint8_t> a_guest;
        for (int f = 0; f < 3; ++f) {
            const std::vector<uint8_t> got = pi_frame(emu, 0x30);
            a_guest.insert(a_guest.end(), got.begin(), got.end());
        }
        pi_transmit_frame(emu, 0x30, 0x41);
        const std::vector<uint8_t> a_host = cable.drain();
        const PiUartDevice* pi = emu.pi_uart();
        const std::size_t a_tx = pi ? pi->tx_line_mismatch() : 99;
        const std::size_t a_rx = pi ? pi->rx_line_mismatch() : 99;

        emu.port().out(0x153B, 0x40);
        emu.port().out(0x163B, 0x18);
        pi_set_prescaler(emu, 257);
        cable.send({0x44});
        std::vector<uint8_t> b_guest;
        for (int f = 0; f < 3; ++f) {
            const std::vector<uint8_t> got = pi_frame(emu, 0x30);
            b_guest.insert(b_guest.end(), got.begin(), got.end());
        }
        pi_transmit_frame(emu, 0x30, 0x43);
        const std::vector<uint8_t> b_host = cable.drain();
        const std::size_t b_tx = pi ? pi->tx_line_mismatch() : 99;
        const std::size_t b_rx = pi ? pi->rx_line_mismatch() : 99;

        check("PI-75",
              "the two directions use their own rules: with parity on at 115200 the Pi hears the "
              "guest but the guest drops the Pi (uart_rx.vhd S_PARITY); at prescaler 257 with 8N1 "
              "the guest still receives the Pi (edge resync, uart_rx.vhd:188) but the Pi does "
              "not hear the guest",
              pi && attached && a_guest.empty() && a_host == std::vector<uint8_t>({0x41})
                  && a_tx == 0 && a_rx == 1 && b_guest == std::vector<uint8_t>({0x44})
                  && b_host.empty() && b_tx == 1 && b_rx == 1,
              fmt("pi=%d attached=%d; parity: guest [%s] (want none) host [%s] (want 0x41) "
                  "tx=%zu rx=%zu (want 0, 1); 257: guest [%s] (want 0x44) host [%s] (want none) "
                  "tx=%zu rx=%zu (want 1, 1)",
                  pi ? 1 : 0, attached ? 1 : 0, bytes_hex(a_guest).c_str(),
                  bytes_hex(a_host).c_str(), a_tx, a_rx, bytes_hex(b_guest).c_str(),
                  bytes_hex(b_host).c_str(), b_tx, b_rx));
    }

    // PI-76 - THE LOG COVERS THE PI'S DIRECTION ALONE. The Pi's late banner arrives while the
    // guest is still at 2 Mbaud and the guest sends nothing: the loss is still logged, once.
    {
        nxs::UartLogCapture log;
        TempFifoCable cable("pi-log-rx");
        Emulator emu;
        emu.init(pi_config(cable.base()));
        pi_timing_28mhz(emu);
        cable.attach();
        emu.nextreg().write(0xA0, 0x30);
        pi_set_prescaler(emu, 14);
        cable.send({0x41, 0x42});
        for (int f = 0; f < 3; ++f) pi_frame(emu, 0x30);
        const PiUartDevice* pi = emu.pi_uart();
        const std::size_t rx = pi ? pi->rx_line_mismatch() : 0;
        const std::size_t tx = pi ? pi->tx_line_mismatch() : 99;
        const std::string text = log.text();
        int n = 0;
        std::size_t pos = 0;
        while (pos < text.size()) {
            std::size_t end = text.find('\n', pos);
            if (end == std::string::npos) end = text.size();
            const std::string line = text.substr(pos, end - pos);
            if (line.find("115176") != std::string::npos && line.find("UART 1") != std::string::npos) ++n;
            pos = end + 1;
        }
        check("PI-76",
              "bytes lost only in the Pi's direction (the guest sends nothing) are logged once, "
              "naming the Pi's 115176 baud (its PL011 divisor for the 115200 console)",
              pi && rx == 2 && tx == 0 && n == 1,
              fmt("pi=%d rx_mismatch=%zu (want 2) tx_mismatch=%zu (want 0) log lines=%d (want 1)",
                  pi ? 1 : 0, rx, tx, n));
    }
}

// ── The Pi's line follows its PL011 (GH #649) ────────────────────────────────
//
// A scripted PiLineSource stands in for the QMP monitor (core/pi_monitor.h): the
// row sets the line it will report, and may act inside the call, which is how a
// row puts a byte on the cable at the instant of a reading.

namespace {

struct ScriptedPi : PiLineSource {
    PiLine                line{PiUartDevice::kBootLine};
    bool                  ok = true;
    int                   calls = 0;
    std::function<void()> hook;
    bool pl011(PiLine& out) override {
        ++calls;
        if (hook) hook();
        if (!ok) return false;
        out = line;
        return true;
    }
};

constexpr PiLine kPi115176{1667, 0x70};   // IBRD 26 FBRD 3, 8N1: NextPi's console
constexpr PiLine kPi921600{208, 0x70};    // IBRD 3 FBRD 16, 8N1

EmulatorConfig pi_scripted_config(const std::string& base, PiLineSource& src) {
    EmulatorConfig cfg = pi_config(base);
    cfg.pi_monitor = &src;
    return cfg;
}

std::vector<uint8_t> pi_frames(Emulator& emu, int n, uint8_t nr_a0 = 0x30) {
    std::vector<uint8_t> all;
    for (int f = 0; f < n; ++f) {
        const std::vector<uint8_t> got = pi_frame(emu, nr_a0);
        all.insert(all.end(), got.begin(), got.end());
    }
    return all;
}

}  // namespace

static void test_pi_follows_pl011() {
    set_group("PI");

    // PI-82 - THE REQUESTER'S SWITCH. The Pi replies at 115176, then switches its tty to
    // 921600; the Next switches too (prescaler 30), and the exchange goes on. The reply
    // that crossed while the Pi was switching reaches a Next still at 243 (the batch's
    // reading before it), the next message crosses at 30, and a Pi byte at 921600 does not
    // reach a Next back at 243. Derivation: PI-71, PI-79.
    {
        TempFifoCable cable("pi-follow-switch");
        ScriptedPi src;
        Emulator emu;
        emu.init(pi_scripted_config(cable.base(), src));
        pi_timing_28mhz(emu);
        const bool attached = cable.attach();
        emu.nextreg().write(0xA0, 0x30);
        pi_set_prescaler(emu, 243);
        pi_frames(emu, 1);

        cable.send({0x4F, 0x4B});
        src.line = kPi921600;
        const std::vector<uint8_t> reply = pi_frames(emu, 3);

        pi_set_prescaler(emu, 30);
        cable.send({0x50, 0x4F, 0x4E, 0x47});
        const std::vector<uint8_t> pong = pi_frames(emu, 3);

        pi_set_prescaler(emu, 243);
        cable.send({0x58});
        const std::vector<uint8_t> stray = pi_frames(emu, 3);
        const PiUartDevice* pi = emu.pi_uart();
        check("PI-82",
              "the requester's sequence: a reply sent at 115176 baud crosses to a Next still at "
              "prescaler 243 although the Pi has switched to 921600 by the next reading; after the "
              "Next's switch to 30 the Pi's 921600 bytes cross; back at 243 they are lost and counted",
              pi && attached && reply == std::vector<uint8_t>({0x4F, 0x4B})
                  && pong == std::vector<uint8_t>({0x50, 0x4F, 0x4E, 0x47}) && stray.empty()
                  && pi->rx_line_mismatch() == 1,
              fmt("reply [%s] (want 4F4B) pong [%s] (want 504F4E47) stray [%s] (want none) mismatch=%zu "
                  "(want 1)",
                  bytes_hex(reply).c_str(), bytes_hex(pong).c_str(), bytes_hex(stray).c_str(),
                  pi ? pi->rx_line_mismatch() : 99));
    }

    // PI-83 - THE NEXT SWITCHES FIRST. A Next already at 30 hears a byte whose frame interval
    // ends with the Pi at 921600: the later reading carries it although the earlier one
    // (115176) does not.
    {
        TempFifoCable cable("pi-follow-first");
        ScriptedPi src;
        Emulator emu;
        emu.init(pi_scripted_config(cable.base(), src));
        pi_timing_28mhz(emu);
        const bool attached = cable.attach();
        emu.nextreg().write(0xA0, 0x30);
        pi_set_prescaler(emu, 30);
        pi_frames(emu, 1);
        cable.send({0x51});
        src.line = kPi921600;
        const std::vector<uint8_t> got = pi_frames(emu, 3);
        const PiUartDevice* pi = emu.pi_uart();
        check("PI-83",
              "a Pi byte drained in the frame whose reading shows the Pi at 921600 crosses to a Next at "
              "prescaler 30, which only the later of the two readings of its batch carries",
              pi && attached && got == std::vector<uint8_t>({0x51}) && pi->rx_line_mismatch() == 0,
              fmt("got [%s] (want 51) mismatch=%zu (want 0)", bytes_hex(got).c_str(),
                  pi ? pi->rx_line_mismatch() : 99));
    }

    // PI-84 - THE READING FOLLOWS THE DRAIN. At the reading that shows the switch the Pi writes
    // a byte (sent after the switch, after the drain). It is judged at 921600 in the next frame
    // and lost at 243; read before the drain it would be bracketed by the earlier 115176.
    {
        TempFifoCable cable("pi-follow-order");
        ScriptedPi src;
        Emulator emu;
        emu.init(pi_scripted_config(cable.base(), src));
        pi_timing_28mhz(emu);
        const bool attached = cable.attach();
        emu.nextreg().write(0xA0, 0x30);
        pi_set_prescaler(emu, 243);
        pi_frames(emu, 1);
        src.hook = [&] {
            src.line = kPi921600;
            cable.send({0x4E});
            src.hook = nullptr;
        };
        const std::vector<uint8_t> got = pi_frames(emu, 4);
        const PiUartDevice* pi = emu.pi_uart();
        check("PI-84",
              "the Pi's line is read after the pipe is drained: a byte written at the very reading that "
              "shows the switch to 921600 is judged at 921600, not at the 115176 before it, and is lost "
              "to a Next at prescaler 243",
              pi && attached && got.empty() && pi->rx_line_mismatch() == 1,
              fmt("got [%s] (want none) mismatch=%zu (want 1)", bytes_hex(got).c_str(),
                  pi ? pi->rx_line_mismatch() : 99));
    }

    // PI-85 - THE PI SETS THE PACE. At 921600 baud (303 ticks a byte) 3000 queued bytes are
    // consumed at that rate in one frame, whether UART 1 matches (30) or not (243).
    {
        std::size_t consumed[2] = {0, 0};
        uint64_t    frame_ticks = 0;
        bool        ok          = true;
        const uint32_t ps[2]    = {30, 243};
        for (int i = 0; i < 2; ++i) {
            TempFifoCable cable(i == 0 ? "pi-follow-pace-a" : "pi-follow-pace-b");
            ScriptedPi src;
            src.line = kPi921600;
            Emulator emu;
            emu.init(pi_scripted_config(cable.base(), src));
            pi_timing_28mhz(emu);
            ok = cable.attach() && ok;
            emu.nextreg().write(0xA0, 0x30);
            pi_set_prescaler(emu, ps[i]);
            pi_frames(emu, 2);
            cable.send(std::vector<uint8_t>(3000, 0x55));
            pi_frame(emu, 0x30);
            const PiUartDevice* pi = emu.pi_uart();
            if (!pi) { ok = false; continue; }
            consumed[i] = pi->link().delivered() + pi->rx_line_mismatch();
            frame_ticks = emu.timing().master_cycles_per_frame;
        }
        const long want = static_cast<long>(frame_ticks / 303);
        const long a = static_cast<long>(consumed[0]);
        const long b = static_cast<long>(consumed[1]);
        check("PI-85",
              "Pi bytes leave the link at the Pi's own speed as read from its PL011: at 921600 baud "
              "(303 ticks a byte) one frame consumes the same 1800-odd of 3000 queued bytes at "
              "prescaler 30 and at 243",
              ok && frame_ticks > 0 && a - b <= 1 && b - a <= 1 && a >= want - 2 && a <= want + 2
                  && a < 3000,
              fmt("ok=%d consumed %ld at 30, %ld at 243 (want equal +-1, near %ld = %llu ticks / 303)",
                  ok ? 1 : 0, a, b, want, static_cast<unsigned long long>(frame_ticks)));
    }

    // PI-86 - THE GUEST'S BYTES FOLLOW THE READING TOO. At 921600 a Next at 30 is heard by the
    // Pi, a Next at 243 is not (counted); once the Pi is back at 115176, 243 is heard again.
    {
        TempFifoCable cable("pi-follow-tx");
        ScriptedPi src;
        src.line = kPi921600;
        Emulator emu;
        emu.init(pi_scripted_config(cable.base(), src));
        pi_timing_28mhz(emu);
        const bool attached = cable.attach();
        emu.nextreg().write(0xA0, 0x30);
        pi_frames(emu, 1);

        pi_set_prescaler(emu, 30);
        pi_transmit_frame(emu, 0x30, 0x41);
        const std::vector<uint8_t> a = cable.drain();
        pi_set_prescaler(emu, 243);
        pi_transmit_frame(emu, 0x30, 0x42);
        const std::vector<uint8_t> b = cable.drain();
        const PiUartDevice* pi = emu.pi_uart();
        const std::size_t lost = pi ? pi->tx_line_mismatch() : 99;
        src.line = kPi115176;
        pi_frames(emu, 1);
        pi_transmit_frame(emu, 0x30, 0x43);
        const std::vector<uint8_t> c = cable.drain();
        check("PI-86",
              "the Pi hears the guest only while UART 1 matches the speed read from its PL011: prescaler "
              "30 at 921600 yes, 243 no (counted), 243 again once the Pi is back at 115176",
              pi && attached && a == std::vector<uint8_t>({0x41}) && b.empty() && lost == 1
                  && c == std::vector<uint8_t>({0x43}),
              fmt("at 30 [%s] (want 41) at 243 [%s] (want none) mismatch=%zu (want 1) back at 115176 [%s] "
                  "(want 43)",
                  bytes_hex(a).c_str(), bytes_hex(b).c_str(), lost, bytes_hex(c).c_str()));
    }

    // PI-87 - THE NEXT'S CLOCK IS THE VIDEO TIMING'S. At 921600 the prescaler window is 29..32
    // at the base 28 MHz and 30..32 at NR 0x11 = 1 (28571429 Hz): 29 crosses only at timing 0.
    {
        TempFifoCable cable("pi-follow-clk");
        ScriptedPi src;
        src.line = kPi921600;
        Emulator emu;
        emu.init(pi_scripted_config(cable.base(), src));
        pi_timing_28mhz(emu);
        const bool attached = cable.attach();
        emu.nextreg().write(0xA0, 0x30);
        pi_frames(emu, 1);

        auto set_timing = [&](uint8_t v) {
            emu.nextreg().write(0x03, 0x07);   // config mode: NR 0x11 is writable there
            emu.nextreg().write(0x11, v);
        };
        auto heard = [&](uint32_t prescaler, uint8_t byte) {
            pi_set_prescaler(emu, prescaler);
            pi_transmit_frame(emu, 0x30, byte);
            return cable.drain();
        };
        set_timing(1);
        const bool timing1 = emu.nextreg().cached(0x11) == 1;
        const std::vector<uint8_t> a = heard(29, 0x41);
        const std::vector<uint8_t> b = heard(31, 0x42);
        set_timing(0);
        const bool timing0 = emu.nextreg().cached(0x11) == 0;
        const std::vector<uint8_t> c = heard(29, 0x43);
        check("PI-87",
              "the prescaler window follows NR 0x11's clock: prescaler 29 at 921600 baud is lost at "
              "28571429 Hz and heard at 28 MHz, 31 is heard at both (nextreg.txt 0x11, ports.txt "
              "'prescaler = Fsys / baudrate')",
              attached && timing1 && timing0 && a.empty() && b == std::vector<uint8_t>({0x42})
                  && c == std::vector<uint8_t>({0x43}),
              fmt("timing1=%d timing0=%d; 29 at 28.57M [%s] (want none), 31 [%s] (want 42), 29 at 28M [%s] "
                  "(want 43)",
                  timing1 ? 1 : 0, timing0 ? 1 : 0, bytes_hex(a).c_str(), bytes_hex(b).c_str(),
                  bytes_hex(c).c_str()));
    }

    // PI-88 - A FAILED READING KEEPS THE LAST ONE; A PI WITH NO SPEED HEARS AND SAYS NOTHING.
    {
        TempFifoCable cable("pi-follow-fail");
        ScriptedPi src;
        src.line = kPi921600;
        Emulator emu;
        emu.init(pi_scripted_config(cable.base(), src));
        pi_timing_28mhz(emu);
        const bool attached = cable.attach();
        emu.nextreg().write(0xA0, 0x30);
        pi_set_prescaler(emu, 30);
        pi_frames(emu, 1);

        src.ok = false;                       // QEMU stops answering: the last line stands
        pi_frames(emu, 2);
        cable.send({0x42});
        const std::vector<uint8_t> in_a = pi_frames(emu, 3);
        pi_transmit_frame(emu, 0x30, 0x41);
        const std::vector<uint8_t> out_a = cable.drain();

        src.ok   = true;                      // the Pi's UART is not set up (IBRD 0)
        src.line = PiLine{0, 0x70};
        pi_frames(emu, 1);
        std::vector<uint8_t> in_b, out_b;
        for (uint32_t p : {243u, 30u}) {
            pi_set_prescaler(emu, p);
            cable.send({0x43});
            const std::vector<uint8_t> g = pi_frames(emu, 3);
            in_b.insert(in_b.end(), g.begin(), g.end());
            pi_transmit_frame(emu, 0x30, 0x44);
            const std::vector<uint8_t> h = cable.drain();
            out_b.insert(out_b.end(), h.begin(), h.end());
        }
        const PiUartDevice* pi = emu.pi_uart();
        check("PI-88",
              "a reading that fails keeps the last line (the 921600 link still carries both ways at "
              "prescaler 30); a Pi whose UART is not set up (divisor 0) carries nothing either way, and "
              "both losses are counted",
              pi && attached && in_a == std::vector<uint8_t>({0x42})
                  && out_a == std::vector<uint8_t>({0x41}) && in_b.empty() && out_b.empty()
                  && pi->rx_line_mismatch() == 2 && pi->tx_line_mismatch() == 2,
              fmt("failed reading: in [%s] (want 42) out [%s] (want 41); no speed: in [%s] out [%s] (want "
                  "none) rx_mismatch=%zu tx_mismatch=%zu (want 2, 2)",
                  bytes_hex(in_a).c_str(), bytes_hex(out_a).c_str(), bytes_hex(in_b).c_str(),
                  bytes_hex(out_b).c_str(), pi ? pi->rx_line_mismatch() : 99,
                  pi ? pi->tx_line_mismatch() : 99));
    }

    // PI-89 - ONE READING PER LIVE FRAME, AFTER THE DRAIN, NONE WHILE INERT. Five live frames
    // (two of them with the GPIO gate closed) read five times; two frames of a rewind replay and
    // two of RZX playback read none; and the reading sees the bytes written before its frame
    // already drained.
    {
        TempFifoCable cable("pi-follow-calls");
        ScriptedPi src;
        Emulator emu;
        emu.init(pi_scripted_config(cable.base(), src));
        pi_timing_28mhz(emu);
        const bool attached = cable.attach();
        std::size_t seen = 0;
        src.hook = [&] {
            const PiUartDevice* p = emu.pi_uart();
            seen = p ? p->link().received() : 0;
        };
        pi_frames(emu, 3, 0x30);
        pi_frames(emu, 2, 0x00);
        const int live = src.calls;
        cable.send({0x01, 0x02, 0x03});
        pi_frame(emu, 0x30);
        const std::size_t seen_at_read = seen;
        const int after_bytes = src.calls;

        emu.set_replay_mode(true);
        pi_frames(emu, 2, 0x30);
        emu.set_replay_mode(false);
        const int replay = src.calls;
        RzxRecording rec;
        rec.frames.resize(50);
        emu.rzx_player().start(std::move(rec));
        pi_frames(emu, 2, 0x30);
        const bool playing = emu.rzx_player().is_playing();
        emu.rzx_player().stop();
        const int rzx = src.calls;
        check("PI-89",
              "the Pi's line is read once per live frame, also while the GPIO gate is closed, after the "
              "pipe was drained (the reading sees the 3 bytes written before the frame), and not at all "
              "during a rewind replay or an RZX playback",
              attached && live == 5 && after_bytes == 6 && seen_at_read == 3 && replay == 6 && rzx == 6
                  && playing,
              fmt("live frames %d (want 5) after bytes %d (want 6) received at the reading %zu (want 3) "
                  "after replay %d (want 6) after RZX %d (want 6) playing=%d",
                  live, after_bytes, seen_at_read, replay, rzx, playing ? 1 : 0));
    }

    // PI-91 - THE PACE USES THE NEXT'S CLOCK. At NR 0x11 = 1 (28571429 Hz) a Pi byte at 921600
    // lasts round(10 * 28571429 * 208 / 192 MHz) = 310 ticks, not the 303 of 28 MHz: one frame
    // consumes frame_ticks / 310 of 3000 queued bytes.
    {
        TempFifoCable cable("pi-follow-pace-clk");
        ScriptedPi src;
        src.line = kPi921600;
        Emulator emu;
        emu.init(pi_scripted_config(cable.base(), src));
        const bool attached = cable.attach();
        emu.nextreg().write(0x03, 0x07);
        emu.nextreg().write(0x11, 0x01);
        emu.nextreg().write(0xA0, 0x30);
        pi_set_prescaler(emu, 30);
        pi_frames(emu, 2);
        cable.send(std::vector<uint8_t>(3000, 0x55));
        pi_frame(emu, 0x30);
        const PiUartDevice* pi = emu.pi_uart();
        const uint32_t t1 = PiUartDevice::pi_byte_ticks(kPi921600, 28571429);
        const uint64_t frame_ticks = emu.timing().master_cycles_per_frame;
        const long consumed = pi ? static_cast<long>(pi->link().delivered() + pi->rx_line_mismatch()) : -1;
        const long want = static_cast<long>(frame_ticks / t1);
        const long at28 = static_cast<long>(frame_ticks / PiUartDevice::pi_byte_ticks(kPi921600, 28000000));
        check("PI-91",
              "Pi bytes are paced by the Next's own clock (NR 0x11): at timing 1 a 921600-baud byte "
              "lasts 310 ticks and one frame consumes the matching share of the queue, not the 28 MHz one",
              attached && t1 == 310 && consumed >= want - 2 && consumed <= want + 2 &&
                  (at28 - want) > 10,
              fmt("attached=%d ticks %u (want 310) consumed %ld (want %ld +-2; 28 MHz would give %ld)",
                  attached ? 1 : 0, t1, consumed, want, at28));
    }

    // PI-92 - THE SWITCH FRAME KEEPS THE EARLIER RATE. 600 bytes written at 115176 are drained in the
    // frame whose reading shows the Pi at 921600; a Next still at 243 hears them (the earlier reading
    // carries), and the frame consumes them at the 115176 pace (one frame, frame_ticks / 2431), not
    // at the 921600 one (all 600).
    {
        TempFifoCable cable("pi-follow-switch-pace");
        ScriptedPi src;
        Emulator emu;
        emu.init(pi_scripted_config(cable.base(), src));
        pi_timing_28mhz(emu);
        const bool attached = cable.attach();
        emu.nextreg().write(0xA0, 0x30);
        pi_set_prescaler(emu, 243);
        pi_frames(emu, 2);
        cable.send(std::vector<uint8_t>(600, 0x55));   // drained first, then the reading shows 921600
        src.line = kPi921600;
        pi_frame(emu, 0x30);
        const PiUartDevice* pi = emu.pi_uart();
        const long delivered = pi ? static_cast<long>(pi->link().delivered()) : -1;
        const long want = static_cast<long>(emu.timing().master_cycles_per_frame /
                                            PiUartDevice::pi_byte_ticks(kPi115176, 28000000));
        check("PI-92",
              "a batch drained in the frame the Pi's reading switches to 921600 and heard only by the "
              "earlier reading (the Next at 243) is paced at the earlier reading's speed: the frame "
              "consumes about frame_ticks / 2431 of its 600 bytes",
              attached && delivered >= want - 3 && delivered <= want + 3 && delivered < 600 &&
                  pi->rx_line_mismatch() == 0,
              fmt("delivered %ld (want %ld +-3, under 600) mismatch=%zu", delivered, want,
                  pi ? pi->rx_line_mismatch() : 99));
    }

    // PI-93 - BYTES LOST AT A CLOSED GATE STILL LEAVE THEIR BATCH. 1000 bytes at 115176 are written
    // while NR 0xA0 does not connect UART 1 (dropped, a frame's worth at a time), the Pi switches to
    // 921600 meanwhile, 600 more arrive at 921600, and the gate is opened: the old batch's remainder
    // is judged at 115176 (it crosses to a Next at 243), the 600 at 921600 are all lost.
    {
        TempFifoCable cable("pi-follow-gate-batches");
        ScriptedPi src;
        Emulator emu;
        emu.init(pi_scripted_config(cable.base(), src));
        pi_timing_28mhz(emu);
        const bool attached = cable.attach();
        emu.nextreg().write(0xA0, 0x30);
        pi_set_prescaler(emu, 243);
        pi_frames(emu, 2);
        cable.send(std::vector<uint8_t>(1000, 0x55));
        pi_frame(emu, 0x00);                         // closed: ~233 lost, batch 1 still holds the rest
        src.line = kPi921600;
        pi_frame(emu, 0x00);                         // the switch frame, nothing written
        cable.send(std::vector<uint8_t>(600, 0x66));
        pi_frame(emu, 0x00);                         // batch 2: 600 bytes, both readings 921600
        const std::size_t dropped_closed = emu.pi_uart() ? emu.pi_uart()->link().dropped() : 0;
        std::vector<uint8_t> heard = pi_frames(emu, 8, 0x30);
        const PiUartDevice* pi = emu.pi_uart();
        std::size_t sixes = 0;
        for (uint8_t b : heard) sixes += b == 0x66;
        check("PI-93",
              "bytes lost at a closed NR 0xA0 gate leave their batch like any other: after the gate "
              "opens, the rest of the first batch (115176) crosses to a Next at 243 and each of the "
              "600 bytes of the second (921600) is lost and counted",
              attached && dropped_closed >= 600 && pi && pi->rx_line_mismatch() == 600 && sixes == 0 &&
                  heard.size() > 0,
              fmt("dropped while closed %zu (want >= 600) mismatch=%zu (want 600) later heard %zu of "
                  "which 0x66: %zu (want 0, others > 0)",
                  dropped_closed, pi ? pi->rx_line_mismatch() : 99, heard.size(), sixes));
    }

    // PI-94 - A BATCH DOES NOT SURVIVE ITS QUEUE. The peer goes away (the Next's write to the dead
    // host end discards the queued Pi bytes), the Pi is at 921600 when a new peer comes back, and
    // its first bytes are judged by their own reading, not by the old batch's.
    {
        TempFifoCable cable("pi-follow-peer-loss");
        ScriptedPi src;
        Emulator emu;
        emu.init(pi_scripted_config(cable.base(), src));
        pi_timing_28mhz(emu);
        const bool attached = cable.attach();
        emu.nextreg().write(0xA0, 0x30);
        pi_set_prescaler(emu, 243);
        pi_frames(emu, 2);
        pi_transmit_frame(emu, 0x30, 0x40);          // opens the host's end (the loss shows on a write to it)
        cable.drain();
        cable.send(std::vector<uint8_t>(4000, 0x55));
        pi_frame(emu, 0x30);                         // ~233 consumed, the rest queued: batch 1 holds them
        cable.close_host_tx_reader();
        pi_transmit_frame(emu, 0x30, 0x41);          // EPIPE: the queue is discarded with the peer
        pi_frames(emu, 2);
        const bool reopened = cable.open_tx_reader_now();
        src.line = kPi921600;
        pi_frames(emu, 2);
        cable.send(std::vector<uint8_t>(10, 0x77));
        const std::vector<uint8_t> heard = pi_frames(emu, 3);
        const PiUartDevice* pi = emu.pi_uart();
        check("PI-94",
              "after a peer loss discarded the queue, bytes of a new peer are judged by their own "
              "reading, not by the batch of the discarded ones: ten bytes at 921600 to a Next at 243 "
              "are all lost and counted",
              attached && reopened && pi && pi->rx_line_mismatch() == 10 && heard.empty() &&
                  pi->link().delivered() > 0 && pi->link().delivered() < 4000,
              fmt("reopened=%d mismatch=%zu (want 10) heard [%s] (want none) delivered %zu (want 1..3999: "
                  "the queue was cut short by the loss)",
                  reopened ? 1 : 0, pi ? pi->rx_line_mismatch() : 99, bytes_hex(heard).c_str(),
                  pi ? pi->link().delivered() : 0));
    }

    // PI-95 - NO FIRMWARE, NO SETTING: a machine that never ran NextZXOS (jnext's power-on NR 0x11)
    // is a 28 MHz Next, so prescaler 243 (the 115200 value at 28 MHz) carries the console both ways.
    {
        TempFifoCable cable("pi-no-firmware");
        Emulator emu;
        emu.init(pi_config(cable.base()));
        const bool attached = cable.attach();
        emu.nextreg().write(0xA0, 0x30);
        pi_set_prescaler(emu, 243);
        cable.send({0x53});
        const std::vector<uint8_t> in = pi_frames(emu, 2);
        pi_transmit_frame(emu, 0x30, 0x42);
        const std::vector<uint8_t> out = cable.drain();
        check("PI-95",
              "a machine with no firmware boot (NR 0x11 at its power-on value, 28 MHz) carries "
              "the Pi link at prescaler 243 in both directions",
              attached && emu.nextreg().cached(0x11) == 0 && in == std::vector<uint8_t>({0x53}) &&
                  out == std::vector<uint8_t>({0x42}),
              fmt("NR 0x11=%u (want 0) in [%s] (want 53) out [%s] (want 42)",
                  static_cast<unsigned>(emu.nextreg().cached(0x11)), bytes_hex(in).c_str(),
                  bytes_hex(out).c_str()));
    }
}

static void test_pi_qemu() {
    set_group("PI");

    // ── PI-06 — the QEMU command line: a Raspberry Pi (QEMU raspi0) booting the
    // directory's kernel and device tree from the overlay, with its console
    // UART on the pipe chardev whose FIFOs jnext opens, QMP on a pipe of its own
    // (the Pi's speed is read there), no HMP monitor and no display. Paths with
    // commas are escaped the QEMU way (doubled).
    {
        PiQemu::Spec spec;
        spec.dir = "/n";
        const std::vector<std::string> a = PiQemu::build_args(spec, "/run/uart");
        const bool shape =
            contains(a, "-M", "raspi0")
            && contains(a, "-kernel", "/n/boot/kernel.img")
            && contains(a, "-dtb", "/n/boot/bcm2708-rpi-zero.dtb")
            && contains(a, "-drive", "file=/n/overlay.qcow2,if=sd,format=qcow2")
            && contains(a, "-chardev", "pipe,id=pi,path=/run/uart")
            && contains(a, "-serial", "chardev:pi")
            && contains(a, "-monitor", "none")
            && contains(a, "-qmp", "pipe:/run/uart.qmp")
            && contains(a, "-display", "none")
            && contains(a, "-device", "usb-audio,audiodev=snd0,buffer=16384,port=1");
        const std::string wav  = PiQemu::audiodev_arg("wav:/x,y.wav");
        const std::string none = PiQemu::audiodev_arg("none");
        const std::string dflt = PiQemu::audiodev_arg("host");
#ifdef __APPLE__
        const bool dflt_ok = dflt.rfind("coreaudio,id=snd0", 0) == 0;
#else
        const bool dflt_ok = dflt == "pa,id=snd0";
#endif
        check("PI-06",
              "jnext builds a raspi0 command line booting the NextPi "
              "directory's kernel, device tree and overlay, with the console UART "
              "on the pipe chardev jnext opens; -audiodev is `host`: the platform's "
              "default output, a named driver, or wav:FILE",
              shape && wav == "wav,id=snd0,path=/x,,y.wav" && none == "none,id=snd0" && dflt_ok,
              fmt("shape=%d wav='%s' (want wav,id=snd0,path=/x,,y.wav) none='%s' "
                  "default='%s'",
                  shape ? 1 : 0, wav.c_str(), none.c_str(), dflt.c_str()));
    }

    // ── PI-07 — the refusals, each one a usage error before the machine boots
    // and none leaving a process behind: an incomplete NextPi directory, a
    // QEMU that is not installed, and a QEMU that dies at once.
    {
        FakeNextPi fake("refuse");
        std::string err_dir, err_bin, err_dies;

        PiQemu::Spec empty_dir;
        empty_dir.dir = (std::filesystem::temp_directory_path() / ("jnext-no-nextpi-" + pid_tag())).string();
        PiQemu a;
        const bool dir_refused = !a.start(empty_dir, err_dir)
                                 && err_dir.find("incomplete") != std::string::npos;

        PiQemu::Spec no_qemu;
        no_qemu.dir         = fake.dir();
        no_qemu.qemu_binary = fake.bin("no-such-qemu");
        PiQemu b;
        const bool bin_refused = !b.start(no_qemu, err_bin)
                                 && err_bin.find("not found") != std::string::npos && !b.running();

        PiQemu::Spec dies;
        dies.dir         = fake.dir();
        dies.qemu_binary = fake.bin("qemu-fails");
        PiQemu c;
        const bool dies_refused = !c.start(dies, err_dies)
                                  && err_dies.find("exited at once") != std::string::npos
                                  && !c.running();

        check("PI-07",
              "starting NextPi is refused before boot, leaving nothing running, when the "
              "NextPi directory is incomplete, when QEMU is not installed, "
              "and when QEMU exits at once",
              fake.ok() && dir_refused && bin_refused && dies_refused,
              fmt("fixture=%d dir='%s' binary='%s' dies='%s'", fake.ok() ? 1 : 0,
                  err_dir.c_str(), err_bin.c_str(), err_dies.c_str()));
    }

    // ── PI-08 — THE FEATURE, end to end with the stand-in. jnext creates the
    // overlay (via qemu-img) and the FIFOs, spawns "QEMU", and the Emulator
    // built from the resulting config hears the Pi's "SUP> " on UART 1 and is
    // heard by it, NR 0xA0 = 0x30 as `.pisend` sets it. Destroying the launcher
    // stops the process and removes the FIFOs.
    {
        FakeNextPi fake("e2e");
        PiQemu::Spec spec;
        spec.dir         = fake.dir();
        spec.qemu_binary = fake.bin("qemu-system-arm");
        spec.audio       = "none";

        auto qemu = std::make_unique<PiQemu>();
        std::string error;
        const bool started = fake.ok() && qemu->start(spec, error);
        const bool overlay = std::filesystem::exists(std::filesystem::path(fake.dir()) / "overlay.qcow2");
        const int  pid     = qemu->pid();
        const std::filesystem::path fifo_dir = std::filesystem::path(qemu->rx_path()).parent_path();

        std::vector<uint8_t> heard;
        bool sent = false;
        if (started && fake.wait_ready()) {   // the Pi has its chardev open: start() returning does not say so
            Emulator emu;
            emu.init(pi_qemu_config(*qemu));
            pi_timing_28mhz(emu);
            for (int f = 0; f < 4 && heard.size() < 5; ++f) {
                const std::vector<uint8_t> got = pi_frame(emu, 0x30);
                heard.insert(heard.end(), got.begin(), got.end());
            }
            pi_transmit_frame(emu, 0x30, 0x0D);
            sent = fake.wait_received("\r");
        }
        const bool args_ok = fake.args().find("pipe,id=pi,path=") != std::string::npos;

        // SIGTERM ends QEMU at once; the 3 s SIGKILL fallback is for a QEMU
        // that ignores it, and must not be what stops a well-behaved one.
        const auto t0 = std::chrono::steady_clock::now();
        qemu.reset();
        const long stop_ms = static_cast<long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - t0).count());
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const bool stopped     = !process_alive(pid) && stop_ms < 2000;
        const bool fifos_gone  = !fifo_dir.empty() && !std::filesystem::exists(fifo_dir);

        check("PI-08",
              "NextPi end to end: jnext creates the overlay and the FIFOs, "
              "starts QEMU on its pipe chardev, the guest reads the Pi's SUP> on "
              "UART 1 and the Pi receives the guest's byte; stopping the launcher "
              "ends the process with SIGTERM (not the SIGKILL fallback) and removes "
              "the FIFOs",
              started && overlay && args_ok
                  && heard == std::vector<uint8_t>({'S', 'U', 'P', '>', ' '}) && sent
                  && stopped && fifos_gone,
              fmt("started=%d (%s) overlay=%d args=%d guest heard [%s] (want 53 55 50 "
                  "3E 20) pi received=%d stopped=%d (%ld ms, want < 2000) fifos_gone=%d",
                  started ? 1 : 0, error.c_str(), overlay ? 1 : 0, args_ok ? 1 : 0,
                  bytes_hex(heard).c_str(), sent ? 1 : 0, stopped ? 1 : 0, stop_ms,
                  fifos_gone ? 1 : 0));
    }

    // ── PI-09 — A HARD RESET DOES NOT REBOOT THE PI. The launcher belongs to
    // the process, so a second Emulator built from the same config (what a
    // cold boot does) re-opens the same FIFOs and reaches the SAME Pi process,
    // which never saw the first Emulator go away.
    {
        FakeNextPi fake("coldboot");
        PiQemu::Spec spec;
        spec.dir         = fake.dir();
        spec.qemu_binary = fake.bin("qemu-system-arm");
        spec.audio       = "none";
        PiQemu qemu;
        std::string error;
        const bool started = fake.ok() && qemu.start(spec, error);
        const int  pid     = qemu.pid();

        bool first = false, second = false;
        if (started && fake.wait_ready()) {   // the Pi has its chardev open: start() returning does not say so
            {
                Emulator emu;
                emu.init(pi_qemu_config(qemu));
                pi_timing_28mhz(emu);
                pi_transmit_frame(emu, 0x30, 'A');
                first = fake.wait_received("A");
            }
            Emulator emu;
            emu.init(pi_qemu_config(qemu));
            pi_timing_28mhz(emu);
            pi_transmit_frame(emu, 0x30, 'B');
            second = fake.wait_received("AB");
        }

        check("PI-09",
              "a rebuilt Emulator (a hard reset) reconnects to the same running Pi "
              "through the same FIFOs; the Pi received both machines' bytes in order",
              started && first && second && qemu.pid() == pid && process_alive(pid),
              fmt("started=%d (%s) first=%d second=%d received='%s' (want AB) "
                  "same_pid=%d alive=%d",
                  started ? 1 : 0, error.c_str(), first ? 1 : 0, second ? 1 : 0,
                  fake.received().c_str(), qemu.pid() == pid ? 1 : 0,
                  process_alive(pid) ? 1 : 0));
    }
}

static void test_nextpi_review_rows() {
    set_group("PI");
    namespace fs = std::filesystem;

    // ── PI-15 — THE REPLAY GATE, the JOY-20 posture for the Pi. While a rewind
    // or an RZX playback re-executes frames, Emulator::service_pi_uart_frame
    // holds the link inert: a replayed transmission does not reach the Pi a
    // second time, and the Pi's bytes are not read (they stay in the pipe for
    // the timeline that resumes). Afterwards both flow again.
    {
        TempFifoCable cable("pi-replay");
        Emulator emu;
        emu.init(pi_config(cable.base()));
        pi_timing_28mhz(emu);
        const bool attached = cable.attach();

        pi_transmit_frame(emu, 0x30, 0xD1);
        const std::vector<uint8_t> live_before = cable.drain();

        emu.set_replay_mode(true);
        cable.send({0xE1, 0xE2});
        pi_transmit_frame(emu, 0x30, 0xD2);
        const std::vector<uint8_t> during = cable.drain();
        const PiUartDevice* pi = emu.pi_uart();
        const bool not_read = pi && pi->link().received() == 0;

        emu.set_replay_mode(false);
        std::vector<uint8_t> heard;
        for (int f = 0; f < 3; ++f) {
            const std::vector<uint8_t> got = pi_frame(emu, 0x30);
            heard.insert(heard.end(), got.begin(), got.end());
        }
        pi_transmit_frame(emu, 0x30, 0xD3);
        const std::vector<uint8_t> live_after = cable.drain();
        check("PI-15",
              "during a rewind/RZX replay the NextPi link is inert: the guest's replayed byte "
              "does not reach the Pi and the Pi's bytes are not consumed; afterwards they "
              "arrive and the guest is heard again",
              attached && live_before == std::vector<uint8_t>({0xD1}) && during.empty() && not_read &&
                  heard == std::vector<uint8_t>({0xE1, 0xE2}) && live_after == std::vector<uint8_t>({0xD3}),
              fmt("before=[%s] during=[%s] (want empty) not_read=%d heard=[%s] (want E1 E2) after=[%s]",
                  bytes_hex(live_before).c_str(), bytes_hex(during).c_str(), not_read ? 1 : 0,
                  bytes_hex(heard).c_str(), bytes_hex(live_after).c_str()));
    }

    // ── PI-17 — SIGKILL ESCALATION: a QEMU that ignores SIGTERM is killed —
    // with its watchdog — once the grace period is over, and stop() returns.
    {
        FakeNextPi fake("stubborn");
        PiQemu::Spec spec;
        spec.dir           = fake.dir();
        spec.qemu_binary   = fake.bin("qemu-stubborn");
        spec.audio         = "none";
        spec.stop_grace_ms = 300;
        auto qemu = std::make_unique<PiQemu>();
        std::string error;
        const bool started = fake.ok() && qemu->start(spec, error);
        const int child = fake.child_pid();
        const auto t0 = std::chrono::steady_clock::now();
        qemu.reset();
        const long ms = static_cast<long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0).count());
        const bool killed = child > 0 && gone_within(child, 1000);
        check("PI-17",
              "a QEMU that ignores SIGTERM is SIGKILLed with its watchdog once the stop grace "
              "period is over, and stop() returns",
              started && killed && ms >= 300 && ms < 3000,
              fmt("started=%d (%s) child=%d killed=%d stop took %ld ms (want 300..3000)",
                  started ? 1 : 0, error.c_str(), child, killed ? 1 : 0, ms));
    }

    // ── PI-18 / PI-19 — THE CHILD. Its locale is C whatever jnext's is (set
    // in the child only), and it inherits none of jnext's descriptors: a file
    // jnext holds open at fd 57 without close-on-exec is not open in QEMU.
    {
        FakeNextPi fake("child");
        const char* old_lang = std::getenv("LANG");
        const char* old_lc   = std::getenv("LC_ALL");
        const std::string saved_lang = old_lang ? old_lang : "";
        const std::string saved_lc   = old_lc ? old_lc : "";
        jtp::set_env("LANG", "es_ES.UTF-8");
        jtp::set_env("LC_ALL", "es_ES.UTF-8");
        const int leak = ::open(fake.dir().c_str(), O_RDONLY);
        const bool leak_ok = leak >= 0 && ::dup2(leak, 57) == 57;
        if (leak >= 0 && leak != 57) ::close(leak);

        PiQemu::Spec spec;
        spec.dir         = fake.dir();
        spec.qemu_binary = fake.bin("qemu-system-arm");
        spec.audio       = "none";
        PiQemu qemu;
        std::string error;
        const bool started = fake.ok() && qemu.start(spec, error) && fake.child_pid() > 0;
        const bool jnext_locale_kept = std::string(std::getenv("LANG")) == "es_ES.UTF-8";
        if (old_lang) jtp::set_env("LANG", saved_lang.c_str()); else jtp::unset_env("LANG");
        if (old_lc) jtp::set_env("LC_ALL", saved_lc.c_str()); else jtp::unset_env("LC_ALL");
        if (leak_ok) ::close(57);

        // Exactly LANG and LC_ALL are the promise, each present once and C.
        // Other variables may legitimately carry jnext's locale (a GNOME
        // session exports GDM_LANG=es_ES.UTF-8), so they are not searched.
        const std::string env = "\n" + fake.file("env");
        auto count = [&env](const char* line) {
            std::size_t n = 0;
            for (std::size_t at = env.find(line); at != std::string::npos; at = env.find(line, at + 1)) ++n;
            return n;
        };
        const bool env_c = count("\nLANG=") == 1 && count("\nLANG=C\n") == 1 &&
                           count("\nLC_ALL=") == 1 && count("\nLC_ALL=C\n") == 1;
        check("PI-18",
              "QEMU runs with LANG=C and LC_ALL=C set in its own environment, whatever jnext's "
              "locale is, and jnext's own environment is left alone",
              started && env_c && jnext_locale_kept,
              fmt("started=%d (%s) env_c=%d jnext_kept=%d", started ? 1 : 0, error.c_str(),
                  env_c ? 1 : 0, jnext_locale_kept ? 1 : 0));

        // fd 3 is the watchdog's end of its pipe, which the watchdog closes
        // for QEMU (`3<&-`): QEMU gets none of jnext's descriptors, that pipe
        // included (R3-3).
        const std::string fds = "\n" + fake.file("fds");
        const bool listed = !fake.file("fds").empty();
        const std::string fd3 = fake.file("fd3");
        check("PI-19",
              "QEMU inherits none of jnext's descriptors: a file jnext holds at fd 57 without "
              "close-on-exec is not open in the child, nor is the watchdog's pipe at fd 3",
              started && leak_ok && listed && fds.find("\n57\n") == std::string::npos && fd3 == "closed\n",
              fmt("started=%d leak_ok=%d listed=%d fd 3 %s child fds:%s", started ? 1 : 0, leak_ok ? 1 : 0,
                  listed ? 1 : 0, fd3.c_str(), fake.file("fds").c_str()));
    }

    // ── PI-20 — A KILLED jnext DOES NOT ORPHAN QEMU. A process holding a
    // running PiQemu is SIGKILLed (no destructor runs); its watchdog sees the
    // pipe close and stops QEMU, which would otherwise keep the overlay locked.
    {
        FakeNextPi fake("orphan");
        int child_qemu = 0;
        bool held = false;
#ifndef _WIN32
        const pid_t holder = ::fork();
        if (holder == 0) {
            PiQemu::Spec spec;
            spec.dir         = fake.dir();
            spec.qemu_binary = fake.bin("qemu-system-arm");
            spec.audio       = "none";
            auto* q = new PiQemu();                 // never destroyed: SIGKILLed first
            std::string e;
            if (!q->start(spec, e)) ::_exit(2);
            for (;;) ::pause();
        }
        if (holder > 0) {
            child_qemu = fake.ok() ? fake.child_pid() : 0;
            held = child_qemu > 0 && process_alive(child_qemu);
            ::kill(holder, SIGKILL);
            int st = 0;
            ::waitpid(holder, &st, 0);
        }
#endif
        const bool stopped = child_qemu > 0 && gone_within(child_qemu, 3000);
        check("PI-20",
              "when the process running NextPi is SIGKILLed, the watchdog stops QEMU instead of "
              "leaving it orphaned with the overlay locked",
              held && stopped,
              fmt("qemu pid=%d running while held=%d stopped after the kill=%d", child_qemu,
                  held ? 1 : 0, stopped ? 1 : 0));
    }

    // ── PI-26 — a FAILED START CLEANS UP what it made: the overlay it created
    // is removed (it would otherwise be reused, half-made), qemu.log is kept
    // because the error points at it.
    {
        FakeNextPi fake("cleanup");
        PiQemu::Spec spec;
        spec.dir         = fake.dir();
        spec.qemu_binary = fake.bin("qemu-fails");
        PiQemu q;
        std::string error;
        const bool refused = fake.ok() && !q.start(spec, error);
        const bool overlay_gone = !fs::exists(fs::path(fake.dir()) / "overlay.qcow2");
        const bool log_kept = fs::exists(fs::path(fake.dir()) / "qemu.log") &&
                              error.find("qemu.log") != std::string::npos;
        check("PI-26",
              "a NextPi start that fails removes the overlay it created and keeps qemu.log, "
              "which its error names",
              refused && overlay_gone && log_kept,
              fmt("refused=%d (%s) overlay_gone=%d log_kept=%d", refused ? 1 : 0, error.c_str(),
                  overlay_gone ? 1 : 0, log_kept ? 1 : 0));
    }

}

static void test_nextpi_review2_rows() {
    set_group("PI");
    namespace fs = std::filesystem;

    // ── PI-30 — NO TEMPORARY DIRECTORY (R2-6). With $TMPDIR naming no
    // directory, start() fails with an error that says so — it used to throw
    // std::filesystem_error out of jnext (SIGABRT) — and leaves nothing behind.
    {
        FakeNextPi fake("tmpdir");
        const char* old = std::getenv("TMPDIR");
        const std::string saved = old ? old : "";
        jtp::set_env("TMPDIR", "/nonexistent-jnext-tmpdir");
        PiQemu::Spec spec;
        spec.dir         = fake.dir();
        spec.qemu_binary = fake.bin("qemu-system-arm");
        spec.audio       = "none";
        bool refused = false, threw = false;
        std::string error;
        {
            PiQemu q;
            try {
                refused = !q.start(spec, error) && !q.running();
            } catch (const std::exception& ex) {
                threw = true;
                error = ex.what();
            }
        }
        if (old) jtp::set_env("TMPDIR", saved.c_str()); else jtp::unset_env("TMPDIR");
        check("PI-30",
              "with $TMPDIR naming no directory, starting NextPi fails with an error naming the "
              "temporary directory instead of throwing, and nothing is left running",
              fake.ok() && refused && !threw && error.find("temporary directory") != std::string::npos &&
                  !fs::exists(fs::path(fake.dir()) / "overlay.qcow2"),
              fmt("refused=%d threw=%d error='%s'", refused ? 1 : 0, threw ? 1 : 0, error.c_str()));
    }

    // ── PI-32 — A FAILED START KEEPS THE USER'S OVERLAY (R2-9). Only an overlay
    // the failing start created is removed: one that was there before holds
    // everything NextPi saved, and must survive.
    {
        FakeNextPi fake("keep-overlay");
        const fs::path overlay = fs::path(fake.dir()) / "overlay.qcow2";
        std::ofstream(overlay) << "NextPi's saved state";
        PiQemu::Spec spec;
        spec.dir         = fake.dir();
        spec.qemu_binary = fake.bin("qemu-fails");
        spec.audio       = "none";
        PiQemu q;
        std::string error;
        const bool refused = fake.ok() && !q.start(spec, error);
        check("PI-32",
              "a NextPi start that fails keeps an overlay that was already there (the user's saved "
              "NextPi state): only one the failing start created is removed",
              refused && slurp(overlay) == "NextPi's saved state",
              fmt("refused=%d overlay='%s'", refused ? 1 : 0, slurp(overlay).c_str()));
    }

    // ── PI-34 — THE WATCHDOG PASSES QEMU'S EXIT STATUS ON (R2-10). QEMU runs
    // under the watchdog shell; a QEMU that exits on its own with status 7
    // must show up as status 7, not as the shell's own 0.
    {
        FakeNextPi fake("status");
        PiQemu::Spec spec;
        spec.dir         = fake.dir();
        spec.qemu_binary = fake.bin("qemu-exits-7");
        spec.audio       = "none";
        PiQemu q;
        std::string error;
        const bool started = fake.ok() && q.start(spec, error);
        int status = -1;
        for (int i = 0; i < 150 && (status = q.exit_status()) == -1; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
#ifndef _WIN32
        const bool seven = status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 7;
#else
        const bool seven = false;
#endif
        check("PI-34",
              "when QEMU exits on its own, the status jnext reaps is QEMU's (7), passed on by the "
              "watchdog shell",
              started && seven, fmt("started=%d (%s) wait status=%d", started ? 1 : 0, error.c_str(), status));
    }

    // ── PI-35 — THE WATCHDOG PIPE IS CLOSE-ON-EXEC (R2-10). Every descriptor a
    // start leaves open in jnext — the watchdog pipe's write end — has
    // FD_CLOEXEC, so no other child jnext spawns (ffmpeg, a second QEMU) can
    // inherit it and keep the watchdog from ever seeing jnext go away.
    {
        FakeNextPi fake("cloexec");
        PiQemu::Spec spec;
        spec.dir         = fake.dir();
        spec.qemu_binary = fake.bin("qemu-system-arm");
        spec.audio       = "none";
        const std::set<int> before = open_fds();
        PiQemu q;
        std::string error;
        const bool started = fake.ok() && q.start(spec, error);
        std::string fresh;
        bool all_cloexec = true;
        int count = 0;
#ifndef _WIN32
        for (int fd : open_fds()) {
            if (before.count(fd)) continue;
            ++count;
            const bool ce = (::fcntl(fd, F_GETFD) & FD_CLOEXEC) != 0;
            all_cloexec = all_cloexec && ce;
            fresh += std::to_string(fd) + (ce ? "(cloexec) " : "(INHERITABLE) ");
        }
#endif
        check("PI-35",
              "every descriptor a NextPi start leaves open in jnext (the watchdog pipe's write "
              "end) is close-on-exec, so no other child can inherit it",
              started && count >= 1 && all_cloexec,
              fmt("started=%d (%s) new fds: %s", started ? 1 : 0, error.c_str(), fresh.c_str()));
    }

    // ── PI-36 — THE REPLAY GATE, RZX HALF (R2-11). PI-15 replays a rewind; an
    // RZX playback must hold the link inert the same way: the guest's byte
    // does not reach the Pi, the Pi's bytes are not read; afterwards both flow.
    {
        TempFifoCable cable("pi-rzx");
        Emulator emu;
        emu.init(pi_config(cable.base()));
        pi_timing_28mhz(emu);
        const bool attached = cable.attach();

        RzxRecording rec;
        rec.frames.resize(50);
        emu.rzx_player().start(std::move(rec));
        cable.send({0xE1});
        pi_transmit_frame(emu, 0x30, 0xD2);
        const bool playing = emu.rzx_player().is_playing();
        const std::vector<uint8_t> during = cable.drain();
        const PiUartDevice* pi = emu.pi_uart();
        const bool not_read = pi && pi->link().received() == 0;
        emu.rzx_player().stop();

        std::vector<uint8_t> heard;
        for (int f = 0; f < 3; ++f) {
            const std::vector<uint8_t> got = pi_frame(emu, 0x30);
            heard.insert(heard.end(), got.begin(), got.end());
        }
        pi_transmit_frame(emu, 0x30, 0xD3);
        const std::vector<uint8_t> after = cable.drain();
        check("PI-36",
              "during an RZX playback the NextPi link is inert: the guest's byte does not reach the "
              "Pi and the Pi's bytes are not consumed; after it they arrive and the guest is heard",
              attached && playing && during.empty() && not_read &&
                  heard == std::vector<uint8_t>({0xE1}) && after == std::vector<uint8_t>({0xD3}),
              fmt("playing=%d during=[%s] (want empty) not_read=%d heard=[%s] (want E1) after=[%s]",
                  playing ? 1 : 0, bytes_hex(during).c_str(), not_read ? 1 : 0, bytes_hex(heard).c_str(),
                  bytes_hex(after).c_str()));
    }

    // ── PI-37 / PI-45 — THE CLOSE-ON-EXEC FALLBACK (R2-12, R3-6), for systems
    // where posix_spawn cannot close descriptors itself. It marks every open
    // descriptor from 3 up (fd 57) except the one to keep (fd 58), and leaves
    // stdin, stdout and stderr alone. PI-37 runs it as used, from the list of
    // open descriptors; PI-45 runs its last resort, the number walk, and
    // checks how far that walk goes for the limits sysconf can report.
    {
#ifndef _WIN32
        auto run = [](const std::vector<std::string>& lists, std::string& detail) {
            int p[2];
            if (::pipe(p) != 0) { detail = "pipe failed"; return false; }
            const bool fixture = ::dup2(p[0], 57) == 57 && ::dup2(p[1], 58) == 58;
            ::close(p[0]);
            ::close(p[1]);
            // fd 3, the walk's lower bound (R4-1), and the last number the
            // number walk reaches (R4-2), each holding a pipe end without
            // close-on-exec. Whatever this process had at fd 3 is set aside
            // and put back.
            const int saved3 = ::fcntl(3, F_DUPFD_CLOEXEC, 100);
            const int flags3 = ::fcntl(3, F_GETFD);
            // The walk's last number is usable only below RLIMIT_NOFILE: raise
            // the soft limit to it where the hard limit allows (on Linux
            // sysconf reports that limit itself, so `top` is exactly the last
            // number walked; macOS reports a larger one and caps the raise).
            const long walk = PiQemu::fd_walk_limit(::sysconf(_SC_OPEN_MAX));
            rlimit saved_nofile{};
            ::getrlimit(RLIMIT_NOFILE, &saved_nofile);
            rlimit raised = saved_nofile;
            if (raised.rlim_cur < static_cast<rlim_t>(walk)) {
                raised.rlim_cur = std::min<rlim_t>(static_cast<rlim_t>(walk), raised.rlim_max);
                if (::setrlimit(RLIMIT_NOFILE, &raised) != 0) ::getrlimit(RLIMIT_NOFILE, &raised);
            }
            // macOS also caps descriptors at kern.maxfilesperproc whatever
            // the rlimit says, so step down to the highest number that works.
            int top = static_cast<int>(std::min<rlim_t>(static_cast<rlim_t>(walk), raised.rlim_cur)) - 1;
            while (top > 1024 && ::dup2(58, top) != top) --top;
            const bool edges = ::dup2(58, 3) == 3 && ::dup2(58, top) == top;
            if (edges) {
                ::fcntl(3, F_SETFD, 0);
                ::fcntl(top, F_SETFD, 0);
            }
            int std_flags[3];
            for (int fd = 0; fd < 3; ++fd) {
                std_flags[fd] = ::fcntl(fd, F_GETFD);
                if (std_flags[fd] >= 0) ::fcntl(fd, F_SETFD, std_flags[fd] & ~FD_CLOEXEC);
            }
            bool marked = false, kept = false, std_alone = true, fd3 = false, at_top = false;
            if (fixture && edges) {
                PiQemu::mark_close_on_exec_except(58, lists);
                marked = (::fcntl(57, F_GETFD) & FD_CLOEXEC) != 0;
                kept   = (::fcntl(58, F_GETFD) & FD_CLOEXEC) == 0;
                fd3    = (::fcntl(3, F_GETFD) & FD_CLOEXEC) != 0;
                at_top = (::fcntl(top, F_GETFD) & FD_CLOEXEC) != 0;
                for (int fd = 0; fd < 3; ++fd)
                    if (std_flags[fd] >= 0 && (::fcntl(fd, F_GETFD) & FD_CLOEXEC) != 0) std_alone = false;
            }
            for (int fd = 0; fd < 3; ++fd)
                if (std_flags[fd] >= 0) ::fcntl(fd, F_SETFD, std_flags[fd]);
            ::close(top);
            ::setrlimit(RLIMIT_NOFILE, &saved_nofile);
            if (saved3 >= 0) {
                ::dup2(saved3, 3);
                ::fcntl(3, F_SETFD, flags3);   // dup2 cleared close-on-exec; restore what fd 3 had
                ::close(saved3);
            } else {
                ::close(3);
            }
            ::close(57);
            ::close(58);
            detail = fmt("fixture=%d edges=%d 57 marked=%d 58 kept=%d fd 3 marked=%d fd %d (top) marked=%d "
                         "0-2 untouched=%d", fixture ? 1 : 0, edges ? 1 : 0, marked ? 1 : 0, kept ? 1 : 0,
                         fd3 ? 1 : 0, top, at_top ? 1 : 0, std_alone ? 1 : 0);
            return fixture && edges && marked && kept && fd3 && at_top && std_alone;
        };
        std::string listed_detail, walked_detail;
        const bool listed = run({"/proc/self/fd", "/dev/fd"}, listed_detail);
        const bool walked = run({}, walked_detail);
#else
        const bool listed = false, walked = false;
        const std::string listed_detail, walked_detail;
#endif
        check("PI-37",
              "the close-on-exec fallback marks every open descriptor from 3 up (fd 3 itself, fd 57 "
              "and the walk's last number) except the one to keep (fd 58), and leaves stdin, stdout "
              "and stderr alone",
              listed, listed_detail);
        const bool limits = PiQemu::fd_walk_limit(-1) == 65536 && PiQemu::fd_walk_limit(0) == 65536 &&
                            PiQemu::fd_walk_limit(1024) == 1024 &&
                            PiQemu::fd_walk_limit(65536) == 65536 &&
                            PiQemu::fd_walk_limit(1000000000L) == 65536;
        check("PI-45",
              "the fallback's last resort, the number walk, marks the same descriptors, fd 3 and its "
              "last number included; it goes up to sysconf's limit capped at 65536, and to 65536 when "
              "the limit is indeterminate (-1) or 0",
              walked && limits, walked_detail + fmt(" limits=%d (-1 -> %ld, 1024 -> %ld, 10^9 -> %ld)",
                                                    limits ? 1 : 0, PiQemu::fd_walk_limit(-1),
                                                    PiQemu::fd_walk_limit(1024),
                                                    PiQemu::fd_walk_limit(1000000000L)));
    }

    // ── PI-46 — THE LIST IS WHAT IS USED (R4-3). Below 65536 the number walk
    // would mark the same descriptors, so the marks alone cannot tell that
    // the list was read: the walk reports which source it used. By default
    // /proc/self/fd where it exists (Linux), else /dev/fd (macOS); /dev/fd
    // when the first list cannot be read; the number walk ("") with none.
    {
        std::string detail;
        bool ok = false;
#ifndef _WIN32
        int p[2];
        if (::pipe(p) == 0 && ::dup2(p[0], 57) == 57) {
            ::close(p[0]);
            auto marked57 = [] { return (::fcntl(57, F_GETFD) & FD_CLOEXEC) != 0; };
            auto unmark57 = [] { ::fcntl(57, F_SETFD, ::fcntl(57, F_GETFD) & ~FD_CLOEXEC); };
            std::error_code ec;
            const std::string want_default =
                std::filesystem::is_directory("/proc/self/fd", ec) ? "/proc/self/fd" : "/dev/fd";
            const std::string by_default = PiQemu::mark_close_on_exec_except(-1);
            const bool m1 = marked57();
            unmark57();
            const std::string second = PiQemu::mark_close_on_exec_except(-1, {"/nonexistent-jnext-fd-list", "/dev/fd"});
            const bool m2 = marked57();
            unmark57();
            const std::string none = PiQemu::mark_close_on_exec_except(-1, {});
            const bool m3 = marked57();
            ok = by_default == want_default && m1 && second == "/dev/fd" && m2 && none.empty() && m3;
            detail = fmt("default='%s' (want '%s') marked=%d; second='%s' marked=%d; none='%s' marked=%d",
                         by_default.c_str(), want_default.c_str(), m1 ? 1 : 0, second.c_str(), m2 ? 1 : 0,
                         none.c_str(), m3 ? 1 : 0);
            ::close(57);
            ::close(p[1]);
        }
#endif
        check("PI-46",
              "the close-on-exec fallback reads /proc/self/fd where it exists, else /dev/fd, falls "
              "back to /dev/fd when the first list cannot be read, and walks the numbers only with "
              "no list; each marks fd 57",
              ok, detail);
    }

    // ── PI-47 — THE LIST LEAVES OUT ITS OWN DIRECTORY (R4-5). Reading /dev/fd
    // (or /proc/self/fd) opens a descriptor that the listing then names; it is
    // closed before anyone acts on the list, and its number may be reused by
    // then, so it must not be in the list. The directory gets the lowest free
    // number, which the row learns first; fd 57 is open and must be listed.
    // And the directory is CLOSED again (R5-1): the lowest free number is the
    // same after each read, and after each list-reading marking walk. A
    // directory left open would be a descriptor per start that, being left
    // off the list, nothing marks close-on-exec — so it would reach QEMU.
    {
        std::string detail;
        bool ok = false;
#ifndef _WIN32
        int p[2];
        if (::pipe(p) == 0 && ::dup2(p[0], 57) == 57) {
            ::close(p[0]);
            ok = true;
            auto lowest_free = [] {
                const int fd = ::open("/dev/null", O_RDONLY);
                ::close(fd);
                return fd;
            };
            for (const char* list : {"/dev/fd", "/proc/self/fd"}) {
                const int probe = lowest_free();   // the number the directory will get
                std::vector<int> fds;
                const bool read = PiQemu::open_descriptors(list, fds);
                if (!read && std::string(list) == "/proc/self/fd") continue;   // no /proc (macOS)
                const int after_read = lowest_free();
                PiQemu::mark_close_on_exec_except(-1, {list});
                const int after_mark = lowest_free();
                ::fcntl(57, F_SETFD, 0);
                const bool own_left_out = std::find(fds.begin(), fds.end(), probe) == fds.end();
                const bool has_57 = std::find(fds.begin(), fds.end(), 57) != fds.end();
                const bool closed = after_read == probe && after_mark == probe;
                ok = ok && read && own_left_out && has_57 && closed;
                detail += fmt("%s: read=%d own fd %d left out=%d 57 listed=%d lowest free before/after "
                              "read/after mark %d/%d/%d; ", list, read ? 1 : 0, probe, own_left_out ? 1 : 0,
                              has_57 ? 1 : 0, probe, after_read, after_mark);
            }
            ::close(57);
            ::close(p[1]);
        }
#endif
        check("PI-47",
              "the open-descriptor list read from /dev/fd (and /proc/self/fd where it exists) names "
              "the open descriptors (fd 57) but not the directory's own, which is closed again: no "
              "descriptor is left open by reading the list or by the walk that marks from it",
              ok, detail);
    }

}

// ══════════════════════════════════════════════════════════════════════
// NextPi's sound into the Next's mixer (PiAudio → I2s), end to end
// ══════════════════════════════════════════════════════════════════════


static void test_nextpi_audio() {
    set_group("PI");

    // ── PI-48 — THE FEATURE: the Pi's sound reaches the Next's mixer. With the
    // default audio setting PiQemu asks QEMU for its wav back-end on a FIFO
    // (44.1 kHz s16 stereo) and reads it; the emulator latches it into I2s,
    // where NR 0xA2 gates it exactly as on the board (zxnext.vhd:2674-2675):
    // with 0x00 the output is silent, with 0xC0 (both channels enabled — what
    // .pisend sets, plus its other bits) the Pi's square wave is in the mix.
    // The channels carry different amplitudes so a swap shows, and the levels
    // are EXACT, so an error of one 10-bit step shows too: left ±16384 is
    // to_i2s 768/256, i.e. ±256 from the 0x200 rest, which the mixer outputs as
    // exactly +1024/-1024 (MX-06/07's x4); right ±8192 is 640/384, exactly
    // +512/-512. Each output sample holds one Pi frame for its whole interval,
    // so the extremes are those values; only the sample in which the gate
    // opens is a blend, and it lies between them.
    {
        FakeNextPi fake("audio");
        write_tone(fake.bin("tone.wav"), 11025, 16384, 50, 8192);   // 250 ms
        PiQemu::Spec spec;
        spec.dir         = fake.dir();
        spec.qemu_binary = fake.bin("qemu-system-arm");
        PiQemu qemu;
        std::string error;
        const bool started = fake.ok() && qemu.start(spec, error) && qemu.audio() != nullptr;
        // Up to 5 s: the stand-in is a shell started by a shell, which a busy
        // host can take well over a second to get going.
        for (int i = 0; i < 500 && started && qemu.audio()->available() < 11025; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        // Read the args only now: the stand-in writes them asynchronously, and
        // before it plays the tone, so audio having arrived means they are in.
        const std::string args = fake.args();
        const bool args_ok = args.find("wav,id=snd0,path=") != std::string::npos &&
                             args.find(",out.frequency=44100,out.channels=2,out.format=s16") != std::string::npos;
        std::pair<int, int> closed{-1, -1};
        MixerLevels open;
        if (started) {
            EmulatorConfig cfg = pi_qemu_config(qemu);
            cfg.pi_audio = qemu.audio();
            Emulator emu;
            emu.init(cfg);
            closed = mixer_swing(emu, 0x00, 3);      // gate shut: Pi frames consumed, silent
            open   = mixer_levels(emu, 0xC0, 5);     // gate open: the tone
        }
        check("PI-48",
              "NextPi's sound reaches the Next's mixer over I2S: QEMU writes it to a FIFO "
              "PiQemu reads, the emulator latches it per sample, and NR 0xA2 gates it "
              "(0x00 silent, 0xC0 the Pi's square wave, each channel on its own side at its "
              "exact level: left +-1024 and right +-512) (i2s.vhd:177-180, zxnext.vhd:2674-2675)",
              started && args_ok && closed.first <= 16 && closed.second <= 16 && open.n > 0 &&
                  open.lo_l == -1024 && open.hi_l == 1024 && open.lo_r == -512 && open.hi_r == 512,
              fmt("started=%d (%s) args=%d swing closed L=%d R=%d (want <=16) open n=%d L %d..%d "
                  "R %d..%d (want L -1024..1024, R -512..512)", started ? 1 : 0, error.c_str(),
                  args_ok ? 1 : 0, closed.first, closed.second, open.n, open.lo_l, open.hi_l,
                  open.lo_r, open.hi_r));
    }

    // ── PI-49 — neither a rewind replay nor an RZX playback consumes the Pi's
    // stream (it belongs to the live session); live again, the emulator draws
    // from it at exactly one frame per mixer output sample, the rate QEMU is
    // asked for (a backlog of 8000 is below the trim, so nothing else drops). A replay runs no audio path at all (run_frame does not advance
    // audio while replay_mode_ holds), so there is no output to inspect: the
    // row asserts exactly that, zero samples. An RZX playback does produce
    // output, and it must be silent: the I2S rest value 0x200 in BOTH channels
    // (i2s.vhd:177-180), which the mixer centres on to output exactly 0
    // (Mixer::MIX_REST_LEVEL), so every sample of each channel must be 0 — a
    // swing alone could not show it (a channel stuck at another value is flat
    // too). RZX playback is driven
    // through the player's own API, as esp_wiring_test does: a recording of a
    // few empty frames keeps is_playing() true without overriding any input.
    {
        FakeNextPi fake("audio-replay");
        write_tone(fake.bin("tone.wav"), 8000, 16384, 50, 16384);
        PiQemu::Spec spec;
        spec.dir         = fake.dir();
        spec.qemu_binary = fake.bin("qemu-system-arm");
        PiQemu qemu;
        std::string error;
        const bool started = fake.ok() && qemu.start(spec, error) && qemu.audio() != nullptr;
        for (int i = 0; i < 500 && started && qemu.audio()->available() < 8000; ++i)   // as PI-48
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        uint32_t before = 0, after_replay = 0, after_rzx = 0, after_live = 0;
        MixerLevels replay, rzx, live;
        // The reset value, with and without a Pi: 0x200 in both channels
        // (i2s_receive.vhd:129-130 resets to 0, i2s.vhd:177-180 inverts bit 12).
        bool rest_no_pi = false, rest_pi = false;
        if (started) {
            EmulatorConfig plain = pi_qemu_config(qemu);   // no pi_audio
            Emulator bare;
            bare.init(plain);
            rest_no_pi = bare.i2s().left() == 0x200 && bare.i2s().right() == 0x200;
        }
        if (started) {
            EmulatorConfig cfg = pi_qemu_config(qemu);
            cfg.pi_audio = qemu.audio();
            Emulator emu;
            emu.init(cfg);
            rest_pi = emu.i2s().left() == 0x200 && emu.i2s().right() == 0x200;
            before = qemu.audio()->available();
            emu.set_replay_mode(true);
            replay = mixer_levels(emu, 0xC0, 2);
            after_replay = qemu.audio()->available();
            emu.set_replay_mode(false);
            RzxRecording rec;
            rec.frames.resize(4);
            emu.rzx_player().start(std::move(rec));
            rzx = mixer_levels(emu, 0xC0, 2);
            after_rzx = qemu.audio()->available();
            emu.rzx_player().stop();
            live = mixer_levels(emu, 0xC0, 1);
            after_live = qemu.audio()->available();
        }
        const bool rzx_silent = rzx.n > 0 && rzx.lo_l == 0 && rzx.hi_l == 0 && rzx.lo_r == 0 &&
                                rzx.hi_r == 0;
        check("PI-49",
              "neither a rewind replay nor an RZX playback consumes the Pi's sound; a replay "
              "produces no audio at all, and an RZX playback leaves the I2S input silent (0x200 "
              "in both channels, so every output sample is 0); live again, the emulator draws "
              "exactly one Pi frame per mixer output sample; the I2S input resets to 0x200 with "
              "or without a Pi (i2s_receive.vhd:129-130, i2s.vhd:177-180)",
              started && rest_no_pi && rest_pi && before == 8000 && after_replay == before && after_rzx == before &&
                  replay.n == 0 && rzx_silent && live.n > 0 &&
                  before - after_live == static_cast<uint32_t>(live.n),
              fmt("started=%d (%s) available before=%u after replay=%u after rzx=%u after live=%u "
                  "replay samples=%d (want 0); rzx n=%d L %d..%d R %d..%d (want n>0, all 0); "
                  "live samples=%d consumed=%u (want equal); reset 0x200 without a Pi=%d, with=%d",
                  started ? 1 : 0, error.c_str(), before, after_replay, after_rzx, after_live,
                  replay.n, rzx.n, rzx.lo_l, rzx.hi_l, rzx.lo_r, rzx.hi_r, live.n,
                  before - after_live, rest_no_pi ? 1 : 0, rest_pi ? 1 : 0));
    }

    // ── PI-50 — the warm-start recording machine does not get the Pi's sound:
    // it would be a second consumer of one stream.
    {
        PiAudio audio;
        EmulatorConfig live;
        live.sd_card_image = "card.img";
        live.pi_audio      = &audio;
        const EmulatorConfig b = Emulator::warm_start_boot_config(live);
        check("PI-50",
              "the warm-start recording boot gets no NextPi audio reader (one consumer of the "
              "Pi's sound; jnext-only, no VHDL counterpart)",
              b.pi_audio == nullptr && b.sd_card_image == "card.img", "");
    }

    // ── PI-65 — tape mode follows NR 0xA2: the emulator, popping the Pi's
    // audio once per mixer sample, puts PiAudio in tape mode exactly while
    // NR 0xA2 sends it to EAR (I2S enabled and b0), and out again when not.
    // No stream is needed: the mode is set on every pop, data or not.
    {
        PiAudio audio;
        EmulatorConfig cfg;
        cfg.type                 = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        cfg.pi_audio             = &audio;
        Emulator emu;
        emu.init(cfg);
        const bool start_off = !audio.tape_mode();
        auto mode_after = [&](uint8_t a2) { mixer_levels(emu, a2, 1); return audio.tape_mode(); };
        const bool on_c1  = mode_after(0xC1);
        const bool off_01 = !mode_after(0x01);     // bit 0 without I2S enabled
        const bool on_41  = mode_after(0x41);
        const bool off_c0 = !mode_after(0xC0);     // enabled, bit 0 clear
        check("PI-65",
              "the emulator puts the Pi's audio in tape mode exactly while NR 0xA2 sends it to "
              "EAR (I2S enabled and bit 0 set: 0xC1, 0x41 on; 0x01, 0xC0 off), re-evaluated as "
              "it pops each mixer sample (zxnext.vhd:2677-2690; the buffering is jnext-only)",
              start_off && on_c1 && off_01 && on_41 && off_c0,
              fmt("start_off=%d on(0xC1)=%d off(0x01)=%d on(0x41)=%d off(0xC0)=%d", start_off ? 1 : 0,
                  on_c1 ? 1 : 0, off_01 ? 1 : 0, on_41 ? 1 : 0, off_c0 ? 1 : 0));
    }

    // ── PI-66 — the tape-mode underrun warning: one line per underrun while
    // NR 0xA2 sends the Pi's audio to EAR, none for an underrun outside it.
    // An underrun is the ring running dry after a refill; the emulator logs it
    // on the `audio` logger once (not on every silent pop that follows).
    {
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path dir = fs::temp_directory_path() / ("jnext-pi66-" + std::to_string(::getpid()));
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        const std::string fifo = (dir / "pi.fifo").string();
        PiAudio audio;
        std::string open_err;
        const bool opened = audio.open(fifo, open_err);
        const int w = opened ? ::open(fifo.c_str(), O_WRONLY) : -1;
        // Write `frames` stereo frames (a WAV header first the first time), wait until the reader has
        // them, then run 30 frames of the mixer (26460 pops: more than 11025 + the repeats) so the
        // ring plays out and runs dry.
        bool header_sent = false, wrote = true;
        auto drain = [&](Emulator& emu, uint8_t a2, int frames) {
            std::string b;
            if (!header_sent) {
                b.assign("RIFF\0\0\0\0WAVEfmt \x10\0\0\0\x01\0\x02\0\x44\xac\0\0\x10\xb1\x02\0\x04\0\x10\0data\0\0\0\0", 44);
                header_sent = true;
            }
            for (int i = 0; i < frames; ++i) { b.push_back(static_cast<char>(i)); b.push_back(static_cast<char>(i >> 8)); b.append(2, '\0'); }
            wrote = wrote && w >= 0 && ::write(w, b.data(), b.size()) == static_cast<ssize_t>(b.size());
            const uint32_t want = audio.available() + static_cast<uint32_t>(frames);
            for (int i = 0; i < 300 && audio.available() < want; ++i) ::usleep(10000);
            mixer_levels(emu, a2, 30);
        };
        auto count = [](const std::string& text) {
            int n = 0;
            for (std::size_t at = text.find("Pi audio stopped while sent to EAR"); at != std::string::npos;
                 at = text.find("Pi audio stopped while sent to EAR", at + 1))
                ++n;
            return n;
        };
        EmulatorConfig cfg;
        cfg.type                 = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        cfg.pi_audio             = &audio;
        Emulator emu;
        emu.init(cfg);
        int tape1 = -1, tape2 = -1, music = -1;
        uint64_t under_tape = 0, under_music = 0;
        {
            nxs::AudioLogCapture log;
            drain(emu, 0xC1, 11025);                // tape mode: play out, run dry
            tape1      = count(log.text());
            under_tape = audio.underruns();
            drain(emu, 0xC1, 11025);                // a second, separate underrun
            tape2 = count(log.text());
        }
        {
            nxs::AudioLogCapture log;
            const uint64_t before = audio.underruns();
            drain(emu, 0xC0, 4410);                 // music mode: 2205 prebuffer, run dry
            under_music = audio.underruns() - before;
            music       = count(log.text());
        }
        if (w >= 0) ::close(w);
        fs::remove_all(dir, ec);
        check("PI-66",
              "in tape mode (NR 0xA2 sends the Pi's audio to EAR) each Pi audio underrun logs "
              "exactly one warning, not one per silent pop after it; an underrun outside tape "
              "mode logs none (jnext-only warning; zxnext.vhd:2677-2690 for the EAR route)",
              opened && wrote && tape1 == 1 && under_tape == 1 && tape2 == 2 && under_music >= 1 && music == 0,
              fmt("opened=%d wrote=%d tape underruns=%llu warnings after the first=%d (want 1) after the second=%d "
                  "(want 2); music underruns=%llu warnings=%d (want 0)",
                  opened ? 1 : 0, wrote ? 1 : 0, static_cast<unsigned long long>(under_tape), tape1, tape2,
                  static_cast<unsigned long long>(under_music), music));
    }

    // ── PI-51 — the audio FIFO cannot be made: start() fails with PiAudio's
    // error rather than starting a QEMU whose sound goes nowhere. $TMPDIR is
    // nested so deep that the UART FIFO `uart.out` still fits in PATH_MAX but
    // `uart.audio`, two characters longer, does not (ENAMETOOLONG).
    {
        namespace fs = std::filesystem;
        FakeNextPi fake("audio-fifo");
        // Canonical: the kernel's limit applies after symlinks resolve, and
        // macOS's temporary directory sits behind one (/var -> /private/var).
        std::error_code ec;
        const fs::path deep_root = fs::canonical(fs::temp_directory_path(), ec) /
                                   ("jnext-pi51-" + std::to_string(::getpid()));
        // strlen(<tmp>/jnext-pi-XXXXXX/uart.out) == PATH_MAX - 1, the longest
        // path the kernel takes; ".audio" makes it PATH_MAX + 1.
        const std::size_t want = static_cast<std::size_t>(PATH_MAX) - 1 -
                                 std::strlen("/jnext-pi-XXXXXX/uart.out");
        std::string deep = deep_root.string();
        while (deep.size() + 1 < want) {               // each step adds "/" + a name
            const std::size_t rest = want - deep.size() - 1;
            // Names of at most 200 chars; never leave exactly 1 char to fill.
            const std::size_t take = rest <= 200 ? rest : (rest == 201 ? 199 : 200);
            deep += "/" + std::string(take, 'd');
        }
        fs::create_directories(deep, ec);
        const bool deep_ok = !ec && deep.size() == want;
        const char* old = std::getenv("TMPDIR");
        const std::string saved = old ? old : "";
        ::setenv("TMPDIR", deep.c_str(), 1);
        PiQemu::Spec spec;
        spec.dir         = fake.dir();
        spec.qemu_binary = fake.bin("qemu-system-arm");
        bool refused = false;
        std::string error;
        {
            PiQemu q;
            refused = !q.start(spec, error) && !q.running() && q.audio() == nullptr;
        }
        if (old) ::setenv("TMPDIR", saved.c_str(), 1); else ::unsetenv("TMPDIR");
        const bool spawned = fs::exists(fs::path(fake.dir()) / "bin" / "pid");
        fs::remove_all(deep_root, ec);
        check("PI-51",
              "when the Pi's audio FIFO cannot be created, starting NextPi fails with that error "
              "and starts no QEMU (jnext-only, no VHDL counterpart)",
              fake.ok() && deep_ok && refused && !spawned &&
                  error.find("uart.audio") != std::string::npos,
              fmt("deep=%d (%zu/%zu) refused=%d spawned=%d error='%s'", deep_ok ? 1 : 0, deep.size(),
                  want, refused ? 1 : 0, spawned ? 1 : 0, error.c_str()));
    }

    // ── PI-52 — the mixer's -audiodev value escapes the FIFO path: QEMU's
    // option syntax splits on ',' (a literal comma is written ',,'), and the
    // path comes from $TMPDIR, which may hold one. Pure.
    {
        const std::string arg = PiQemu::mixer_audiodev_arg("/t,mp/uart");
        const std::string want =
            "wav,id=snd0,path=/t,,mp/uart.audio,out.frequency=44100,out.channels=2,out.format=s16";
        check("PI-52",
              "the -audiodev value that sends the Pi's sound to the mixer escapes a comma in the "
              "FIFO path, and asks for 44.1 kHz s16 stereo (jnext-only, no VHDL counterpart)",
              arg == want, fmt("got '%s' want '%s'", arg.c_str(), want.c_str()));
    }

    // ── PI-54 — `host` reaches QEMU as the platform's default output, and the
    // empty setting still means the mixer. Pure: build_args only.
    {
        auto audiodev = [](const std::vector<std::string>& a) {
            for (std::size_t i = 0; i + 1 < a.size(); ++i)
                if (a[i] == "-audiodev") return a[i + 1];
            return std::string();
        };
        PiQemu::Spec spec;
        spec.dir   = "/n";
        spec.audio = "host";
        const std::string host = audiodev(PiQemu::build_args(spec, "/run/uart"));
        spec.audio.clear();
        const std::string mixer = audiodev(PiQemu::build_args(spec, "/run/uart"));
#ifdef __APPLE__
        const bool host_ok = host.rfind("coreaudio,id=snd0,", 0) == 0;
#else
        const bool host_ok = host == "pa,id=snd0";
#endif
        check("PI-54",
              "the Pi audio setting `host` gives QEMU the platform's default output (pa; "
              "coreaudio on macOS), and the empty setting the mixer's wav FIFO (jnext-only, no "
              "VHDL counterpart)",
              host_ok && mixer == PiQemu::mixer_audiodev_arg("/run/uart"),
              fmt("host='%s' empty='%s'", host.c_str(), mixer.c_str()));
    }

    // ── PI-53 — a non-default audio setting keeps the Pi's sound away from the
    // mixer: with Spec::audio = "none" QEMU gets that driver (not the wav
    // FIFO), PiQemu makes no PiAudio and creates no audio FIFO.
    {
        namespace fs = std::filesystem;
        FakeNextPi fake("audio-none");
        PiQemu::Spec spec;
        spec.dir         = fake.dir();
        spec.qemu_binary = fake.bin("qemu-system-arm");
        spec.audio       = "none";
        PiQemu qemu;
        std::string error;
        const bool started = fake.ok() && qemu.start(spec, error);
        const bool no_reader = qemu.audio() == nullptr;
        const bool recorded = started && fake.child_pid() > 0;   // args written before the pid
        const std::string args = fake.args();
        const bool driver = args.find("none,id=snd0") != std::string::npos &&
                            args.find("wav,id=snd0,path=") == std::string::npos;
        std::error_code ec;
        const bool no_fifo = started &&
            !fs::exists(fs::path(qemu.rx_path()).parent_path() / "uart.audio", ec);
        check("PI-53",
              "with the Pi's audio set to a QEMU driver (\"none\"), QEMU is given that driver, "
              "not the mixer's wav FIFO, and jnext makes no audio reader or FIFO (jnext-only, no "
              "VHDL counterpart)",
              started && no_reader && recorded && driver && no_fifo,
              fmt("started=%d (%s) reader=%s args recorded=%d driver=%d fifo=%s",
                  started ? 1 : 0, error.c_str(), no_reader ? "none" : "MADE", recorded ? 1 : 0,
                  driver ? 1 : 0, no_fifo ? "none" : "MADE"));
    }

    // ── PI-55 — the guest's view of the Pi's sample (NR 0x2C/0x2D/0x2E,
    // zxnext.vhd:6594-6603) is live in a live run and the rest value 0x200
    // whenever the run must be reproducible: a rewind replay, an RZX playback
    // or an RZX recording, none of which can reproduce a host-timed sample. A
    // restored snapshot also puts the latch back at rest. The tone is left
    // ±16384 (10-bit 768/256, NR byte 0xC0/0x40) and right ±8192 (640/384,
    // 0xA0/0x60); the rest value reads 0x80, and NR 0x2D's low bits 0.
    {
        namespace fs = std::filesystem;
        FakeNextPi fake("audio-nr2c");
        write_tone(fake.bin("tone.wav"), 8000, 16384, 50, 8192);
        PiQemu::Spec spec;
        spec.dir         = fake.dir();
        spec.qemu_binary = fake.bin("qemu-system-arm");
        PiQemu qemu;
        std::string error;
        const bool started = fake.ok() && qemu.start(spec, error) && qemu.audio() != nullptr;
        for (int i = 0; i < 500 && started && qemu.audio()->available() < 8000; ++i)   // as PI-48
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        struct Read { uint8_t l = 0, d = 0xFF, r = 0; };
        Read live, replay, rzx_play, rzx_rec;
        bool rest_after_load = false;
        const std::string rzx_path =
            (fs::temp_directory_path() / ("jnext-pi55-" + std::to_string(::getpid()) + ".rzx")).string();
        if (started) {
            EmulatorConfig cfg = pi_qemu_config(qemu);
            cfg.pi_audio = qemu.audio();
            Emulator emu;
            emu.init(cfg);
            auto read = [&] {
                Read v;
                v.l = emu.nextreg().read(0x2C);
                v.d = emu.nextreg().read(0x2D);
                v.r = emu.nextreg().read(0x2E);
                return v;
            };
            mixer_swing(emu, 0xC0, 1);          // live: a Pi frame is latched
            live = read();
            emu.set_replay_mode(true);
            replay = read();
            emu.set_replay_mode(false);
            RzxRecording rec;
            rec.frames.resize(4);
            emu.rzx_player().start(std::move(rec));
            rzx_play = read();
            emu.rzx_player().stop();
            // The recorder itself: Emulator::start_rzx_recording() refuses on
            // a Next (GH #274). A recording is NOT gated (R3-4): the recorder
            // stores every IN value, so the guest reads the live sample.
            if (emu.rzx_recorder().start(rzx_path)) {
                rzx_rec = read();
                emu.rzx_recorder().stop();
            }
            StateWriter measure;
            emu.save_state(measure);
            std::vector<uint8_t> snap(measure.position());
            StateWriter w(snap.data(), snap.size());
            emu.save_state(w);
            StateReader r(snap.data(), snap.size());
            emu.load_state(r);
            rest_after_load = emu.i2s().left() == 0x200 && emu.i2s().right() == 0x200;
        }
        std::error_code ec;
        fs::remove(rzx_path, ec);
        auto is_rest = [](const Read& v) { return v.l == 0x80 && v.d == 0x00 && v.r == 0x80; };
        const bool live_ok = (live.l == 0xC0 || live.l == 0x40) && (live.r == 0xA0 || live.r == 0x60);
        const bool rec_live = rzx_rec.l == live.l && rzx_rec.d == live.d && rzx_rec.r == live.r;
        check("PI-55",
              "the guest reads the Pi's live sample on NR 0x2C/0x2E in a live run and during an RZX "
              "recording (the recorder stores IN values), and the rest value 0x200 (0x80, NR 0x2D 0) "
              "in a rewind replay and an RZX playback; a restored snapshot puts the latch at rest "
              "(zxnext.vhd:6594-6603)",
              started && live_ok && is_rest(replay) && is_rest(rzx_play) && rec_live &&
                  rest_after_load,
              fmt("started=%d (%s) live 2C=%02X 2E=%02X; replay %02X/%02X/%02X; rzx play "
                  "%02X/%02X/%02X (want 80/00/80); rzx rec %02X/%02X/%02X (want the live ones); "
                  "rest after load=%d",
                  started ? 1 : 0, error.c_str(), live.l, live.r, replay.l, replay.d, replay.r,
                  rzx_play.l, rzx_play.d, rzx_play.r, rzx_rec.l, rzx_rec.d, rzx_rec.r,
                  rest_after_load ? 1 : 0));
    }

    // ── PI-56..59 — NR 0xA2 bit 0: the Pi's audio as the EAR input, read on
    // port 0xFE bit 6 (zxnext.vhd:2677-2690, :3459; zxnext_top_issue2.vhd:
    // 663-677). The stand-in plays a square wave with BOTH channels in phase at
    // ±24576 (10-bit 0x380 / 0x080: t = 11 / 00), flipping every 20 samples
    // (0.45 ms, well inside the ~1.17 ms relaxation), so the comparator
    // toggles with it.
    auto ear_bit = [](Emulator& emu) { return (emu.port().read(0xFFFE) >> 6) & 1; };
    auto start_pi = [](FakeNextPi& fake, PiQemu& qemu, int frames, int half, std::string& error) {
        write_tone(fake.bin("tone.wav"), frames, 24576, half, -24576);   // R in phase with L
        PiQemu::Spec spec;
        spec.dir         = fake.dir();
        spec.qemu_binary = fake.bin("qemu-system-arm");
        const bool started = fake.ok() && qemu.start(spec, error) && qemu.audio() != nullptr;
        for (int i = 0; i < 500 && started && qemu.audio()->available() < static_cast<uint32_t>(
                                                   std::min(frames, 40000)); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return started;
    };

    // Step instructions and read port 0xFE bit 6 every 100 of them, against
    // the comparator: the stand-in's whole tone is buffered at once, so the
    // first pop trims it to ~4410 frames (100 ms; MX-32) and the sampling
    // stays inside them. `invert`: the tape jack is high, so bit 6 = !ear.
    struct EarReads { int reads = 0, mismatches = 0, ones = 0, zeros = 0; };
    auto sample_ear = [&](Emulator& emu, int instructions, bool invert) {
        EarReads r;
        for (int i = 1; i <= instructions; ++i) {
            emu.execute_single_instruction();
            if (i % 100) continue;
            const int bit = ear_bit(emu);
            const int want = (emu.i2s().fe_ear() ? 1 : 0) ^ (invert ? 1 : 0);
            ++r.reads;
            if (bit != want) ++r.mismatches;
            (bit ? r.ones : r.zeros)++;
        }
        return r;
    };

    // PI-56 — the CPU reads the comparator: with NR 0xA2 = 0xC3 (stereo +
    // EAR; bit 1 is reserved and set), port 0xFE bit 6 equals pi_fe_ear at
    // every read and takes both values. With bit 0 cleared it reads 0, and
    // during a rewind replay it reads 0 even while the comparator is 1 (a
    // host-timed level, like the sample on NR 0x2C).
    {
        FakeNextPi fake("audio-ear");
        PiQemu qemu;
        std::string error;
        const bool started = start_pi(fake, qemu, 40000, 20, error);
        EarReads on;
        int off_ones = -1;
        bool replay_ok = false;
        if (started) {
            EmulatorConfig cfg = pi_qemu_config(qemu);
            cfg.pi_audio = qemu.audio();
            Emulator emu;
            emu.init(cfg);
            emu.nextreg().write(0xA2, 0xC3);
            on = sample_ear(emu, 20000, false);
            for (int i = 0; i < 20000 && !emu.i2s().fe_ear(); ++i) emu.execute_single_instruction();
            if (emu.i2s().fe_ear() && ear_bit(emu) == 1) {
                emu.set_replay_mode(true);
                replay_ok = ear_bit(emu) == 0;
                emu.set_replay_mode(false);
            }
            emu.nextreg().write(0xA2, 0xC2);                  // bit 0 clear
            off_ones = 0;
            for (int i = 1; i <= 5000; ++i) {
                emu.execute_single_instruction();
                if (i % 100 == 0) off_ones += ear_bit(emu);
            }
        }
        check("PI-56",
              "with NR 0xA2 bit 0 set, port 0xFE bit 6 reads the Pi's EAR comparator, toggling "
              "with a Pi square wave; with bit 0 clear, and during a rewind replay, it reads 0 "
              "(zxnext.vhd:2677-2690, :3459)",
              started && on.reads == 200 && on.mismatches == 0 && on.ones > 0 && on.zeros > 0 &&
                  off_ones == 0 && replay_ok,
              fmt("started=%d (%s) reads=%d mismatches=%d ones=%d zeros=%d bit0-clear ones=%d "
                  "replay=%d", started ? 1 : 0, error.c_str(), on.reads, on.mismatches, on.ones,
                  on.zeros, off_ones, replay_ok ? 1 : 0));
    }

    // PI-57 — XOR with a playing tape: a WAV tape holding a steady high level
    // is the EAR jack, and bit 6 is jack XOR pi_fe_ear, i.e. the inverse of
    // the comparator at every read (zxnext_top_issue2.vhd:673).
    {
        namespace fs = std::filesystem;
        FakeNextPi fake("audio-ear-tape");
        PiQemu qemu;
        std::string error;
        const bool started = start_pi(fake, qemu, 40000, 20, error);
        const std::string wav = (fs::path(fake.dir()) / "high.wav").string();
        {
            std::ofstream f(wav, std::ios::binary);
            auto u32 = [&](uint32_t v) { for (int i = 0; i < 4; ++i) f.put(static_cast<char>(v >> (8 * i))); };
            auto u16 = [&](uint16_t v) { f.put(static_cast<char>(v)); f.put(static_cast<char>(v >> 8)); };
            const uint32_t n = 44100 * 3;                     // 3 s of 8-bit mono, all high
            f.write("RIFF", 4); u32(36 + n); f.write("WAVEfmt ", 8); u32(16); u16(1); u16(1);
            u32(44100); u32(44100); u16(1); u16(8); f.write("data", 4); u32(n);
            for (uint32_t i = 0; i < n; ++i) f.put(static_cast<char>(0xF0));
        }
        EarReads r;
        bool loaded = false;
        if (started) {
            EmulatorConfig cfg = pi_qemu_config(qemu);
            cfg.pi_audio = qemu.audio();
            Emulator emu;
            emu.init(cfg);
            loaded = emu.load_wav(wav) && emu.wav_tape().is_playing();
            emu.nextreg().write(0xA2, 0xC3);
            if (loaded) r = sample_ear(emu, 20000, true);
        }
        check("PI-57",
              "with NR 0xA2 bit 0 set and a tape playing a steady high level, port 0xFE bit 6 is "
              "the tape XOR the Pi's EAR comparator (zxnext_top_issue2.vhd:673)",
              started && loaded && r.reads == 200 && r.mismatches == 0 && r.ones > 0 && r.zeros > 0,
              fmt("started=%d (%s) tape=%d reads=%d mismatches=%d ones=%d zeros=%d", started ? 1 : 0,
                  error.c_str(), loaded ? 1 : 0, r.reads, r.mismatches, r.ones, r.zeros));
    }

    // PI-58 — the relaxation: the stand-in plays a steady high level, so the
    // comparator rises once and holds. Stepping instructions from the edge,
    // bit 6 reads 1 at once and 30000 master cycles later, and has relaxed to
    // the issue-2 level (0, issue-2 off) 34000 cycles after it: ear_relax
    // holds a level for 64 ticks of the 512-cycle membrane enable (32768).
    {
        FakeNextPi fake("audio-ear-relax");
        PiQemu qemu;
        std::string error;
        const bool started = start_pi(fake, qemu, 40000, 1 << 30, error);   // never flips
        bool saw_edge = false;
        int at_edge = -1, at_30000 = -1, at_34000 = -1;
        if (started) {
            EmulatorConfig cfg = pi_qemu_config(qemu);
            cfg.pi_audio = qemu.audio();
            Emulator emu;
            emu.init(cfg);
            emu.nextreg().write(0xA2, 0xC3);
            for (int i = 0; i < 2000000 && !emu.i2s().fe_ear(); ++i) emu.execute_single_instruction();
            saw_edge = emu.i2s().fe_ear();
            if (saw_edge) {
                const uint64_t t0 = emu.clock().get();
                at_edge = ear_bit(emu);
                while (emu.clock().get() < t0 + 30000) emu.execute_single_instruction();
                at_30000 = ear_bit(emu);
                while (emu.clock().get() < t0 + 34000) emu.execute_single_instruction();
                at_34000 = ear_bit(emu);
            }
        }
        check("PI-58",
              "a steady Pi EAR level reads 1 on port 0xFE bit 6 from its edge, still 1 30000 "
              "master cycles later, and relaxed to the issue-2 level (0) 34000 cycles after it "
              "(ear_relax, zxnext_top_issue2.vhd:663-677: 64 x 512 cycles)",
              started && saw_edge && at_edge == 1 && at_30000 == 1 && at_34000 == 0,
              fmt("started=%d (%s) edge=%d bit6 at edge=%d +30000=%d +34000=%d", started ? 1 : 0,
                  error.c_str(), saw_edge ? 1 : 0, at_edge, at_30000, at_34000));
    }

    // PI-59 — --silent: no mixing, but the Pi's samples are still latched,
    // so the EAR path works as in PI-56 (--silent leaves EAR input working).
    {
        FakeNextPi fake("audio-ear-silent");
        PiQemu qemu;
        std::string error;
        const bool started = start_pi(fake, qemu, 40000, 20, error);
        EarReads r;
        if (started) {
            EmulatorConfig cfg = pi_qemu_config(qemu);
            cfg.pi_audio = qemu.audio();
            cfg.silent   = true;
            Emulator emu;
            emu.init(cfg);
            emu.nextreg().write(0xA2, 0xC3);
            r = sample_ear(emu, 20000, false);
        }
        check("PI-59",
              "with --silent the Pi's samples are still latched and NR 0xA2 bit 0's EAR path "
              "still toggles port 0xFE bit 6 (jnext-only: --silent has no VHDL counterpart)",
              started && r.reads == 200 && r.mismatches == 0 && r.ones > 0 && r.zeros > 0,
              fmt("started=%d (%s) reads=%d mismatches=%d ones=%d zeros=%d", started ? 1 : 0,
                  error.c_str(), r.reads, r.mismatches, r.ones, r.zeros));
    }

    // PI-60 — the relaxed level is the ISSUE-2 MIC level (R3-1): ear_relax
    // relaxes to zxn_issue2_fe_mic = port_fe_mic AND nr_08_keyboard_issue2
    // (i_relax_0/1, zxnext_top_issue2.vhd:675-676), not to a constant 0. With
    // issue-2 keyboard mode and MIC set, a Pi level that falls and then holds
    // reads 0 (the Pi's level) 30000 master cycles after the fall and 1 (the MIC
    // level) 34000 after. The two are re-asserted before every read: the ROM
    // running between the steps may write either.
    {
        FakeNextPi fake("audio-ear-relax-mic");
        PiQemu qemu;
        std::string error;
        const bool started = start_pi(fake, qemu, 40000, 1500, error);   // flips every 1500 frames
        bool saw_fall = false;
        int at_fall = -1, at_30000 = -1, at_34000 = -1;
        if (started) {
            EmulatorConfig cfg = pi_qemu_config(qemu);
            cfg.pi_audio = qemu.audio();
            Emulator emu;
            emu.init(cfg);
            emu.nextreg().write(0xA2, 0xC3);
            auto read_issue2_mic = [&] {
                emu.nextreg().write(0x08, 0x01);       // keyboard issue 2
                emu.port().out(0x00FE, 0x08);          // MIC set
                return ear_bit(emu);
            };
            for (int i = 0; i < 2000000 && !emu.i2s().fe_ear(); ++i) emu.execute_single_instruction();
            for (int i = 0; i < 2000000 && emu.i2s().fe_ear(); ++i) emu.execute_single_instruction();
            saw_fall = !emu.i2s().fe_ear();
            if (saw_fall) {
                const uint64_t t0 = emu.clock().get();
                at_fall = read_issue2_mic();
                while (emu.clock().get() < t0 + 30000) emu.execute_single_instruction();
                at_30000 = read_issue2_mic();
                while (emu.clock().get() < t0 + 34000) emu.execute_single_instruction();
                at_34000 = read_issue2_mic();
            }
        }
        check("PI-60",
              "with issue-2 keyboard mode and MIC set, a Pi EAR level that fell reads 0 on port "
              "0xFE bit 6 at its edge and 30000 master cycles later, and has relaxed to the MIC "
              "level (1) 34000 cycles after it (ear_relax i_relax_0/1 = zxn_issue2_fe_mic, "
              "zxnext_top_issue2.vhd:675-676)",
              started && saw_fall && at_fall == 0 && at_30000 == 0 && at_34000 == 1,
              fmt("started=%d (%s) fall=%d bit6 at edge=%d +30000=%d +34000=%d", started ? 1 : 0,
                  error.c_str(), saw_fall ? 1 : 0, at_fall, at_30000, at_34000));
    }

    // PI-61 — setting NR 0xA2 bit 0 is itself an edge (R3-1). With bit 0 clear
    // the comparator is held at 0 whatever the Pi sends (zxnext.vhd:2677-2690);
    // a sample already at t = 11 therefore raises pi_fe_ear AT the NR 0xA2
    // write, and ear_relax passes that edge through: bit 6 reads 1 at once and
    // still 30000 master cycles later, instead of the relaxed level.
    {
        FakeNextPi fake("audio-ear-write-edge");
        PiQemu qemu;
        std::string error;
        const bool started = start_pi(fake, qemu, 40000, 1 << 30, error);   // steady high
        bool latched = false, was_clear = false;
        int at_write = -1, at_30000 = -1, at_34000 = -1;
        if (started) {
            EmulatorConfig cfg = pi_qemu_config(qemu);
            cfg.pi_audio = qemu.audio();
            Emulator emu;
            emu.init(cfg);
            emu.nextreg().write(0xA2, 0xC2);                  // stereo, bit 0 clear
            for (int i = 0; i < 2000000 && (emu.i2s().left() >> 8) != 3; ++i)
                emu.execute_single_instruction();
            latched = (emu.i2s().left() >> 8) == 3;           // t = 11 is in the latch
            was_clear = !emu.i2s().fe_ear();
            // Let any earlier stamp age past the hold, so only the write can make an edge.
            const uint64_t t_age = emu.clock().get() + 40000;
            while (emu.clock().get() < t_age) emu.execute_single_instruction();
            emu.nextreg().write(0xA2, 0xC3);
            const uint64_t t0 = emu.clock().get();
            at_write = ear_bit(emu);
            while (emu.clock().get() < t0 + 30000) emu.execute_single_instruction();
            at_30000 = ear_bit(emu);
            while (emu.clock().get() < t0 + 34000) emu.execute_single_instruction();
            at_34000 = ear_bit(emu);
        }
        check("PI-61",
              "setting NR 0xA2 bit 0 while the Pi's sample is already at t = 11 raises the EAR "
              "comparator at the write: port 0xFE bit 6 reads 1 at once and 30000 master cycles "
              "later, and has relaxed 34000 after it (zxnext.vhd:2677-2690, "
              "zxnext_top_issue2.vhd:663-677)",
              started && latched && was_clear && at_write == 1 && at_30000 == 1 && at_34000 == 0,
              fmt("started=%d (%s) latched=%d clear-before=%d bit6 at write=%d +30000=%d +34000=%d",
                  started ? 1 : 0, error.c_str(), latched ? 1 : 0, was_clear ? 1 : 0, at_write,
                  at_30000, at_34000));
    }

    // PI-62 — a snapshot restore starts the comparator from rest (R3-1): pi_fe_ear
    // is not in the stream, and the restored latch is 0x200 (t = 10), which
    // holds a comparator that was 1. Save while it is 1 (and its edge fresh),
    // load: it is 0, and with issue-2 MIC set bit 6 reads the relaxed MIC level
    // at once, not a hold from before the restore.
    {
        FakeNextPi fake("audio-ear-restore");
        PiQemu qemu;
        std::string error;
        const bool started = start_pi(fake, qemu, 40000, 1 << 30, error);   // steady high
        bool was_one = false, ear_after = true;
        int bit6_after = -1;
        if (started) {
            EmulatorConfig cfg = pi_qemu_config(qemu);
            cfg.pi_audio = qemu.audio();
            Emulator emu;
            emu.init(cfg);
            emu.run_frame();                                  // the clock past one hold (32768)
            emu.nextreg().write(0xA2, 0xC3);
            for (int i = 0; i < 2000000 && !emu.i2s().fe_ear(); ++i) emu.execute_single_instruction();
            was_one = emu.i2s().fe_ear();
            StateWriter measure;
            emu.save_state(measure);
            std::vector<uint8_t> snap(measure.position());
            StateWriter w(snap.data(), snap.size());
            emu.save_state(w);
            StateReader r(snap.data(), snap.size());
            emu.load_state(r);
            ear_after = emu.i2s().fe_ear();
            emu.nextreg().write(0x08, 0x01);                  // issue-2 keyboard (the load restored its own)
            emu.port().out(0x00FE, 0x08);                     // MIC set
            bit6_after = ear_bit(emu);
        }
        check("PI-62",
              "restoring a snapshot taken while the Pi's EAR comparator was 1 leaves it 0 (it is "
              "not in the stream), and port 0xFE bit 6 then reads the relaxed issue-2 MIC level "
              "at once (zxnext.vhd:2677-2690; jnext-only: snapshots have no VHDL counterpart)",
              started && was_one && !ear_after && bit6_after == 1,
              fmt("started=%d (%s) was_one=%d fe_ear after load=%d bit6 after load=%d (want 0, 1)",
                  started ? 1 : 0, error.c_str(), was_one ? 1 : 0, ear_after ? 1 : 0, bit6_after));
    }

    // PI-63 — --silent keeps the replay rule (R3-1): the silent path that
    // latches the Pi's samples for the EAR input must not run in a rewind
    // replay, or it would pop the live ring and steal frames from the resumed
    // timeline (PI-49's rule, on the branch PI-49 does not reach). A live
    // --silent run does consume it, so the row can fail.
    {
        FakeNextPi fake("audio-silent-replay");
        write_tone(fake.bin("tone.wav"), 8000, 16384, 50, 16384);
        PiQemu::Spec spec;
        spec.dir         = fake.dir();
        spec.qemu_binary = fake.bin("qemu-system-arm");
        PiQemu qemu;
        std::string error;
        const bool started = fake.ok() && qemu.start(spec, error) && qemu.audio() != nullptr;
        for (int i = 0; i < 500 && started && qemu.audio()->available() < 8000; ++i)   // as PI-48
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        uint32_t before = 0, after_replay = 0, after_live = 0;
        if (started) {
            EmulatorConfig cfg = pi_qemu_config(qemu);
            cfg.pi_audio = qemu.audio();
            cfg.silent   = true;
            Emulator emu;
            emu.init(cfg);
            before = qemu.audio()->available();
            emu.set_replay_mode(true);
            for (int f = 0; f < 2; ++f) emu.run_frame();
            after_replay = qemu.audio()->available();
            emu.set_replay_mode(false);
            emu.run_frame();
            after_live = qemu.audio()->available();
        }
        check("PI-63",
              "under --silent a rewind replay does not consume the Pi's sound, and a live run "
              "does (jnext-only: --silent and the rewind replay have no VHDL counterpart)",
              started && before == 8000 && after_replay == before && after_live < before,
              fmt("started=%d (%s) available before=%u after replay=%u after live=%u (want "
                  "equal, then fewer)", started ? 1 : 0, error.c_str(), before, after_replay,
                  after_live));
    }

    // PI-64 — the MIC jack carries the Pi's EAR comparator (R3-2): the tape-out
    // level is i_AUDIO_EAR xor ..., and i_AUDIO_EAR includes pi_fe_ear
    // (zxnext.vhd:6503, :1638; zxnext_top_issue2.vhd:673), so a tape save made
    // while NR 0xA2 bit 0 sends a Pi square wave to the EAR input records every
    // comparator edge. The stand-in flips every 20 frames (2205 edges/s) and the
    // run draws 5 frames' worth of audio (~0.1 s, ~220 edges); nothing but the
    // comparator moves the MIC level here, so without the Pi term the recording
    // holds none.
    {
        namespace fs = std::filesystem;
        FakeNextPi fake("audio-ear-tapesave");
        PiQemu qemu;
        std::string error;
        const bool started = start_pi(fake, qemu, 40000, 20, error);
        const std::string tzx = (fs::path(fake.dir()) / "pi-ear.tzx").string();
        uint64_t edges = 0;
        bool armed = false;
        if (started) {
            EmulatorConfig cfg = pi_qemu_config(qemu);
            cfg.pi_audio = qemu.audio();
            Emulator emu;
            emu.init(cfg);
            armed = emu.start_tape_save(tzx);
            emu.nextreg().write(0xA2, 0xC3);
            for (int f = 0; f < 5; ++f) {
                emu.run_frame();
                emu.nextreg().write(0xA2, 0xC3);          // the ROM owns the register too
            }
            edges = emu.tape_recorder().edges_recorded();
            emu.stop_tape_save();
        }
        check("PI-64",
              "a tape save made while NR 0xA2 bit 0 sends a Pi square wave to the EAR input "
              "records the comparator's edges: the MIC jack carries i_AUDIO_EAR, which includes "
              "pi_fe_ear (zxnext.vhd:6503, zxnext_top_issue2.vhd:673)",
              started && armed && edges >= 150 && edges <= 300,
              fmt("started=%d (%s) armed=%d edges=%llu (want 150..300)",
                  started ? 1 : 0, error.c_str(), armed ? 1 : 0,
                  static_cast<unsigned long long>(edges)));
    }
}

int main() {
    std::printf("UART integration: POSIX-only rows\n");
    std::printf("===============================================\n\n");

    test_joy_uart_cable_posix();
    std::printf("  Group: JOY — done\n");

    test_pi_uart_link();
    test_pi_line_settings();
    test_pi_follows_pl011();
    test_pi_qemu();
    test_nextpi_review_rows();
    test_nextpi_review2_rows();
    test_nextpi_audio();
    std::printf("  Group: PI — done\n");

    std::printf("\n===============================================\n");
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4zu\n",
                g_total + (int)g_skipped.size(), g_pass, g_fail, g_skipped.size());
    return g_fail > 0 ? 1 : 0;
}
