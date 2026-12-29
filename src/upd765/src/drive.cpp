// SPDX-License-Identifier: GPL-3.0-or-later
// Drive and DriveSet. The disk's angle runs while the motor is on; byte i of a
// track of L units lies under the head from i*turn/L to (i+1)*turn/L, so a
// longer track has shorter cells.

#include "upd765/drive.h"

#include <algorithm>

#include "build.h"
#include "le.h"

namespace upd765 {
namespace {

constexpr Clock kEmptyCell = 128;  // time per byte where no disk turns (our choice)

// The first unit that starts at or after `at`, where the disk is at `angle`.
struct Place {
    std::uint64_t unit;  // counted from the index before `at`; may run past the track
    Clock at, angle;
    // When unit `u`, not before the first one, starts.
    Clock start(std::uint64_t u, Clock turn, std::uint32_t length) const
    {
        return detail::add_time(at, u * turn / length - angle);
    }
};
Place place(std::uint32_t length, Clock turn, Clock angle, Clock at)
{
    return {(angle * length + turn - 1) / turn, at, angle};
}

}  // namespace

Drive::Drive(DriveProfile profile) : profile_(profile)
{
    profile_.rpm = std::max(profile_.rpm, 1u);
    // Bounds that keep the sums on a Clock from wrapping (our choice).
    profile_.clock_hz = std::clamp<Clock>(profile_.clock_hz, 1000, Clock{1} << 32);
    profile_.ready_index_pulses = std::min(profile_.ready_index_pulses, 1000u);
}

Clock Drive::turn() const { return std::max<Clock>(60 * profile_.clock_hz / profile_.rpm, 1); }

Clock Drive::angle(Clock at) const
{
    if (!motor_ || at < angle_ref_)
        return angle_base_;
    return (angle_base_ + (at - angle_ref_) % turn()) % turn();
}

// Running time until the READY index pulse, starting at this angle (6128 P50).
Clock Drive::spin_needed(Clock from_angle) const
{
    if (!profile_.ready_index_pulses)
        return 0;
    return turn() - from_angle + (profile_.ready_index_pulses - 1) * turn();
}

std::optional<Disk> Drive::insert(Disk disk, Clock now)
{
    std::optional<Disk> old = eject(now);
    disk_ = std::move(disk);
    if (motor_)
        spin_left_ = spin_needed(angle_base_);
    return old;
}

std::optional<Disk> Drive::eject(Clock now)
{
    now = std::min(now, kTimeLimit);
    if (motor_) {
        angle_base_ = angle(now);
        angle_ref_ = now;
    }
    spin_left_ = kNever;
    off_at_ = kNever;
    passes_ = {};
    evictions_ = 0;
    std::optional<Disk> old = std::move(disk_);
    disk_.reset();
    return old;
}

void Drive::set_motor(bool on, Clock now)
{
    if (on == motor_)
        return;
    now = std::min(now, kTimeLimit);
    if (on) {
        // A short cut keeps READY and the count of index pulses (6128 P50).
        const bool kept = off_at_ != kNever && now - off_at_ <= profile_.motor_cut_grace;
        if (!kept)
            spin_left_ = disk_ ? spin_needed(angle_base_) : kNever;
        angle_ref_ = now;
        off_at_ = kNever;
    } else {
        const Clock run = now > angle_ref_ ? now - angle_ref_ : 0;
        angle_base_ = angle(now);
        if (spin_left_ != kNever)
            spin_left_ -= std::min(spin_left_, run);
        off_at_ = now;
    }
    motor_ = on;
}

DriveLines Drive::lines(Clock at) const
{
    DriveLines l;
    l.track0 = cylinder_ == 0;
    if (!disk_)
        return l;
    l.write_protected = disk_->write_protected;
    l.two_side = disk_->heads() == 2 && profile_.heads == 2;
    if (motor_)
        l.ready = spin_left_ != kNever && at >= angle_ref_ && at - angle_ref_ >= spin_left_;
    else
        l.ready = off_at_ != kNever && spin_left_ == 0 && at >= off_at_ &&
                  at - off_at_ <= profile_.motor_cut_grace;
    return l;
}

void Drive::step(bool inward)
{
    if (inward && cylinder_ < profile_.last_cylinder)
        ++cylinder_;
    else if (!inward && cylinder_ > 0)
        --cylinder_;
}

Clock Drive::next_index(Clock after) const
{
    if (!motor_ || !disk_)
        return kNever;
    return detail::add_time(after, turn() - angle(after));
}

const Track* Drive::track_under(unsigned head) const
{
    if (!disk_ || head >= profile_.heads)
        return nullptr;
    if (profile_.one_sided_disk_ignores_head && disk_->heads() == 1)
        head = 0;
    return disk_->track(cylinder_, head);
}

bool Drive::next_mark(unsigned head, Encoding encoding, Clock from, Clock until, Mark& out) const
{
    const Track* t = track_under(head);
    if (!motor_ || !t || !t->size())
        return false;
    const bool mfm = encoding == Encoding::MFM;
    const std::uint32_t length = t->size();
    Place p = place(length, turn(), angle(from), from);
    for (std::uint32_t n = 0; n < 3 * length; ++n, ++p.unit) {
        const Clock start = p.start(p.unit, turn(), length);
        if (start >= until)
            break;
        std::uint8_t value = 0;
        if (detail::mark_at(*t, static_cast<std::uint32_t>(p.unit % length), mfm, value)) {
            out = {start, p.start(p.unit + (mfm ? 4 : 2), turn(), length), value};
            return true;
        }
    }
    return false;
}

// The number of this read of a varying region, from 0. It goes up each time the
// region's first byte comes by.
std::uint32_t Drive::pass_of(unsigned head, std::uint32_t first, bool starting)
{
    Pass key{static_cast<std::uint8_t>(cylinder_), static_cast<std::uint8_t>(head),
             static_cast<std::uint16_t>(first), 0};
    std::size_t i = 0;
    while (i < passes_.size() &&
           !(passes_[i].count && passes_[i].cylinder == key.cylinder &&
             passes_[i].head == key.head && passes_[i].position == key.position))
        ++i;
    if (i < passes_.size())
        key.count = passes_[i].count;
    if (starting) {
        if (i == passes_.size()) {
            if (passes_.back().count)
                ++evictions_;
            // Its count may have been dropped. Starting at 0 again would give the
            // same copy for ever to a program that reads more than eight such
            // sectors in turn: start where the number of drops says (our choice).
            if (evictions_) {
                std::uint32_t x = key.position * 0x9E3779B1u ^
                                  (key.cylinder * 2u + key.head) * 0x85EBCA6Bu ^
                                  evictions_ * 0xC2B2AE35u;
                x ^= x >> 16;
                x *= 0x7FEB352Du;
                key.count = x >> 8;
            }
        }
        ++key.count;
        for (std::size_t k = std::min(i, passes_.size() - 1); k > 0; --k)
            passes_[k] = passes_[k - 1];
        passes_[0] = key;
    }
    return key.count ? key.count - 1 : 0;
}

Cell Drive::read(unsigned head, Encoding encoding, Clock at)
{
    const bool mfm = encoding == Encoding::MFM;
    const unsigned units = mfm ? 1 : 2;
    const Track* t = track_under(head);
    if (!motor_ || !t || !t->size())
        return {at, detail::add_time(at, kEmptyCell * units), 0};
    const std::uint32_t length = t->size();
    Place p = place(length, turn(), angle(at), at);
    if (!mfm && (t->at(static_cast<std::uint32_t>(p.unit % length)).flags & kFmTail))
        ++p.unit;
    const std::uint32_t i = static_cast<std::uint32_t>(p.unit % length);
    std::uint32_t first = 0, pass = 0;
    const unsigned side = disk_->heads() == 1 ? 0 : head;
    if (t->varying(i, first))
        pass = pass_of(side, first, i == first);
    return {p.start(p.unit, turn(), length), p.start(p.unit + units, turn(), length),
            t->value_for_read(i, pass)};
}

Cell Drive::write(unsigned head, Encoding encoding, Clock at, std::uint8_t value, Write kind)
{
    const bool mfm = encoding == Encoding::MFM;
    const unsigned units = mfm ? 1 : 2;
    if (!motor_ || !disk_ || head >= profile_.heads)
        return {at, detail::add_time(at, kEmptyCell * units), value};
    if (profile_.one_sided_disk_ignores_head && disk_->heads() == 1)
        head = 0;
    const Track* before = head < disk_->heads() ? disk_->track(cylinder_, head) : nullptr;
    const std::uint32_t length = before && before->size() ? before->size() : Track::kNominalBytes;
    Place p = place(length, turn(), angle(at), at);
    const Cell cell{p.start(p.unit, turn(), length), p.start(p.unit + units, turn(), length),
                    value};
    if (disk_->write_protected || head >= disk_->heads())
        return cell;
    Track& t = disk_->edit(cylinder_, head);
    if (!t.size())
        t.reset(Track::kNominalBytes, 0);
    const std::uint32_t i = static_cast<std::uint32_t>(p.unit % length);
    const std::uint8_t mark = kind == Write::Data ? 0 : kMark;
    if (mfm) {
        t.put(i, value, mark);
    } else {
        t.put(i, value, static_cast<std::uint8_t>(mark | kFm));
        t.put(i + 1, 0, static_cast<std::uint8_t>(mark | kFmTail));
    }
    return cell;
}

// --- State ----------------------------------------------------------------

void Drive::save(std::uint8_t (&out)[kStateSize]) const
{
    detail::Writer w;
    w.tag("F7DR");
    w(std::uint16_t{1});
    w(static_cast<std::uint16_t>(kStateSize));
    w(static_cast<std::uint8_t>(motor_));
    w(angle_ref_);
    w(angle_base_);
    w(off_at_);
    w(spin_left_);
    w(static_cast<std::uint32_t>(cylinder_));
    for (const Pass& q : passes_) {
        w(q.cylinder);
        w(q.head);
        w(q.position);
        w(q.count);
    }
    w(evictions_);
    static_assert(45 + 8 * 8 + 4 <= kStateSize);
    w.bytes.resize(kStateSize, 0);
    std::copy(w.bytes.begin(), w.bytes.end(), out);
}

bool Drive::load(const std::uint8_t* data, std::size_t size)
{
    if (!data || size != kStateSize)
        return false;
    detail::Reader r(data, size);
    std::uint16_t version = 0, length = 0;
    std::uint8_t motor = 0;
    Clock ref = 0, base = 0, off = 0, spin = 0;
    std::uint32_t cylinder = 0;
    const bool tag = r.tag("F7DR");
    r(version);
    r(length);
    r(motor);
    r(ref);
    r(base);
    r(off);
    r(spin);
    r(cylinder);
    std::array<Pass, 8> passes{};
    bool passes_ok = true;
    for (Pass& q : passes) {
        r(q.cylinder);
        r(q.head);
        r(q.position);
        r(q.count);
        passes_ok = passes_ok && q.cylinder < Disk::kMaxCylinders && q.head < 2 &&
                    q.position < Track::kMaxBytes;
    }
    std::uint32_t evictions = 0;
    r(evictions);
    while (r.left()) {
        std::uint8_t pad = 0;
        r(pad);
        if (pad != 0)
            return false;
    }
    if (!tag || !r.ok || version != 1 || length != kStateSize || motor > 1 || ref > kTimeLimit ||
        base >= turn() || (off != kNever && off > kTimeLimit) ||
        (spin != kNever && spin > kTimeLimit) ||
        cylinder > profile_.last_cylinder || !passes_ok)
        return false;
    motor_ = motor != 0;
    angle_ref_ = ref;
    angle_base_ = base;
    off_at_ = off;
    spin_left_ = spin;
    cylinder_ = cylinder;
    passes_ = passes;
    evictions_ = evictions;
    return true;
}

void Drive::rebase(Clock old_now, Clock new_now)
{
    old_now = std::min(old_now, kTimeLimit);
    new_now = std::min(new_now, kTimeLimit);
    if (motor_) {
        const Clock run = old_now > angle_ref_ ? old_now - angle_ref_ : 0;
        angle_base_ = angle(old_now);
        if (spin_left_ != kNever)
            spin_left_ -= std::min(spin_left_, run);
        angle_ref_ = new_now;
    } else if (off_at_ != kNever) {
        const Clock age = old_now > off_at_ ? old_now - off_at_ : 0;
        off_at_ = age > profile_.motor_cut_grace ? kNever : new_now - std::min(new_now, age);
    }
}

// --- DriveSet -------------------------------------------------------------

DriveLines DriveSet::lines(unsigned unit, Clock at)
{
    const Drive* d = units_[unit & 3];
    return d ? d->lines(at) : DriveLines{};
}

void DriveSet::step(unsigned unit, bool inward, Clock)
{
    if (Drive* d = units_[unit & 3])
        d->step(inward);
}

void DriveSet::head_load(unsigned, bool, Clock) {}  // the drives have no head load solenoid

Clock DriveSet::next_index(unsigned unit, Clock after)
{
    const Drive* d = units_[unit & 3];
    return d ? d->next_index(after) : kNever;
}

bool DriveSet::next_mark(unsigned unit, unsigned head, Encoding encoding, Clock from, Clock until,
                         Mark& out)
{
    const Drive* d = units_[unit & 3];
    return d && d->next_mark(head, encoding, from, until, out);
}

Cell DriveSet::read(unsigned unit, unsigned head, Encoding encoding, Clock at)
{
    if (Drive* d = units_[unit & 3])
        return d->read(head, encoding, at);
    return {at, detail::add_time(at, kEmptyCell), 0};
}

Cell DriveSet::write(unsigned unit, unsigned head, Encoding encoding, Clock at,
                     std::uint8_t value, Write kind)
{
    if (Drive* d = units_[unit & 3])
        return d->write(head, encoding, at, value, kind);
    return {at, detail::add_time(at, kEmptyCell), value};
}

}  // namespace upd765
