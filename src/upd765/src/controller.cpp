// SPDX-License-Identifier: GPL-3.0-or-later
// The controller. The chip is a set of timers (next step of the execution
// phase, step pulses, drive poll, head unload, data byte time-out); advance()
// fires them in time order, and the host accesses act between them. Sources
// are cited by short name, listed in the README.

#include "upd765/controller.h"

#include <algorithm>

#include "crc.h"
#include "layout.h"
#include "le.h"

namespace upd765 {
namespace {

// --- Times, in CLK periods of a 4 MHz chip (1 us = 4). --------------------

// RQM low after the first byte of a command (HC).
constexpr Clock kRqmSpecify = 66, kRqmSeek = 154, kRqmData = 242, kRqmSenseInt = 242,
                kRqmReadId = 418, kRqmInvalid = 462;
constexpr Clock kRqmUnitByte = 110, kRqmNextByte = 22;  // HC
constexpr Clock kSenseDriveResult = 198;                // HC
// The status register after a result byte was read, sampled on the 6128 at 5,
// 9, 13, 17 and 21 us (6128 FDC 1): 50 10 10 50 D0, and after the last byte
// 50 10 90 80 80. The instants lie between the samples (our choice).
constexpr Clock kDioFallsAfterResult = 28;              // 6128 FDC 1
constexpr Clock kDioRisesAfterResult = 56;              // 6128 FDC 1
constexpr Clock kRqmResultByte = 72;                    // 6128 FDC 1
constexpr Clock kRqmAfterResult = 44;                   // 6128 FDC 1
constexpr Clock kCbFallsAfterResult = 60;               // 6128 FDC 1
constexpr Clock kEndToResult = 360;                     // last CRC byte to INT (HC)
// Before the result phase EXM falls, then DIO rises, then RQM rises, 40 clocks
// apart (HC). RQM rises with INT, kEndToResult after the end (our choice).
constexpr Clock kExmFallsBeforeResult = 80, kDioRisesBeforeResult = 40;
// After a data field read, EXM falls 360 clocks after the last CRC byte and the
// result follows (KT fdc_time: 12 and 14 polls of 44 clocks after the last byte).
constexpr Clock kReadEndToResult = kEndToResult + kExmFallsBeforeResult;
constexpr Clock kHeadAlreadyLoaded = 270;               // HC
constexpr Clock kStepUnit = 8192;                       // 6128 P47
constexpr Clock kHeadLoadUnit = 16384;                  // NEC83 p.474, unit of 6128 P47
constexpr Clock kHeadLoadZero = 128;                    // units for HLT 0 (HC)
constexpr Clock kHeadUnloadUnit = 131072;               // NEC83 p.474
constexpr Clock kHeadUnloadZero = 256 * kStepUnit;      // HUT 0 (HC)
constexpr Clock kFirstStep = 5520;                      // 6128 P47
constexpr Clock kSeekTail = 480;                        // 6128 P47: fixed part 6000
constexpr Clock kPollPeriod = 8192;                     // NEC83 p.469, doubled at 4 MHz
constexpr Clock kOverrunMfm = 136;                      // 6128 P49; FM twice as much
// Bytes an MFM read of an N = 0 sector gives, whatever DTL (6128 P46; the
// datasheet allows N = 0 only in FM, and what stops the count is not known).
constexpr std::uint32_t kSizeZeroMfmBytes = 80;
constexpr Clock kDioAfterExm = 40;    // reading commands (HC)
constexpr Clock kCbAfterSeek = 176;   // HC; KT seek_busy: 2 polls
constexpr unsigned kRecalibratePulses = 77;             // NEC83 p.474

// Guards against a DriveBus that breaks its contract (our choice).
constexpr Clock kMaxCellWait = Clock{1} << 21, kMaxCell = 4096, kMaxMark = 65536,
                kMaxIndexWait = Clock{1} << 24, kAssumedTurn = 800'000;
// Times in a saved state may lie this far ahead of its own time (our choice).
constexpr Clock kMaxAhead = Clock{1} << 40;

// --- Status register bits (NEC83 p.475-476). ------------------------------
constexpr std::uint8_t kAbnormal = 0x40, kSeekEnd = 0x20, kEquipment = 0x10, kNotReady = 0x08;
constexpr std::uint8_t kEndOfCylinder = 0x80, kDataError = 0x20, kOverRun = 0x10, kNoData = 0x04,
                       kNotWritable = 0x02, kMissingMark = 0x01;
constexpr std::uint8_t kControlMark = 0x40, kDataErrorInData = 0x20, kWrongCylinder = 0x10,
                       kScanHit = 0x08, kScanNotSatisfied = 0x04, kBadCylinder = 0x02,
                       kMissingDataMark = 0x01;

enum class Op : std::uint8_t {
    Invalid, ReadData, ReadDeleted, WriteData, WriteDeleted, ReadTrack, ReadId, Format,
    ScanEqual, ScanLow, ScanHigh, Recalibrate, SenseInterrupt, Specify, SenseDrive, Seek, Version
};

// NEC83 p.466-467; VERSION: NEC87 5-7. Codes 03 04 07 08 0F take no upper bits.
Op decode(std::uint8_t byte)
{
    const bool plain = (byte & 0xE0) == 0;
    switch (byte & 0x1F) {
    case 0x02: return Op::ReadTrack;
    case 0x03: return plain ? Op::Specify : Op::Invalid;
    case 0x04: return plain ? Op::SenseDrive : Op::Invalid;
    case 0x05: return Op::WriteData;
    case 0x06: return Op::ReadData;
    case 0x07: return plain ? Op::Recalibrate : Op::Invalid;
    case 0x08: return plain ? Op::SenseInterrupt : Op::Invalid;
    case 0x09: return Op::WriteDeleted;
    case 0x0A: return Op::ReadId;
    case 0x0C: return Op::ReadDeleted;
    case 0x0D: return Op::Format;
    case 0x0F: return plain ? Op::Seek : Op::Invalid;
    case 0x10: return Op::Version;
    case 0x11: return Op::ScanEqual;
    case 0x19: return Op::ScanLow;
    case 0x1D: return Op::ScanHigh;
    default: return Op::Invalid;
    }
}

std::uint8_t command_length(Op op)
{
    switch (op) {
    case Op::ReadData: case Op::ReadDeleted: case Op::WriteData: case Op::WriteDeleted:
    case Op::ReadTrack: case Op::ScanEqual: case Op::ScanLow: case Op::ScanHigh: return 9;
    case Op::Format: return 6;
    case Op::Specify: case Op::Seek: return 3;
    case Op::ReadId: case Op::Recalibrate: case Op::SenseDrive: return 2;
    default: return 1;
    }
}

Clock rqm_after_first(Op op)
{
    switch (op) {
    case Op::Specify: return kRqmSpecify;
    case Op::Recalibrate: case Op::Seek: case Op::SenseDrive: return kRqmSeek;
    case Op::SenseInterrupt: return kRqmSenseInt;
    case Op::ReadId: return kRqmReadId;
    case Op::Invalid: case Op::Version: return kRqmInvalid;
    default: return kRqmData;
    }
}

bool is_scan(Op op) { return op == Op::ScanEqual || op == Op::ScanLow || op == Op::ScanHigh; }
bool is_write(Op op) { return op == Op::WriteData || op == Op::WriteDeleted; }

enum Step : std::uint8_t {
    kBegin,      // head is loaded
    kIndex,      // the index hole arrived (read track, format)
    kIdDone,     // an ID field and its CRC went by
    kNoId,       // the second index hole without one
    kDataStart,  // the data mark went by
    kNoMark,     // no data mark in time
    kReadByte,   // a byte of the data field or its CRC went by
    kWriteByte,  // the next byte of a data field is due
    kFormatByte, // the next byte of the track is due
    kFinish,     // enter the result phase
    kNoField     // the index hole, with no mark after the data window
};

}  // namespace

Controller::Controller(DriveBus& bus, Chip chip) : bus_(&bus), chip_(chip)
{
    s_.poll_at = kPollPeriod;
}

// --- Host accesses --------------------------------------------------------

void Controller::reset(Clock now)
{
    advance(now);
    if (s_.loaded_unit != 0xFF)
        bus_->head_load(s_.loaded_unit, false, s_.now);
    State fresh;  // NEC83 p.461: idle, lines low; the SPECIFY values stay
    fresh.now = s_.now;
    fresh.rqm_at = s_.now;
    fresh.poll_at = s_.now + kPollPeriod;
    fresh.step_rate = s_.step_rate;
    fresh.head_unload = s_.head_unload;
    fresh.head_load = s_.head_load;
    fresh.non_dma = s_.non_dma;
    s_ = fresh;
}

void Controller::run_until(Clock now) { advance(now); }

std::uint8_t Controller::read_status(Clock now)
{
    advance(now);
    return main_status();
}

std::uint8_t Controller::read_data(Clock now)
{
    advance(now);
    s_.irq = 0;
    const Phase phase = static_cast<Phase>(s_.phase);
    if (phase == Phase::Result && s_.now >= s_.rqm_at && s_.result_pos < s_.result_length) {
        s_.data_register = s_.result[s_.result_pos++];
        s_.result_read_at = s_.now;
        if (s_.sense_unit < 4) {  // D?B drops with the ST0 byte (NEC83 p.473)
            s_.busy_mask &= static_cast<std::uint8_t>(~(1u << s_.sense_unit));
            s_.sense_unit = 4;
        }
        if (s_.result_pos == s_.result_length) {
            s_.phase = static_cast<std::uint8_t>(Phase::Idle);
            s_.rqm_at = s_.now + kRqmAfterResult;
            resume_polling(s_.now);
        } else {
            s_.rqm_at = s_.now + kRqmResultByte;
        }
    } else if (phase == Phase::Execution && s_.non_dma && s_.offered) {
        s_.offered = 0;
        s_.deadline = kNever;
    }
    return s_.data_register;  // out of turn: the last byte, nothing changes (HC)
}

void Controller::write_data(std::uint8_t value, Clock now)
{
    advance(now);
    s_.irq = 0;
    switch (static_cast<Phase>(s_.phase)) {
    case Phase::Idle:
    case Phase::Command:
        command_byte(value);
        break;
    case Phase::Execution:
        if (s_.non_dma && s_.wanted) {
            supply(value);
            break;
        }
        s_.data_register = value;
        // In non-DMA mode a write serves a byte on offer as a read does: it is
        // gone, with no overrun (KT fdc_time, the "write data" tests of a READ).
        if (s_.non_dma && s_.offered) {
            s_.offered = 0;
            s_.deadline = kNever;
        }
        break;
    case Phase::Result:
        break;  // a result byte waits: the write is lost (HC)
    }
}

void Controller::terminal_count(Clock now)
{
    advance(now);
    if (static_cast<Phase>(s_.phase) != Phase::Execution || s_.step == kFinish)
        return;
    const Op op = decode(s_.command[0]);
    if (op == Op::Format)  // TC ends the transfer of Read, Write and Scan only (NEC87 5-4)
        return;
    s_.terminal = 1;
    s_.offered = 0;
    s_.wanted = 0;
    s_.deadline = kNever;
    // Between two sectors there is nothing left to complete (NEC83 p.471).
    const bool between = s_.step == kIdDone || s_.step == kNoId || s_.step == kDataStart ||
                         s_.step == kNoMark || s_.step == kNoField;
    // A scan in which no byte of this sector was or will be compared has not
    // found it (NEC83 p.473, table 4; our choice for SN).
    const bool untried =
        between || s_.step == kBegin || (s_.step == kReadByte && s_.index == 0 && !s_.held);
    if (is_scan(op) && untried) {
        s_.st2 |= kScanNotSatisfied;
        finish(0);
    } else if (between && s_.sector_count > 0) {
        finish(0);
    }
}

std::uint8_t Controller::dma_read(Clock now)
{
    advance(now);
    if (static_cast<Phase>(s_.phase) == Phase::Execution && !s_.non_dma && s_.offered) {
        s_.offered = 0;
        s_.deadline = kNever;
    }
    return s_.data_register;
}

void Controller::dma_write(std::uint8_t value, Clock now)
{
    advance(now);
    if (static_cast<Phase>(s_.phase) == Phase::Execution && !s_.non_dma && s_.wanted)
        supply(value);
}

// A seek or ready cause holds INT until SENSE INTERRUPT takes it (NEC83
// p.474), whatever else the host writes. It is not shown while SENSE INTERRUPT
// is answered, nor during an execution phase: in non-DMA mode INT asks for
// bytes there; in DMA mode hiding it is our choice.
bool Controller::interrupt() const
{
    if (s_.irq)
        return true;
    const Phase phase = static_cast<Phase>(s_.phase);
    if (phase == Phase::Execution ||
        (phase == Phase::Result && decode(s_.command[0]) == Op::SenseInterrupt))
        return false;
    return std::any_of(s_.seek.begin(), s_.seek.end(),
                       [](const Seek& seek) { return seek.cause != 0; });
}

bool Controller::dma_request() const
{
    return static_cast<Phase>(s_.phase) == Phase::Execution && !s_.non_dma &&
           (s_.offered || s_.wanted);
}

Clock Controller::next_event() const
{
    const Clock t = next_internal();
    return t > kTimeLimit ? kNever : t;
}

Controller::View Controller::view() const
{
    View v{};
    v.msr = main_status();
    v.command = s_.command[0];
    v.unit = s_.unit;
    v.head = s_.head;
    v.st0 = s_.result[0];
    v.st1 = s_.st1;
    v.st2 = s_.st2;
    for (unsigned u = 0; u < 4; ++u)
        v.pcn[u] = s_.seek[u].pcn;
    v.phase = static_cast<Phase>(s_.phase);
    return v;
}

// MSR (NEC83 p.465).
std::uint8_t Controller::main_status() const
{
    const std::uint8_t rqm = s_.now >= s_.rqm_at ? 0x80 : 0;
    // Clocks since a result byte was read; kNever when that no longer shows.
    const Clock since = s_.result_read_at == kNever ? kNever : s_.now - s_.result_read_at;
    const bool dio_low = since >= kDioFallsAfterResult && since < kDioRisesAfterResult;
    switch (static_cast<Phase>(s_.phase)) {
    case Phase::Idle:
        if (s_.now < s_.status_at)  // a seek or recalibrate has just been accepted
            return rqm | 0x10 | s_.busy_mask;
        if (since < kCbFallsAfterResult)  // the last result byte has just gone
            return rqm | 0x10 | (since < kDioFallsAfterResult ? 0x40 : 0) | s_.busy_mask;
        return rqm | s_.busy_mask;
    case Phase::Command: return rqm | 0x10 | s_.busy_mask;
    case Phase::Result: return rqm | 0x10 | (dio_low ? 0 : 0x40) | s_.busy_mask;
    case Phase::Execution: break;
    }
    // The end of the execution phase, before the result phase begins.
    const Clock left = s_.step == kFinish ? s_.exec_at - s_.now : kNever;
    // EXM, in non-DMA mode only: from the loaded head to the end.
    const bool polled = s_.non_dma && s_.step != kBegin;
    if (left <= kExmFallsBeforeResult)
        return 0x10 |
               (((polled && reading_direction()) || left <= kDioRisesBeforeResult) ? 0x40 : 0) |
               s_.busy_mask;
    // Only CB: in DMA mode, and until the head is loaded (KT seek, read id).
    if (!polled)
        return 0x10 | s_.busy_mask;
    return 0x30 | ((reading_direction() && s_.now >= s_.status_at) ? 0x40 : 0) |
           ((s_.offered || s_.wanted) ? 0x80 : 0) | s_.busy_mask;
}

bool Controller::reading_direction() const
{
    const Op op = decode(s_.command[0]);
    return !(is_write(op) || is_scan(op) || op == Op::Format);
}

Encoding Controller::encoding() const
{
    return (s_.command[0] & 0x40) ? Encoding::MFM : Encoding::FM;
}

// --- Time -----------------------------------------------------------------

// RW/SEEK is one pin for all drives, and in an execution phase it selects
// read/write: the step pin is then Fault Reset, so no unit gets a pulse (NEC87
// 5-5, NEC AN8 "Floppy disk drive interface").
bool Controller::step_held(const Seek& seek) const
{
    // A SEEK whose pulses are all out needs no pin to end.
    return seek.stage == 1 && (seek.recalibrate || seek.pcn != seek.ncn) &&
           static_cast<Phase>(s_.phase) == Phase::Execution;
}

Clock Controller::next_internal() const
{
    Clock t = std::min(s_.unload_at, s_.deadline);
    for (const Seek& seek : s_.seek)
        if (seek.stage && !step_held(seek))
            t = std::min(t, seek.at);
    if (static_cast<Phase>(s_.phase) == Phase::Execution)
        t = std::min(t, s_.exec_at);
    // No polling during a command, nor while the head unload time runs (HC).
    if (static_cast<Phase>(s_.phase) == Phase::Idle && s_.unload_at == kNever)
        t = std::min(t, s_.poll_at);
    return t;
}

void Controller::advance(Clock now)
{
    // kNever is no time, so nothing passes. No time goes past kTimeLimit, so
    // no sum on a Clock here can wrap.
    now = now == kNever ? s_.now : std::max(std::min(now, kTimeLimit), s_.now);
    for (;;) {
        const Clock t = next_internal();
        if (t > now || t == kNever)
            break;
        s_.now = std::max(t, s_.now);
        // At one instant: seeks first.
        bool done = false;
        for (unsigned u = 0; u < 4 && !done; ++u) {
            if (s_.seek[u].stage && !step_held(s_.seek[u]) && s_.seek[u].at == t) {
                seek_step(u);
                done = true;
            }
        }
        if (done)
            continue;
        if (s_.unload_at == t) {
            if (s_.loaded_unit != 0xFF)
                bus_->head_load(s_.loaded_unit, false, t);
            s_.loaded_unit = 0xFF;
            s_.unload_at = kNever;
            resume_polling(t);
        } else if (s_.deadline == t) {
            overrun_timeout();
        } else if (static_cast<Phase>(s_.phase) == Phase::Execution && s_.exec_at == t) {
            exec_step();
        } else {
            poll(now);
        }
    }
    s_.now = now;
    // A held step is due when the execution phase ends, or at its own time if
    // that is later: never earlier than a step period after the last one (our
    // choice).
    for (Seek& seek : s_.seek)
        if (seek.stage && step_held(seek))
            seek.at = std::max(seek.at, now);
}

// Look at the READY lines. Between two of your calls they can change in one
// direction only, so the first and the last poll instant tell all.
void Controller::poll(Clock now)
{
    const Clock first = s_.poll_at;
    sample(first);
    Clock limit = now;
    for (const Seek& seek : s_.seek)
        if (seek.stage && seek.at <= limit)
            limit = seek.at ? seek.at - 1 : 0;
    Clock last = first;
    if (limit > first)
        last += (limit - first) / kPollPeriod * kPollPeriod;
    if (last > first)
        sample(last);
    s_.poll_at = last + kPollPeriod;
}

void Controller::sample(Clock at)
{
    for (unsigned u = 0; u < 4; ++u) {
        if (s_.seek[u].stage)
            continue;
        const bool ready = lines(u, at).ready;
        if (ready == (((s_.ready_mask >> u) & 1) != 0))
            continue;
        s_.ready_mask ^= static_cast<std::uint8_t>(1u << u);
        // NEC83 p.474 table 5: ready changed.
        post_cause(u, static_cast<std::uint8_t>(0xC0 | u | (ready ? 0 : kNotReady)),
                   s_.seek[u].pcn);
    }
}

void Controller::resume_polling(Clock at)
{
    if (s_.poll_at < at)
        s_.poll_at += (at - s_.poll_at + kPollPeriod - 1) / kPollPeriod * kPollPeriod;
}

// One cause per unit, holding its latest state (KT fdc_gen).
void Controller::post_cause(unsigned unit, std::uint8_t st0, std::uint8_t pcn)
{
    s_.seek[unit].cause = 1;
    s_.seek[unit].cause_st0 = st0;
    s_.seek[unit].cause_pcn = pcn;
}

// --- Seek and recalibrate -------------------------------------------------
// stage 1: `at` is the next step slot; stage 2: `at` is the end, and
// cause_st0 holds the status it will report.

void Controller::start_seek(bool recalibrate)
{
    const unsigned u = s_.command[1] & 3;
    Seek& seek = s_.seek[u];
    seek.cause = 0;  // a new command replaces a pending cause (KT)
    seek.recalibrate = recalibrate;
    seek.ncn = recalibrate ? 0 : s_.command[2];
    seek.head = (s_.command[1] >> 2) & 1;
    seek.count = 0;
    s_.status_at = std::min(s_.now + kCbAfterSeek, kTimeLimit);
    s_.busy_mask |= static_cast<std::uint8_t>(1u << u);

    const DriveLines l = lines(u, s_.now);
    seek.stage = 2;
    seek.at = s_.now;
    if (!l.ready) {
        seek.cause_st0 = kAbnormal | kSeekEnd | kNotReady;  // KT fdc_seek: 68
    } else if (recalibrate ? l.track0 : seek.pcn == seek.ncn) {
        seek.cause_st0 = kSeekEnd;
    } else {
        seek.stage = 1;
        seek.at = s_.now + kFirstStep;
    }
}

void Controller::seek_step(unsigned u)
{
    Seek& seek = s_.seek[u];
    if (seek.stage == 2) {
        if (seek.recalibrate)
            seek.pcn = 0;
        seek.stage = 0;
        const bool ready = lines(u, s_.now).ready;
        s_.ready_mask = static_cast<std::uint8_t>((s_.ready_mask & ~(1u << u)) | (ready ? 1u << u : 0));
        post_cause(u, static_cast<std::uint8_t>(seek.cause_st0 | (seek.head << 2) | u), seek.pcn);
        return;
    }
    const DriveLines l = lines(u, s_.now);
    std::uint8_t end = 0;
    if (!l.ready) {
        // KT fdc_seek: 68, and 78 for a recalibrate that had already stepped.
        end = kAbnormal | kSeekEnd | kNotReady;
        if (seek.recalibrate && seek.count > 0)
            end |= kEquipment;
    } else if (seek.recalibrate && l.track0) {
        end = kSeekEnd;
    } else if (seek.recalibrate && seek.count >= kRecalibratePulses) {
        end = kAbnormal | kSeekEnd | kEquipment;  // NEC83 p.474
    } else if (!seek.recalibrate && seek.pcn == seek.ncn) {
        end = kSeekEnd;
    }
    if (end) {
        seek.cause_st0 = end;
        seek.stage = 2;
        seek.at = l.ready ? s_.now + kSeekTail : s_.now;
        return;
    }
    const bool inward = !seek.recalibrate && seek.ncn > seek.pcn;
    bus_->step(u, inward, s_.now);
    ++seek.count;
    if (!seek.recalibrate)
        seek.pcn = static_cast<std::uint8_t>(seek.pcn + (inward ? 1 : -1));
    seek.at = s_.now + (16u - s_.step_rate) * kStepUnit;  // NEC83 p.474
}

// --- Command phase --------------------------------------------------------

void Controller::command_byte(std::uint8_t value)
{
    if (static_cast<Phase>(s_.phase) == Phase::Idle) {
        const Op op = decode(value);
        s_.phase = static_cast<std::uint8_t>(Phase::Command);
        s_.result_read_at = kNever;
        s_.command.fill(0);
        s_.command[0] = value;
        s_.command_have = 1;
        s_.command_need = command_length(op);
        s_.data_register = value & 0x1F;  // 6128 P51: without MT, MF, SK
        s_.rqm_at = s_.now + rqm_after_first(op);
    } else if (s_.command_have < s_.command.size()) {
        s_.command[s_.command_have++] = value;
        s_.data_register = value;
        s_.rqm_at = s_.now + (s_.command_have == 2 ? kRqmUnitByte : kRqmNextByte);
    }
    if (s_.command_have >= s_.command_need)
        start_command();
}

void Controller::start_command()
{
    const Op op = decode(s_.command[0]);
    const auto idle = [this] {
        s_.phase = static_cast<std::uint8_t>(Phase::Idle);
        resume_polling(s_.now);
    };
    const auto answer = [this](std::uint8_t first, std::uint8_t length) {
        s_.phase = static_cast<std::uint8_t>(Phase::Result);
        s_.result_read_at = kNever;
        s_.result[0] = first;
        s_.result_length = length;
        s_.result_pos = 0;
    };
    switch (op) {
    case Op::Invalid:
        answer(0x80, 1);  // no INT (NEC83 p.474)
        break;
    case Op::Version:
        answer(chip_ == Chip::UPD765B ? 0x90 : 0x80, 1);  // NEC87 5-7
        break;
    case Op::Specify:  // NEC83 p.474
        s_.step_rate = s_.command[1] >> 4;
        s_.head_unload = s_.command[1] & 0x0F;
        s_.head_load = s_.command[2] >> 1;
        s_.non_dma = s_.command[2] & 1;
        idle();
        break;
    case Op::SenseInterrupt: {
        unsigned u = 0;
        while (u < 4 && !s_.seek[u].cause)
            ++u;
        if (u == 4) {
            answer(0x80, 1);
            break;
        }
        answer(s_.seek[u].cause_st0, 2);
        s_.result[1] = s_.seek[u].cause_pcn;
        s_.seek[u].cause = 0;
        s_.sense_unit = static_cast<std::uint8_t>(u);
        break;
    }
    case Op::SenseDrive: {  // ST3, NEC83 p.476
        const DriveLines l = lines(s_.command[1] & 3, s_.now);
        answer(static_cast<std::uint8_t>((l.fault << 7) | (l.write_protected << 6) |
                                         (l.ready << 5) | (l.track0 << 4) | (l.two_side << 3) |
                                         (s_.command[1] & 7)),
               1);
        s_.rqm_at = s_.now + kSenseDriveResult;
        break;
    }
    case Op::Recalibrate:
    case Op::Seek:
        start_seek(op == Op::Recalibrate);
        idle();
        break;
    default:
        start_data_command();
        break;
    }
}

// --- Start and end of a data command --------------------------------------

void Controller::start_data_command()
{
    const Op op = decode(s_.command[0]);
    s_.phase = static_cast<std::uint8_t>(Phase::Execution);
    s_.unit = s_.command[1] & 3;
    s_.head = (s_.command[1] >> 2) & 1;
    s_.st1 = s_.st2 = 0;
    s_.terminal = s_.overrun = s_.offered = s_.wanted = s_.held = 0;
    s_.seen_id = s_.wrong_mark = s_.compare = s_.deleted = 0;
    s_.sector_count = 0;
    s_.index = 0;
    s_.deadline = kNever;
    if (op == Op::Format) {
        // 6128 P48: C = PCN, H = 2^N, R = SC, N = N.
        const unsigned n = s_.command[2];
        s_.idr = {s_.seek[s_.unit].pcn, static_cast<std::uint8_t>(n < 8 ? 1u << n : 0),
                  s_.command[3], s_.command[2]};
        s_.sectors = s_.command[3] ? s_.command[3] : 256;  // SC 0 = 256 (HC)
    } else if (op == Op::ReadId) {
        // What a failed READ ID reports: C = PCN, H and N of the last ID (6128
        // P48), R = 01 (KT fdc_gen, Z0765A and UM8272).
        s_.idr = {s_.seek[s_.unit].pcn, s_.last_h, 1, s_.last_n};
    } else {
        s_.idr = {s_.command[2], s_.command[3], s_.command[4], s_.command[5]};
    }

    // HC, KT: not ready, then write protect, then fault; before the head load.
    const DriveLines l = lines(s_.unit, s_.now);
    const bool writes = is_write(op) || op == Op::Format;
    std::uint8_t refused = 0;
    if (!l.ready) {
        refused = kAbnormal | kNotReady;
    } else if (writes && l.write_protected) {
        s_.st1 = kNotWritable;
        refused = kAbnormal;
    } else if (writes && l.fault) {
        refused = kAbnormal | kEquipment;  // NEC83 p.475
    }
    if (refused) {
        set_result(refused);
        enter_result(s_.rqm_at);
        return;
    }

    Clock delay = kHeadAlreadyLoaded;
    if (s_.loaded_unit != s_.unit) {
        delay = (s_.head_load ? s_.head_load : kHeadLoadZero) * kHeadLoadUnit;
        if (s_.loaded_unit != 0xFF)
            bus_->head_load(s_.loaded_unit, false, s_.now);
        bus_->head_load(s_.unit, true, s_.now);
        s_.loaded_unit = s_.unit;
    }
    s_.unload_at = kNever;
    s_.step = kBegin;
    s_.exec_at = s_.now + delay;
}

// The seven result bytes, `ic` being the upper bits of ST0.
void Controller::set_result(std::uint8_t ic)
{
    s_.result = {static_cast<std::uint8_t>(ic | (s_.head << 2) | s_.unit), s_.st1, s_.st2,
                 s_.idr[0], s_.idr[1], s_.idr[2], s_.idr[3]};
    s_.result_length = 7;
    s_.result_pos = 0;
}

void Controller::finish(std::uint8_t ic)
{
    set_result(ic);
    s_.offered = s_.wanted = 0;
    s_.deadline = kNever;
    s_.exec_at = s_.now + (s_.step == kReadByte ? kReadEndToResult : kEndToResult);
    s_.step = kFinish;
}

void Controller::enter_result(Clock at)
{
    s_.phase = static_cast<std::uint8_t>(Phase::Result);
    s_.exec_at = kNever;
    s_.rqm_at = std::max(at, s_.now);
    s_.result_read_at = kNever;
    s_.irq = 1;
    end_execution(s_.now);
}

// The head unload time runs from the end of the execution phase (NEC83 p.474).
void Controller::end_execution(Clock at)
{
    if (s_.loaded_unit != 0xFF && s_.unload_at == kNever)
        s_.unload_at =
            at + (s_.head_unload ? s_.head_unload * kHeadUnloadUnit : kHeadUnloadZero);
}

// --- Execution phase ------------------------------------------------------

void Controller::exec_step()
{
    switch (s_.step) {
    case kBegin: {
        const Op op = decode(s_.command[0]);
        s_.status_at = s_.now + kDioAfterExm;  // EXM is up from here
        s_.position = s_.now;
        if (op == Op::Format || op == Op::ReadTrack) {
            s_.step = kIndex;
            s_.exec_at = next_index(s_.now);
        } else {
            s_.search_end = next_index(next_index(s_.now));
            search_id();
        }
        break;
    }
    case kIndex:
        s_.position = s_.now;
        if (decode(s_.command[0]) == Op::Format) {
            s_.search_end = next_index(s_.now);
            s_.index = 0;
            s_.step = kFormatByte;
            format_byte();
        } else {
            s_.search_end = next_index(next_index(s_.now));
            search_id();
        }
        break;
    case kIdDone: id_read(); break;
    case kNoId: no_id(); break;
    case kDataStart: data_field_start(); break;
    case kNoMark:  // NEC83 p.476
        s_.st1 |= kMissingMark;
        s_.st2 |= kMissingDataMark;
        finish(kAbnormal);
        break;
    case kNoField:  // 6128 P45
        s_.st1 |= kNoData;
        finish(kAbnormal);
        break;
    case kReadByte: read_byte(); break;
    case kWriteByte: write_byte(); break;
    case kFormatByte: format_byte(); break;
    default: enter_result(s_.now); break;
    }
}

// Look for the next ID field; give up at the second index hole.
void Controller::search_id()
{
    // The position is now or ahead; a loaded state may hold any.
    Clock from = std::max(s_.position, s_.now);
    Mark mark;
    while (next_mark(from, s_.search_end, mark)) {
        if (mark.value != 0xFE) {
            from = std::max(mark.end, from + 1);
            continue;
        }
        Clock at = mark.end;
        for (std::uint8_t& byte : s_.field_id) {
            const Cell cell = read_cell(at);
            byte = cell.value;
            s_.cell_length = static_cast<std::uint32_t>(cell.end - cell.start);
            at = cell.end;
        }
        s_.position = at;
        s_.exec_at = at;
        s_.step = kIdDone;
        return;
    }
    s_.step = kNoId;
    s_.exec_at = std::max(s_.search_end, s_.now);
}

void Controller::id_read()
{
    if (!lines(s_.unit, s_.now).ready) {
        finish(kAbnormal | kNotReady);
        return;
    }
    std::uint16_t crc = detail::crc_sync(encoding() == Encoding::MFM);
    crc = detail::crc_byte(crc, 0xFE);
    for (const std::uint8_t byte : s_.field_id)
        crc = detail::crc_byte(crc, byte);
    const bool good = crc == 0;
    if (good) {
        s_.last_h = s_.field_id[1];
        s_.last_n = s_.field_id[3];
    }
    const std::array<std::uint8_t, 4> found{s_.field_id[0], s_.field_id[1], s_.field_id[2],
                                            s_.field_id[3]};
    const Op op = decode(s_.command[0]);
    if (op == Op::ReadId) {  // IDs with a bad CRC are passed over (KT fdc_gen)
        if (good) {
            s_.idr = found;
            finish(0);
        } else {
            search_id();
        }
        return;
    }
    if (op == Op::ReadTrack) {  // NEC83 p.471: compared, reported, read anyway
        s_.seen_id = 1;
        if (found != s_.idr)
            s_.st1 |= kNoData;
        if (!good)
            s_.st1 |= kDataError;
        find_data_mark();
        return;
    }
    const bool match = found == s_.idr;
    if (!good) {
        if (match) {  // 6128: 40 20 00
            s_.st1 |= kDataError;
            finish(kAbnormal);
        } else {
            search_id();
        }
        return;
    }
    s_.seen_id = 1;
    if (found[0] != s_.idr[0])
        s_.st2 |= found[0] == 0xFF ? kBadCylinder : kWrongCylinder;
    if (!match) {
        search_id();
        return;
    }
    s_.st2 &= static_cast<std::uint8_t>(~(kWrongCylinder | kBadCylinder));  // only with ND
    if (!is_write(op)) {
        find_data_mark();
        return;
    }
    // The field starts gap 2 after the ID CRC (NEC87 5-19 fig. 3); the first byte is
    // asked for now.
    const Clock cell = s_.cell_length;
    s_.position += detail::layout(encoding() == Encoding::MFM).gap2 * cell - cell / 2;
    s_.index = 0;
    s_.step = kWriteByte;
    s_.exec_at = s_.position;
    if (s_.command[5] != 0 || s_.command[8] != 0) {  // N = 0 with DTL 0 takes none
        want();
        s_.deadline = s_.now + kOverrunMfm * (encoding() == Encoding::MFM ? 1 : 2);
    }
}

void Controller::no_id()
{
    if (!lines(s_.unit, s_.now).ready) {
        finish(kAbnormal | kNotReady);
        return;
    }
    const Op op = decode(s_.command[0]);
    if (op == Op::ReadId || op == Op::ReadTrack || !s_.seen_id) {
        s_.st1 |= kMissingMark;  // 6128 P45, KT: MA alone
        s_.st2 &= static_cast<std::uint8_t>(~(kWrongCylinder | kBadCylinder));
    } else {
        s_.st1 |= kNoData;  // NEC83 p.470
    }
    finish(kAbnormal);
}

void Controller::find_data_mark()
{
    const bool mfm = encoding() == Encoding::MFM;
    const Clock cell = s_.cell_length;
    const Clock open =
        s_.position + (mfm ? detail::kMarkOpenMfm : detail::kMarkOpenFm) * cell - cell / 2;
    const Clock close =
        s_.position + (mfm ? detail::kMarkCloseMfm : detail::kMarkCloseFm) * cell + cell / 2;
    Mark mark;
    if (next_mark(open, close, mark)) {
        s_.deleted = mark.value == 0xF8;
        s_.position = mark.end;
        s_.step = mark.value == 0xFB || mark.value == 0xF8 ? kDataStart : kNoMark;
        s_.exec_at = s_.step == kDataStart ? mark.end : close;
        return;
    }
    // Once the window is closed, the first of the next mark (MA and MD) and the
    // index hole (ND) ends the command; the hole inside it changes nothing
    // (6128 P44, P45).
    const Clock hole = next_index(close);
    const bool marked = next_mark(close, hole, mark);
    s_.step = marked ? kNoMark : kNoField;
    s_.exec_at = marked ? mark.end : hole;
}

void Controller::data_field_start()
{
    const Op op = decode(s_.command[0]);
    if (op != Op::ReadTrack && (s_.deleted != 0) != (op == Op::ReadDeleted)) {
        s_.st2 |= kControlMark;  // NEC83 p.470
        if (s_.command[0] & 0x20) {  // SK: pass the sector over
            next_sector();
            return;
        }
        s_.wrong_mark = 1;
    }
    s_.crc = detail::crc_byte(detail::crc_sync(encoding() == Encoding::MFM),
                              s_.deleted ? 0xF8 : 0xFB);
    s_.index = 0;
    s_.compare = 0;
    if (is_scan(op) && !s_.terminal)
        want();
    const Cell cell = read_cell(s_.position);
    s_.cur = cell.value;
    s_.position = cell.end;
    s_.exec_at = cell.end;
    s_.step = kReadByte;
}

void Controller::read_byte()
{
    const Op op = decode(s_.command[0]);
    const std::uint32_t length = detail::sector_length(s_.command[5]);
    // N = 0: DTL bytes go to the host (NEC83 p.470), in MFM always 80.
    const std::uint32_t wanted =
        s_.command[5]              ? length
        : encoding() == Encoding::MFM ? kSizeZeroMfmBytes
                                   : std::min<std::uint32_t>(s_.command[8], 128);
    const std::uint32_t i = s_.index++;
    const std::uint32_t timeout = kOverrunMfm * (encoding() == Encoding::MFM ? 1 : 2);
    bool in_crc = true;

    if (i < length && is_scan(op)) {
        if (!s_.overrun) {
            if (s_.wanted) {  // the host's byte did not come in time
                s_.overrun = 1;
                s_.wanted = 0;
            } else if (s_.held) {  // also the last one before TC (NEC83 p.473)
                // NEC83 p.472; FF from the host matches (KT fdctest3); the
                // first difference decides.
                const std::uint8_t host = s_.data_register;
                if (!s_.compare && host != 0xFF && s_.cur != host)
                    s_.compare = s_.cur < host ? 1 : 2;
                s_.held = 0;
                if (i + 1 < length && !s_.terminal)
                    want();
            }
        }
    } else if (i < wanted && !s_.terminal && !s_.overrun) {
        if (s_.offered) {  // the byte is lost: not offered, not in the CRC (6128 P49)
            in_crc = false;
            if (s_.deadline == kNever) {  // a last byte of a sector still unread
                s_.last_byte = 0;
                s_.deadline = s_.now + timeout;
            }
        } else {
            offer(s_.cur, i + 1 == wanted);
        }
    }
    if (in_crc)
        s_.crc = detail::crc_byte(s_.crc, s_.cur);
    if (i + 1 >= length + 2) {  // both CRC bytes are in
        sector_read_done(s_.crc == 0);
        return;
    }
    const Cell cell = read_cell(s_.position);
    s_.cur = cell.value;
    s_.position = cell.end;
    s_.exec_at = cell.end;
}

void Controller::sector_read_done(bool crc_ok)
{
    const Op op = decode(s_.command[0]);
    ++s_.sector_count;
    if (s_.overrun) {
        s_.st1 |= kOverRun;
        finish(kAbnormal);
        return;
    }
    if (!crc_ok) {  // NEC83 p.470
        s_.st1 |= kDataError;
        s_.st2 |= kDataErrorInData;
        if (op != Op::ReadTrack) {
            finish(kAbnormal);
            return;
        }
    }
    if (op == Op::ReadTrack) {  // NEC83 p.471: EOT sectors, whatever R
        const unsigned count = s_.command[6] ? s_.command[6] : 256;
        if (s_.terminal) {
            advance_id_terminal();
            finish(0);
        } else if (s_.sector_count >= count) {
            s_.st1 |= kEndOfCylinder;
            finish(kAbnormal);
        } else if (!lines(s_.unit, s_.now).ready) {
            finish(kAbnormal | kNotReady);
        } else {
            ++s_.idr[2];
            s_.search_end = next_index(next_index(s_.position));
            search_id();
        }
        return;
    }
    if (is_scan(op)) {  // NEC83 p.473 table 4
        const bool hit = s_.compare == 0 || (op == Op::ScanLow && s_.compare == 1) ||
                         (op == Op::ScanHigh && s_.compare == 2);
        if (hit) {
            if (s_.compare == 0)
                s_.st2 |= kScanHit;
            finish(0);
        } else if (s_.terminal || s_.wrong_mark ||
                   (s_.idr[2] == s_.command[6] && !((s_.command[0] & 0x80) && s_.head == 0))) {
            s_.st2 |= kScanNotSatisfied;
            finish(0);
        } else {
            next_sector();
        }
        return;
    }
    if (s_.wrong_mark) {  // NEC83 p.470: the command ends after this sector
        if (s_.terminal) {
            advance_id_terminal();
            finish(0);
        } else if (s_.idr[2] == s_.command[6]) {
            s_.st1 |= kEndOfCylinder;
            finish(kAbnormal);
        } else {
            finish(0);
        }
        return;
    }
    next_sector();
}

// NEC83 p.471 table 2: the ID bytes after a command ended by TC.
void Controller::advance_id_terminal()
{
    if (s_.idr[2] != s_.command[6]) {
        ++s_.idr[2];
        return;
    }
    s_.idr[2] = 1;
    if (!(s_.command[0] & 0x80)) {
        ++s_.idr[0];
    } else {
        s_.idr[1] ^= 1;
        if (s_.head == 1)
            ++s_.idr[0];
    }
}

void Controller::next_sector()
{
    const Op op = decode(s_.command[0]);
    if (s_.terminal) {
        advance_id_terminal();
        finish(0);
        return;
    }
    if (s_.idr[2] != s_.command[6]) {
        // STP for the scans; it may step over EOT and then find nothing (HC).
        s_.idr[2] = static_cast<std::uint8_t>(s_.idr[2] + (is_scan(op) ? s_.command[8] : 1));
    } else if ((s_.command[0] & 0x80) && s_.head == 0) {  // multi-track
        s_.head = 1;
        s_.idr[1] ^= 1;
        s_.idr[2] = 1;
    } else {
        s_.st1 |= kEndOfCylinder;  // NEC83 p.475
        finish(kAbnormal);
        return;
    }
    if (!lines(s_.unit, s_.now).ready) {
        finish(kAbnormal | kNotReady);
        return;
    }
    s_.seen_id = 0;
    s_.search_end = next_index(next_index(s_.position));
    search_id();
}

// --- Writing --------------------------------------------------------------

void Controller::write_byte()
{
    const bool mfm = encoding() == Encoding::MFM;
    const detail::TrackLayout& lay = detail::layout(mfm);
    const std::uint32_t length = detail::sector_length(s_.command[5]);
    const std::uint32_t taken =
        s_.command[5] ? length : std::min<std::uint32_t>(s_.command[8], 128);
    const std::uint32_t mark = lay.sync + lay.marks;
    const std::uint32_t data = mark + 1;
    const std::uint32_t i = s_.index++;
    std::uint8_t value = 0;
    Write kind = Write::Data;

    if (i < lay.sync) {
        value = 0;
    } else if (i < mark) {
        value = 0xA1;
        kind = Write::MarkA1;
    } else if (i == mark) {
        value = decode(s_.command[0]) == Op::WriteDeleted ? 0xF8 : 0xFB;
        if (!mfm)
            kind = Write::MarkFM;
        s_.crc = detail::crc_byte(detail::crc_sync(mfm), value);
    } else if (i < data + length) {
        const std::uint32_t k = i - data;
        if (k < taken) {
            if (s_.wanted) {  // not served: the register value is used (our choice)
                // The 765A does not report it on the final byte (NEC87 5-7).
                if (chip_ == Chip::UPD765B || k + 1 < taken)
                    s_.overrun = 1;
                s_.wanted = 0;
                s_.deadline = kNever;
            }
            // After TC the rest is 00 (NEC83 p.471); the byte that came with
            // it is still written (p.470: TC comes with the last DACK).
            value = s_.terminal && !s_.held ? 0 : s_.data_register;
            s_.held = 0;
            if (!s_.terminal && !s_.overrun && k + 1 < taken)
                want();
        }
        s_.crc = detail::crc_byte(s_.crc, value);
    } else if (i == data + length) {
        value = static_cast<std::uint8_t>(s_.crc >> 8);
    } else if (i == data + length + 1) {
        value = static_cast<std::uint8_t>(s_.crc);
    } else if (i == data + length + 2) {
        value = lay.gap_byte;
    } else {
        sector_written();
        return;
    }
    // An N = 0 MFM field goes to the disk one bit late: a 1 slips in after the
    // third A1, so it reads back without a data mark (6128 P46).
    if (mfm && s_.command[5] == 0 && i >= mark) {
        if (i == mark)
            s_.shift_carry = 1;
        const std::uint8_t carry = value & 1;
        value = static_cast<std::uint8_t>((s_.shift_carry << 7) | (value >> 1));
        s_.shift_carry = carry;
    }
    const Cell cell = write_cell(s_.position, value, kind);
    s_.position = cell.end;
    s_.exec_at = cell.end;
}

void Controller::sector_written()
{
    ++s_.sector_count;
    if (lines(s_.unit, s_.now).fault) {
        finish(kAbnormal | kEquipment);  // NEC83 p.472
    } else if (s_.overrun) {
        s_.st1 |= kOverRun;
        finish(kAbnormal);
    } else {
        next_sector();
    }
}

// One byte of the FORMAT stream (NEC87 5-19 fig. 3); s_.index counts them from
// the index hole.
void Controller::format_byte()
{
    const bool mfm = encoding() == Encoding::MFM;
    const detail::TrackLayout& lay = detail::layout(mfm);
    const std::uint32_t length = detail::sector_length(s_.command[2]);
    const std::uint32_t gap3 = s_.command[4] ? s_.command[4] : 256;  // KT format_GPL_all
    const std::uint32_t id_mark = lay.sync + lay.marks;
    const std::uint32_t data_sync = id_mark + 7 + lay.gap2;
    const std::uint32_t data_mark = data_sync + id_mark;
    const std::uint32_t data_end = data_mark + 1 + length;  // first CRC byte
    const std::uint32_t sector = data_end + 2 + gap3;
    const std::uint32_t preamble = lay.gap4a + id_mark + 1 + lay.gap1;

    std::uint8_t value = lay.gap_byte;
    Write kind = Write::Data;
    const std::uint32_t i = s_.index++;

    const auto end = [this] {
        if (lines(s_.unit, s_.now).fault) {
            finish(kAbnormal | kEquipment);
        } else if (s_.overrun) {
            s_.st1 |= kOverRun;
            finish(kAbnormal);
        } else {
            finish(0);
        }
    };
    if (i < preamble) {
        if (i >= lay.gap4a && i < lay.gap4a + lay.sync) {
            value = 0;
        } else if (i >= lay.gap4a + lay.sync && i < lay.gap4a + id_mark) {
            value = 0xC2;
            kind = Write::MarkC2;
        } else if (i == lay.gap4a + id_mark) {
            value = 0xFC;
            if (!mfm)
                kind = Write::MarkFM;
        }
    } else if ((i - preamble) / sector < s_.sectors) {
        const std::uint32_t j = (i - preamble) % sector;
        if (j == 0 && !lines(s_.unit, s_.now).ready) {
            finish(kAbnormal | kNotReady);
            return;
        }
        if (j < lay.sync || (j >= data_sync && j < data_sync + lay.sync)) {
            value = 0;
        } else if (j < id_mark || (j >= data_sync + lay.sync && j < data_mark)) {
            value = 0xA1;
            kind = Write::MarkA1;
        } else if (j == id_mark || j == data_mark) {
            value = j == id_mark ? 0xFE : 0xFB;
            if (!mfm)
                kind = Write::MarkFM;
            s_.crc = detail::crc_byte(detail::crc_sync(mfm), value);
            if (j == id_mark && !s_.overrun)
                want();  // C; then H, R and N, each one byte ahead
        } else if (j <= id_mark + 4) {
            if (s_.wanted) {
                s_.overrun = 1;
                s_.wanted = 0;
            }
            value = s_.data_register;
            s_.held = 0;
            s_.crc = detail::crc_byte(s_.crc, value);
            if (j < id_mark + 4 && !s_.overrun)
                want();
        } else if (j == id_mark + 5 || j == data_end) {
            value = static_cast<std::uint8_t>(s_.crc >> 8);
        } else if (j == id_mark + 6 || j == data_end + 1) {
            value = static_cast<std::uint8_t>(s_.crc);
        } else if (j > data_mark && j < data_end) {
            value = s_.command[5];
            s_.crc = detail::crc_byte(s_.crc, value);
        } else if (j >= data_end + 2 && s_.overrun) {
            end();  // as a write: the sector is completed first
            return;
        }
    } else if (s_.now >= s_.search_end || s_.overrun) {
        end();  // 6128 P48: past the hole only when the sectors need it
        return;
    }
    const Cell cell = write_cell(s_.position, value, kind);
    s_.position = cell.end;
    s_.exec_at = cell.end;
}

// --- Data register --------------------------------------------------------

void Controller::offer(std::uint8_t value, bool last)
{
    s_.data_register = value;
    s_.offered = 1;
    s_.last_byte = last;
    s_.deadline = s_.now + kOverrunMfm * (encoding() == Encoding::MFM ? 1 : 2);
    s_.irq = s_.non_dma;
}

void Controller::want()
{
    s_.wanted = 1;
    s_.held = 0;
    s_.irq = s_.non_dma;
}

void Controller::supply(std::uint8_t value)
{
    s_.data_register = value;
    s_.wanted = 0;
    s_.held = 1;
    s_.deadline = kNever;
}

void Controller::overrun_timeout()
{
    s_.deadline = kNever;
    if (s_.offered) {
        // The 765A does not report an overrun on the last byte of a sector;
        // the 765B does (NEC87 5-7).
        if (s_.last_byte && chip_ == Chip::UPD765A)
            return;
        s_.offered = 0;
    } else if (!s_.wanted || (chip_ == Chip::UPD765A && s_.command[5] == 0 && s_.command[8] == 1)) {
        return;  // a write of one byte: it is the final one, write_byte() takes the register
    }
    s_.wanted = 0;
    s_.overrun = 1;
    s_.irq = 0;
}

// --- The bus, guarded -----------------------------------------------------

DriveLines Controller::lines(unsigned unit, Clock at) { return bus_->lines(unit, at); }

Cell Controller::read_cell(Clock at)
{
    Cell cell = bus_->read(s_.unit, s_.head, encoding(), at);
    if (cell.start < at || cell.start - at > kMaxCellWait)
        cell.start = at;
    if (cell.end <= cell.start || cell.end - cell.start > kMaxCell)
        cell.end = cell.start + 1;
    return cell;
}

Cell Controller::write_cell(Clock at, std::uint8_t value, Write kind)
{
    Cell cell = bus_->write(s_.unit, s_.head, encoding(), at, value, kind);
    if (cell.start < at || cell.start - at > kMaxCellWait)
        cell.start = at;
    if (cell.end <= cell.start || cell.end - cell.start > kMaxCell)
        cell.end = cell.start + 1;
    return cell;
}

Clock Controller::next_index(Clock after)
{
    const Clock t = bus_->next_index(s_.unit, after);
    return (t <= after || t - after > kMaxIndexWait) ? after + kAssumedTurn : t;
}

bool Controller::next_mark(Clock from, Clock until, Mark& out)
{
    return from < until && bus_->next_mark(s_.unit, s_.head, encoding(), from, until, out) &&
           out.sync >= from && out.sync < until && out.end > out.sync &&
           out.end - out.sync <= kMaxMark;
}

// --- State ----------------------------------------------------------------

template <class Archive>
void Controller::fields(Archive& a, State& s)
{
    a(s.now);
    a(s.rqm_at);
    a(s.exec_at);
    a(s.deadline);
    a(s.unload_at);
    a(s.poll_at);
    a(s.search_end);
    a(s.position);
    a(s.cell_length);
    a(s.index);
    a(s.crc);
    a(s.sectors);
    a(s.sector_count);
    a(s.phase);
    a(s.step);
    a(s.command);
    a(s.command_have);
    a(s.command_need);
    a(s.result);
    a(s.result_length);
    a(s.result_pos);
    a(s.data_register);
    a(s.irq);
    a(s.step_rate);
    a(s.head_unload);
    a(s.head_load);
    a(s.non_dma);
    a(s.unit);
    a(s.head);
    a(s.st1);
    a(s.st2);
    a(s.idr);
    a(s.field_id);
    a(s.last_h);
    a(s.last_n);
    a(s.loaded_unit);
    a(s.terminal);
    a(s.overrun);
    a(s.offered);
    a(s.wanted);
    a(s.last_byte);
    a(s.seen_id);
    a(s.wrong_mark);
    a(s.cur);
    a(s.deleted);
    a(s.compare);
    a(s.ready_mask);
    a(s.busy_mask);
    a(s.sense_unit);
    for (Seek& k : s.seek) {
        a(k.at);
        a(k.stage);
        a(k.recalibrate);
        a(k.ncn);
        a(k.head);
        a(k.count);
        a(k.pcn);
        a(k.cause);
        a(k.cause_st0);
        a(k.cause_pcn);
    }
    a(s.held);
    a(s.result_read_at);
    a(s.shift_carry);
    a(s.status_at);
}

// Every value that indexes, selects or times something.
bool Controller::valid(const State& s)
{
    if (s.now > kTimeLimit)
        return false;
    const auto near = [&s](Clock t) { return t <= s.now + kMaxAhead; };
    const auto timer = [&](Clock t) { return t == kNever || (t >= s.now && near(t)); };
    const Phase phase = static_cast<Phase>(s.phase);
    if (s.phase > 3 || s.step > kNoField || !near(s.rqm_at) || !near(s.poll_at) ||
        s.search_end > s.now + 2 * kMaxIndexWait || !near(s.position) || !near(s.status_at) || !timer(s.deadline) || !timer(s.unload_at))
        return false;
    if (phase == Phase::Execution ? (s.exec_at == kNever || !timer(s.exec_at)) : s.exec_at != kNever)
        return false;
    if (s.cell_length == 0 || s.cell_length > kMaxCell || s.index >= (1u << 24) ||
        s.sectors > 256)
        return false;
    if (s.command_have > s.command.size() || s.command_need > s.command.size() ||
        (phase == Phase::Command && s.command_have >= s.command_need))
        return false;
    if (s.result_length > s.result.size() || s.result_pos > s.result_length ||
        (phase == Phase::Result && s.result_pos >= s.result_length))
        return false;
    if (s.irq > 1 || s.step_rate > 15 || s.head_unload > 15 || s.head_load > 127 ||
        s.non_dma > 1 || s.unit > 3 || s.head > 1 || (s.loaded_unit > 3 && s.loaded_unit != 0xFF))
        return false;
    if (s.terminal > 1 || s.overrun > 1 || s.offered > 1 || s.wanted > 1 || s.last_byte > 1 ||
        s.seen_id > 1 || s.wrong_mark > 1 || s.deleted > 1 || s.compare > 2 || s.ready_mask > 15 ||
        s.busy_mask > 15 || s.sense_unit > 4 || s.held > 1 || s.shift_carry > 1)
        return false;
    if (s.result_read_at != kNever && s.result_read_at > s.now)
        return false;
    for (const Seek& k : s.seek) {
        if (k.stage > 2 || k.recalibrate > 1 || k.head > 1 || k.cause > 1)
            return false;
        if (k.stage && (k.at == kNever || !timer(k.at)))
            return false;
    }
    return true;
}

void Controller::save(std::uint8_t (&out)[kStateSize]) const
{
    detail::Writer w;
    w.tag("F7CT");
    w(std::uint16_t{1});
    w(static_cast<std::uint16_t>(kStateSize));
    State s = s_;
    fields(w, s);
    static_assert(kStateSize >= 256);
    w.bytes.resize(kStateSize, 0);
    std::copy(w.bytes.begin(), w.bytes.end(), out);
}

bool Controller::load(const std::uint8_t* data, std::size_t size)
{
    if (!data || size != kStateSize)
        return false;
    detail::Reader r(data, size);
    std::uint16_t version = 0, length = 0;
    const bool tag = r.tag("F7CT");
    r(version);
    r(length);
    if (!tag || version != 1 || length != kStateSize)
        return false;
    State s;
    fields(r, s);
    if (!r.ok)
        return false;
    while (r.left()) {
        std::uint8_t pad = 0;
        r(pad);
        if (pad != 0)
            return false;
    }
    if (!valid(s))
        return false;
    s_ = s;
    return true;
}

// Only the stored times move: nothing runs, so the bus is not touched and the
// controller and the drives can be rebased in either order.
void Controller::rebase(Clock old_now, Clock new_now)
{
    old_now = std::max(std::min(old_now, kTimeLimit), s_.now);
    new_now = std::min(new_now, kTimeLimit);
    // A past instant: forgotten when it no longer shows, or when it does not fit
    // on the new clock.
    if (s_.result_read_at != kNever) {
        const Clock age = old_now - s_.result_read_at;
        s_.result_read_at =
            age < kRqmResultByte && age <= new_now ? new_now - age : kNever;
    }
    // The drive poll keeps its phase even where the shift would put it before 0.
    if (old_now > new_now && s_.poll_at < old_now - new_now)
        s_.poll_at = (kPollPeriod - (old_now - new_now - s_.poll_at) % kPollPeriod) % kPollPeriod;
    else
        detail::shift_time(s_.poll_at, old_now, new_now);
    for (Clock* t : {&s_.now, &s_.rqm_at, &s_.exec_at, &s_.deadline, &s_.unload_at,
                     &s_.search_end, &s_.position, &s_.status_at})
        detail::shift_time(*t, old_now, new_now);
    for (Seek& seek : s_.seek)
        detail::shift_time(seek.at, old_now, new_now);
}

}  // namespace upd765
