#pragma once

// ---------------------------------------------------------------------------
// FakeDezogif: a scripted dezogif_ng stub over a real jnext machine (GH #522, epic #486).
//
// It is the test peer of the DzrpTarget's dezogif_ng profile. It is NOT an emulation of the stub's Z80
// code: it models, one fact at a time, what `~/src/spectrum/dezogif_ng` @ eb58524 does on the wire and to
// the program's memory, and runs the DEBUGGEE for real with `Emulator::debugger_step()`. The facts, with
// their source lines, are in the plan (GH #522 section 0.1); the ones that matter here:
//
//   * ids 1-23, 40 and 41 are dispatched; any other id gets no reply and resets the session (`resets`);
//   * 40 answers breakpoint id 0 (refused), 41 acknowledges;
//   * CMD 13 answers the byte read BEFORE patching; bank+1 = 0 is a 64K address, otherwise a RAM page and
//     `addr & 0x1FFF`; a 64K address in 0x0000-0x0007 / 0x0066-0x0073 is not patched (the byte is returned);
//   * CMD 14 writes UNCONDITIONALLY (the spec says "only if 0xC7"; the stub does not check);
//   * a 0xC7 about to execute traps: reason 0 if it matches a stub temporary record else 2, the link is
//     drained, NTF_PAUSE carries bank+1 read from the live MMU (slot 7 is the stub's 0x5E: 0x5F), and the
//     stub clears its two temporaries; the manual break (`press_nmi`) drains and does NOT clear them;
//   * with `async_break` on, any byte received while the program runs stops it first (NTF reason 1,
//     address 0) and is then handled; a CMD_PAUSE that caused it is answered AFTER the NTF in the 00.26 order
//     (the default) and BEFORE it with `pause_reply_first` (build 00.27, dezogif_ng #48); off: the byte is
//     not read at all;
//   * CMD 3 reports slots 0-6 live, slot 7 from the debuggee, IM as the last CMD 4 wrote it, never what
//     the program set; CMD 11 of NR 0x57 answers 0x5E; 18/19 answer zeros.
//
// Everything is in memory (no socket) and every loop is bounded by `steps` instructions per service().
// ---------------------------------------------------------------------------

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "core/emulator.h"
#include "debug/debugger.h"
#include "remote/dzrp/dzrp_frame.h"
#include "remote/fake_transport.h"

namespace jnext {
namespace remote {
namespace test {

class FakeDezogif {
public:
    using Bytes = std::vector<std::uint8_t>;

    /// A 128K-style machine with `code` at 0x8000 and recognisable bytes elsewhere.
    explicit FakeDezogif(const Bytes& code = {});
    ~FakeDezogif();

    /// Accept, read and answer commands; run the program when it runs. Also the client's wait hook.
    void service();
    /// The user presses the Next's NMI button: drain, NTF_PAUSE reason 1 (address 0), temporaries stay.
    void press_nmi();

    // ---- the program ----
    Emulator&                   emu() { return emu_; }
    jnext::dbg::Debugger&       dbg() { return *dbg_; }
    std::uint8_t                peek(std::uint16_t addr);
    std::uint8_t                peek_page(std::uint8_t page, std::uint16_t off);
    void                        poke(std::uint16_t addr, std::uint8_t v);
    void                        poke_page(std::uint8_t page, std::uint16_t off, std::uint8_t v);
    void                        set_pc(std::uint16_t pc);
    /// Power-on slots changed to values CMD_INIT must put back (RTG-DZG-04).
    void                        scramble_slots();
    /// Every 0xC7 byte in the debuggee's RAM pages 0..223 (a test's own writes included).
    int                         count_c7() const;

    // ---- knobs ----
    bool          running = false;
    bool          async_break = true;   ///< the stub's PC-poll break works
    bool          pause_reply_first = false;   ///< 00.27 (#48): the waking command is answered BEFORE the poll break's NTF_PAUSE; false = 00.26, NTF first
    bool          reset_next = false;   ///< the next command is treated as one outside the dispatch table: no reply, a session reset
    /// The reply to CMD_CLOSE leaves at the stub's NEXT turn (service()), on the connection current THEN: the stub
    /// latches the module link id at message start (transport_esp.asm esp_latch_tx), does not forget the id on
    /// `<id>,CLOSED` (:2590-2597) and the module reuses a freed id (:2599-2603; esp_at.cpp accept_connections).
    /// So if the client has gone and another connection waits, that one is accepted and gets the reply.
    bool          late_close_reply = false;
    bool          run_first = false;    ///< run the program before reading commands in service()
    int           steps = 400;          ///< instructions executed per service() while running
    /// An NTF_PAUSE leaves this many service() calls after its trap (the WiFi link's latency: about 60-90 ms after the
    /// CMD_CONTINUE on a KS2 and on the emulated stub). The trap's drain and the temporaries' clear still happen at the trap.
    int           ntf_delay = 0;
    int           force_reason = -1;    ///< >= 0: the reason byte of the next RST 0 trap
    std::uint8_t  im_byte = 0;          ///< what CMD 3 reports as IM
    bool          short_set_breakpoints = false;   ///< a CMD 13 reply one byte short
    std::uint8_t  first_orig_override = 0;         ///< nonzero: the first CMD 13 reply byte (a stale 0xC7)

    // ---- program upload (GH #523): CMD 5 and CMD 23, from commands.asm cmd_write_bank / cmd_interrupt_on_off ----
    std::uint8_t     interrupt_state = 0x04;   ///< backup.interrupt_state: bit 2 = the resume enables interrupts
    int              cmd5_fail_at = 0;         ///< >= 1: the Nth CMD 5 answers error 1 and cmd5_error_text (the stub never does; a client path)
    std::string      cmd5_error_text = "no room";
    int              cmd5_reply_mode = 0;      ///< 0: [0, 0]; 1: an empty reply; 2: [1, 'a', 'b'] with no terminator; 3: [1, 'a', 'b', 0, 'x', 'y']
    std::vector<int> cmd5_pages;               ///< the page of every CMD 5 that was served

    // ---- known-answer knobs of the KS2 validation probe (GH #525), all off by default ----
    bool             serve_ports = false;      ///< CMD 20 / 21 are served from the machine (commands.asm cmd_read_port / cmd_write_port); off: 20 answers 0xFF, 21 an empty reply
    bool             nr0_counts = false;       ///< every CMD 11 of NR 0x00 answers a different byte (a counter): two reads of NR 0x00 disagree
    int              nr0_reads = 0;
    int              corrupt_page = -1;        ///< >= 0: after a CMD 5 of this 8K page is served, the byte at offset 0x10 of it is inverted

    // ---- what the peer saw ----
    std::vector<int>                  ids;            ///< every command id received, in order
    std::vector<jnext::remote::dzrp::Command> cmds;
    std::vector<bool>                 while_running;  ///< `running` when that command arrived
    std::string                       sent;           ///< what it sent, in order: 'R' a reply, 'N' a notification
    int                               resets = 0;     ///< commands outside the dispatch table
    std::vector<int>                  dropped_ids;    ///< ids received while running with the break off (never read)
    int                               count(int id) const;
    FakeListener                      lsn;

    struct Temp { bool on = false; std::uint16_t addr = 0; std::uint8_t orig = 0; };
    Temp temps[2];
    Bytes         held_ntf_;                  ///< ntf_delay: the NTF_PAUSE not sent yet
    int           held_left_ = 0;
    bool          close_reply_due_ = false;   ///< late_close_reply: CMD_CLOSE read, reply not yet sent
    std::uint8_t  close_reply_seq_ = 0;

private:
    void handle(const jnext::remote::dzrp::Command& c);
    void handle_cmd(const jnext::remote::dzrp::Command& c);
    void reply(std::uint8_t seq, const Bytes& payload = {});
    void notify(const Bytes& payload);
    void ntf_pause(std::uint8_t reason, std::uint16_t addr);
    std::uint8_t live_bank1(std::uint16_t addr);
    void drain();
    void run_some();
    void clear_temps();
    void write_long(std::uint16_t addr, std::uint8_t bank1, std::uint8_t v, std::uint8_t* old);
    void fatal_reset();

    Emulator                              emu_;
    std::unique_ptr<jnext::dbg::Debugger> dbg_;
    jnext::dbg::ClientId                  cid_ = 0;
    std::unique_ptr<::esp::EspTransport> t_;
    jnext::remote::dzrp::FrameParser      fp_;
    jnext::remote::dzrp::FrameParser      dfp_;   ///< parses what a running stub with its break off never reads
};

}  // namespace test
}  // namespace remote
}  // namespace jnext
