// SPDX-License-Identifier: GPL-3.0-or-later
// Controller: the uPD765A / uPD765B floppy disk controller, seen from its pins.
//
// How to use it:
//  - Time is a Clock (types.h), absolute and chosen by you. Every call that can
//    change or observe the chip takes `now`; the work up to and including
//    `now` is done first. A `now` smaller than an earlier one counts as the
//    earlier one. kNever is not a time: a call with it lets no time pass, so
//    run_until(next_event()) is safe when nothing is pending. A `now` above
//    kTimeLimit counts as kTimeLimit, and nothing is due later than that.
//  - Talk to it as to the chip: poll read_status() and, when RQM (bit 7) is
//    set, move one byte with write_data() (DIO, bit 6, clear) or read_data()
//    (DIO set). A command is its bytes, then an execution phase, then result
//    bytes that must all be read before the next command.
//  - The status bits keep the chip's timing: poll it, do not count on a bit
//    before RQM. EXM appears when the head is loaded, not with the command
//    (README, Timing).
//  - Unlike a real +3, FM disks can be read. Two other points where
//    measurements and this model differ (head load time, EXM in DMA mode) are
//    in README, Limits.
//  - Before you change anything behind the DriveBus (motor, disk in or out),
//    call run_until(now), so that the chip has seen the past as it was.
//  - Nothing runs by itself: the chip advances only inside these calls. If you
//    drive interrupts or DMA from interrupt() / dma_request(), call
//    run_until(next_event()) when that instant comes.
//
// Invalid bytes, reads and writes at the wrong time and any order of calls are
// accepted: the chip answers in some defined way, and every call returns. In a
// result phase nothing more happens until you read the result bytes.
// Not thread-safe: one object belongs to one thread. No global state.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "upd765/bus.h"
#include "upd765/types.h"

namespace upd765 {

// VERSION answers 80h on a uPD765A and 90h on a uPD765B.
enum class Chip : std::uint8_t { UPD765A, UPD765B };

class Controller {
public:
    // The bus is not owned and must outlive the controller. The chip starts in
    // the state of a RESET at time 0, with the SPECIFY values all zero.
    explicit Controller(DriveBus& bus, Chip chip = Chip::UPD765A);

    // --- Pins the host drives ---
    void reset(Clock now);                          // RESET high then low
    void run_until(Clock now);                      // let time pass
    std::uint8_t read_status(Clock now);            // RD with A0 = 0: main status register
    std::uint8_t read_data(Clock now);              // RD with A0 = 1: data register
    void write_data(std::uint8_t value, Clock now); // WR with A0 = 1
    void terminal_count(Clock now);                 // TC pulse
    std::uint8_t dma_read(Clock now);               // DACK + RD
    void dma_write(std::uint8_t value, Clock now);  // DACK + WR

    // --- Pins the host watches ---
    // INT is a level. A seek that ends during a data command shares one rise
    // with that command's result: a host that reacts to edges must look at the
    // level again after it has served one cause.
    bool interrupt() const;    // INT
    bool dma_request() const;  // DRQ
    // The earliest instant at which a pin may change without a call from you;
    // kNever if none.
    Clock next_event() const;

    // --- For a debugger or an activity indicator; no side effects ---
    struct View {
        std::uint8_t msr, command, st0, st1, st2, unit, head;
        std::array<std::uint8_t, 4> pcn;  // present cylinder number of each unit
        enum class Phase : std::uint8_t { Idle, Command, Execution, Result } phase;
    };
    View view() const;

    // --- State ---
    // A fixed-size, portable image of the whole chip. The disks and the drives
    // are not part of it.
    static constexpr std::size_t kStateSize = 256;
    void save(std::uint8_t (&out)[kStateSize]) const;
    // False, and nothing changes, if `data` is not a valid saved state.
    bool load(const std::uint8_t* data, std::size_t size);
    // You restarted your clock: what was `old_now`, your present, is now
    // `new_now`. Rebase the drives too (Drive::rebase), in any order.
    void rebase(Clock old_now, Clock new_now);

private:
    using Phase = View::Phase;

    // One drive's seek or recalibrate, and its pending interrupt cause.
    struct Seek {
        Clock at = kNever;  // next step slot, or the end
        std::uint8_t stage = 0;
        std::uint8_t recalibrate = 0;
        std::uint8_t ncn = 0;
        std::uint8_t head = 0;
        std::uint8_t count = 0;  // pulses sent
        std::uint8_t pcn = 0;
        std::uint8_t cause = 0;  // 1: cause_st0 / cause_pcn wait for SENSE INTERRUPT
        std::uint8_t cause_st0 = 0;
        std::uint8_t cause_pcn = 0;
    };

    // Everything that is saved. Times are absolute.
    struct State {
        Clock now = 0;
        Clock rqm_at = 0;          // RQM is low before this instant
        Clock exec_at = kNever;    // next step of the execution phase
        Clock deadline = kNever;   // the offered (or first wanted) byte times out here
        Clock unload_at = kNever;  // the head unloads here
        Clock poll_at = 0;         // next drive poll
        Clock search_end = 0;      // index hole that ends the search / the format
        Clock position = 0;        // where the next cell of the track starts
        std::uint32_t cell_length = 128;
        std::uint32_t index = 0;   // byte number within the current field or format
        std::uint16_t crc = 0;
        std::uint16_t sectors = 0;       // format: sectors to lay down
        std::uint16_t sector_count = 0;  // sectors done by this command
        std::uint8_t phase = 0;
        std::uint8_t step = 0;
        std::array<std::uint8_t, 9> command{};
        std::uint8_t command_have = 0;
        std::uint8_t command_need = 0;
        std::array<std::uint8_t, 7> result{};
        std::uint8_t result_length = 0;
        std::uint8_t result_pos = 0;
        std::uint8_t data_register = 0;
        std::uint8_t irq = 0;
        std::uint8_t step_rate = 0;    // SPECIFY SRT
        std::uint8_t head_unload = 0;  // SPECIFY HUT
        std::uint8_t head_load = 0;    // SPECIFY HLT
        std::uint8_t non_dma = 0;      // SPECIFY ND
        std::uint8_t unit = 0;
        std::uint8_t head = 0;
        std::uint8_t st1 = 0;
        std::uint8_t st2 = 0;
        std::array<std::uint8_t, 4> idr{};      // C H R N searched for / returned
        std::array<std::uint8_t, 6> field_id{};  // ID field last read, with CRC
        std::uint8_t last_h = 0;
        std::uint8_t last_n = 0;
        std::uint8_t loaded_unit = 0xFF;  // unit whose head is loaded, FF none
        std::uint8_t terminal = 0;        // TC seen
        std::uint8_t overrun = 0;
        std::uint8_t offered = 0;  // a byte waits to be read
        std::uint8_t wanted = 0;   // a byte is asked from the host
        std::uint8_t held = 0;     // the host's byte has not gone to the disk side yet
        std::uint8_t last_byte = 0;  // the offered byte is the last of its sector
        std::uint8_t seen_id = 0;    // a good ID field was read in this search
        std::uint8_t wrong_mark = 0;  // stop after this sector (deleted data mark)
        std::uint8_t cur = 0;         // value of the cell being read
        std::uint8_t deleted = 0;     // the data mark found is F8
        std::uint8_t compare = 0;     // scan: 0 equal, 1 disk lower, 2 disk higher
        std::uint8_t ready_mask = 0;  // drive READY as last seen
        std::uint8_t busy_mask = 0;   // MSR D0B..D3B
        std::uint8_t sense_unit = 4;  // unit whose D?B drops when ST0 is read
        std::array<Seek, 4> seek{};
        Clock result_read_at = kNever;  // the last result byte read, for the status
        std::uint8_t shift_carry = 0;   // N = 0 MFM write: the bit that goes late
        // The next instant the status changes by itself: in an execution phase
        // DIO rises after EXM, after a seek command CB falls.
        Clock status_at = 0;
    };

    template <class Archive>
    static void fields(Archive& archive, State& s);
    static bool valid(const State& s);
    void advance(Clock now);
    Clock next_internal() const;
    bool step_held(const Seek& seek) const;
    void poll(Clock now);
    void sample(Clock at);
    void post_cause(unsigned unit, std::uint8_t st0, std::uint8_t pcn);
    void seek_step(unsigned unit);
    void start_seek(bool recalibrate);
    void resume_polling(Clock at);

    DriveLines lines(unsigned unit, Clock at);
    Cell read_cell(Clock at);
    Cell write_cell(Clock at, std::uint8_t value, Write kind);
    Clock next_index(Clock after);
    bool next_mark(Clock from, Clock until, Mark& out);

    Encoding encoding() const;
    bool reading_direction() const;
    std::uint8_t main_status() const;
    void command_byte(std::uint8_t value);
    void start_command();
    void start_data_command();
    void exec_step();
    void search_id();
    void id_read();
    void no_id();
    void find_data_mark();
    void data_field_start();
    void read_byte();
    void sector_read_done(bool crc_ok);
    void next_sector();
    void write_byte();
    void sector_written();
    void format_byte();
    void advance_id_terminal();
    void offer(std::uint8_t value, bool last);
    void want();
    void supply(std::uint8_t value);
    void overrun_timeout();
    void finish(std::uint8_t ic);
    void enter_result(Clock at);
    void end_execution(Clock at);
    void set_result(std::uint8_t st0);

    DriveBus* bus_;
    Chip chip_;
    State s_;
};

}  // namespace upd765
