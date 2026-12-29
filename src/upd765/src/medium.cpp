// SPDX-License-Identifier: GPL-3.0-or-later
// Track and Disk.

#include "upd765/medium.h"

#include <algorithm>

#include "build.h"
#include "le.h"

namespace upd765 {
namespace {

constexpr std::size_t kMaxState = 64u * 1024 * 1024;  // our choice: bounds a hostile state

}  // namespace

TrackByte Track::at(std::uint32_t i) const
{
    return bytes_.empty() ? TrackByte{} : bytes_[i % bytes_.size()];
}

const Track::Region* Track::region_at(std::uint32_t i) const
{
    const std::uint32_t length = size();
    for (const Region& g : regions_) {
        const std::uint32_t d = (i + length - g.start) % length;
        if (d < g.count * g.unit && d % g.unit == 0)
            return &g;
    }
    return nullptr;
}

std::uint8_t Track::value_for_read(std::uint32_t i, std::uint32_t pass) const
{
    if (bytes_.empty())
        return 0;
    i %= size();
    const Region* g = region_at(i);
    if (!g)
        return bytes_[i].value;
    if (!g->data.empty()) {  // the copies come in turn (EDSKX, SAM)
        const std::uint32_t copies = static_cast<std::uint32_t>(g->data.size()) / g->stride;
        return g->data[(pass % copies) * g->stride + (i + size() - g->start) % size() / g->unit];
    }
    // A weak byte: a fixed mix of where it is and which pass (our choice).
    std::uint32_t x = i * 0x9E3779B1u ^ (pass + 1) * 0xC2B2AE35u;
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    x *= 0x846CA68Bu;
    return static_cast<std::uint8_t>(x >> 24);
}

std::uint32_t Track::alternatives_at(std::uint32_t i) const
{
    const Region* g = bytes_.empty() ? nullptr : region_at(i % size());
    if (!g)
        return 0;
    return g->data.empty() ? 256 : static_cast<std::uint32_t>(g->data.size()) / g->stride;
}

bool Track::varying(std::uint32_t i, std::uint32_t& first) const
{
    const Region* g = bytes_.empty() ? nullptr : region_at(i % size());
    if (g)
        first = g->start;
    return g != nullptr;
}

void Track::put(std::uint32_t i, std::uint8_t value, std::uint8_t flags)
{
    if (bytes_.empty())
        return;
    i %= size();
    // The whole region is forgotten: a write lays down a whole field (our choice).
    while (const Region* g = region_at(i)) {
        for (std::uint32_t k = 0; k < g->count; ++k)
            bytes_[(g->start + k * g->unit) % size()].flags &= static_cast<std::uint8_t>(~kWeak);
        regions_.erase(regions_.begin() + (g - regions_.data()));
    }
    bytes_[i] = {value, static_cast<std::uint8_t>((flags | kWritten) & ~kWeak)};
}

void Track::reset(std::uint32_t bytes, std::uint8_t fill)
{
    bytes_.assign(std::min(bytes, kMaxBytes), TrackByte{fill, kWritten});
    regions_.clear();
}

std::vector<Sector> Track::sectors() const
{
    std::vector<Sector> found;
    const std::uint32_t length = size();
    for (std::uint32_t i = 0; i < length; ++i) {
        std::uint8_t value = 0;
        bool mfm = true;
        if (!detail::mark_at(*this, i, true, value)) {
            mfm = false;
            if (!detail::mark_at(*this, i, false, value))
                continue;
        }
        if (value != 0xFE)
            continue;
        const std::uint32_t unit = mfm ? 1 : 2;
        const std::uint32_t syncs = detail::layout(mfm).marks;
        std::uint16_t crc = detail::crc_byte(detail::crc_sync(mfm), 0xFE);
        std::uint32_t pos = i + (syncs + 1) * unit;
        std::uint8_t field[6];
        for (std::uint8_t& b : field) {
            b = at(pos).value;
            crc = detail::crc_byte(crc, b);
            pos += unit;
        }
        Sector s;
        s.id = {field[0], field[1], field[2], field[3]};
        s.id_crc_ok = crc == 0;
        s.id_offset = i;

        const std::uint32_t open = mfm ? detail::kMarkOpenMfm : detail::kMarkOpenFm;
        const std::uint32_t close = mfm ? detail::kMarkCloseMfm : detail::kMarkCloseFm;
        // Every unit: an FM field written later need not be in step with its ID.
        for (std::uint32_t p = pos + open * unit; p <= pos + close * unit; ++p) {
            std::uint8_t mark = 0;
            if (!detail::mark_at(*this, p, mfm, mark))
                continue;
            if (mark != 0xFB && mark != 0xF8)
                break;
            s.has_data = true;
            s.deleted = mark == 0xF8;
            std::uint32_t q = p + (syncs + 1) * unit;
            s.data_offset = q % length;
            const std::uint32_t bytes =
                std::min(detail::sector_length(s.id.n), length / unit);
            std::uint16_t data_crc = detail::crc_byte(detail::crc_sync(mfm), mark);
            s.data.resize(bytes);
            for (std::uint8_t& b : s.data) {
                b = at(q).value;
                data_crc = detail::crc_byte(data_crc, b);
                q += unit;
            }
            data_crc = detail::crc_byte(data_crc, at(q).value);
            data_crc = detail::crc_byte(data_crc, at(q + unit).value);
            s.data_crc_ok = data_crc == 0 && bytes == detail::sector_length(s.id.n);
            for (std::uint32_t k = 0; k < bytes && !s.weak; ++k)
                s.weak = region_at((s.data_offset + k * unit) % length) != nullptr;
            break;
        }
        found.push_back(std::move(s));
    }
    return found;
}

Disk::Disk(unsigned cylinders, unsigned heads)
    : cylinders_(std::clamp(cylinders, 1u, kMaxCylinders)),
      heads_(std::clamp(heads, 1u, kMaxHeads)),
      tracks_(cylinders_ * heads_)
{
}

Disk Disk::formatted(const Layout& layout)
{
    Disk disk(layout.cylinders, layout.heads);
    const bool mfm = layout.encoding == Encoding::MFM;
    const std::uint32_t length = detail::sector_length(layout.n);
    for (unsigned c = 0; c < disk.cylinders_; ++c) {
        for (unsigned h = 0; h < disk.heads_; ++h) {
            detail::TrackBuilder b(mfm);
            b.preamble(true);
            for (unsigned i = 0; i < std::min(layout.sectors, 255u) && !b.overflowed; ++i) {
                b.mark(0xFE);
                b.byte(static_cast<std::uint8_t>(c));
                b.byte(static_cast<std::uint8_t>(h));
                b.byte(static_cast<std::uint8_t>(layout.first_id + i));
                b.byte(static_cast<std::uint8_t>(layout.n));
                b.crc(false);
                b.gap(detail::layout(mfm).gap2);
                b.mark(0xFB);
                b.fill(length, layout.filler);
                b.crc(false);
                b.gap(std::min(layout.gap3, 256u));
            }
            while (b.units() + b.unit() <= Track::kNominalBytes)
                b.gap(1);
            disk.tracks_[c * disk.heads_ + h].bytes_ = std::move(b.out);
        }
    }
    return disk;
}

const Track* Disk::track(unsigned cylinder, unsigned head) const
{
    if (cylinder >= cylinders_ || head >= heads_)
        return nullptr;
    return &tracks_[cylinder * heads_ + head];
}

Track& Disk::edit(unsigned cylinder, unsigned head)
{
    cylinder = std::min(cylinder, kMaxCylinders - 1);
    head = std::min(head, heads_ - 1);
    if (cylinder >= cylinders_) {
        cylinders_ = cylinder + 1;
        tracks_.resize(cylinders_ * heads_);
    }
    modified_ = true;
    return tracks_[cylinder * heads_ + head];
}

std::vector<std::uint8_t> Disk::save_state() const
{
    detail::Writer w;
    w.tag("F7DK");
    // Version 2 only where there is something version 1 cannot hold.
    bool extended = offset_info_;
    for (const Track& t : tracks_)
        extended = extended || !t.regions_.empty() || !t.source_.offsets.empty();
    w(static_cast<std::uint16_t>(extended ? 2 : 1));
    w(static_cast<std::uint8_t>(cylinders_));
    w(static_cast<std::uint8_t>(heads_));
    w(static_cast<std::uint8_t>(write_protected));
    w(static_cast<std::uint8_t>(modified_));
    w(static_cast<std::uint8_t>(format_));
    if (extended)
        w(static_cast<std::uint8_t>(offset_info_));
    w(static_cast<std::uint32_t>(header_.size()));
    w.blob(header_.data(), header_.size());
    for (const Track& t : tracks_) {
        w(t.size());
        for (const TrackByte b : t.bytes_) {
            w(b.value);
            w(b.flags);
        }
        w(static_cast<std::uint32_t>(t.source_.block.size()));
        w.blob(t.source_.block.data(), t.source_.block.size());
        w(static_cast<std::uint32_t>(t.source_.entries.size()));
        for (const Track::Source::Entry& e : t.source_.entries) {
            w(e.data_offset);
            w(e.data_length);
            w(e.id_position);
        }
        if (!extended)
            continue;
        w(static_cast<std::uint16_t>(t.source_.offsets.size()));
        for (const std::uint16_t o : t.source_.offsets)
            w(o);
        w(static_cast<std::uint16_t>(t.regions_.size()));
        for (const Track::Region& g : t.regions_) {
            w(g.start);
            w(g.count);
            w(g.unit);
            w(g.stride);
            w(static_cast<std::uint32_t>(g.data.size()));
            w.blob(g.data.data(), g.data.size());
        }
    }
    return std::move(w.bytes);
}

// Every count is checked against what is left before anything is allocated.
std::optional<Disk> Disk::load_state(const std::uint8_t* data, std::size_t size)
{
    if (!data || size > kMaxState)
        return std::nullopt;
    detail::Reader r(data, size);
    std::uint16_t version = 0;
    std::uint8_t cylinders = 0, heads = 0, protect = 0, modified = 0, format = 0, offset_info = 0;
    std::uint32_t header = 0;
    const bool tag = r.tag("F7DK");
    r(version);
    r(cylinders);
    r(heads);
    r(protect);
    r(modified);
    r(format);
    if (version == 2)
        r(offset_info);
    r(header);
    if (!tag || !r.ok || version < 1 || version > 2 || offset_info > 1 || cylinders < 1 || cylinders > kMaxCylinders || heads < 1 ||
        heads > kMaxHeads || protect > 1 || modified > 1 || format > 2 ||
        (header != 0 && header != 256))
        return std::nullopt;
    Disk disk(cylinders, heads);
    disk.write_protected = protect != 0;
    disk.modified_ = modified != 0;
    disk.format_ = static_cast<Format>(format);
    disk.offset_info_ = offset_info != 0;
    const std::uint8_t* p = r.blob(header);
    if (!p)
        return std::nullopt;
    disk.header_.assign(p, p + header);
    for (Track& t : disk.tracks_) {
        std::uint32_t bytes = 0, block = 0, entries = 0;
        r(bytes);
        if (bytes > Track::kMaxBytes || std::size_t{bytes} * 2 > r.left())
            return std::nullopt;
        t.bytes_.resize(bytes);
        for (TrackByte& b : t.bytes_) {
            r(b.value);
            r(b.flags);
        }
        r(block);
        p = r.blob(block);
        if (!p || (block != 0 && block < 256))
            return std::nullopt;
        t.source_.block.assign(p, p + block);
        r(entries);
        if (entries > 255 || (entries && 0x18u + 8 * entries > block) ||
            std::size_t{entries} * 12 > r.left())
            return std::nullopt;
        t.source_.entries.resize(entries);
        for (Track::Source::Entry& e : t.source_.entries) {
            r(e.data_offset);
            r(e.data_length);
            r(e.id_position);
            if (e.data_offset > block || e.data_length > block - e.data_offset ||
                e.id_position >= Track::kMaxBytes)
                return std::nullopt;
        }
        if (version < 2)
            continue;
        std::uint16_t offsets = 0, regions = 0;
        r(offsets);
        if (offsets > 256 || std::size_t{offsets} * 2 > r.left())
            return std::nullopt;
        t.source_.offsets.resize(offsets);
        for (std::uint16_t& o : t.source_.offsets)
            r(o);
        r(regions);
        if (regions > 256)
            return std::nullopt;
        t.regions_.resize(regions);
        for (Track::Region& g : t.regions_) {
            std::uint32_t length = 0;
            r(g.start);
            r(g.count);
            r(g.unit);
            r(g.stride);
            r(length);
            if ((g.unit != 1 && g.unit != 2) || g.start >= bytes || g.count > bytes / g.unit ||
                (length != 0 && (g.stride < g.count || g.stride == 0 || length % g.stride != 0)))
                return std::nullopt;
            p = r.blob(length);
            if (!p)
                return std::nullopt;
            g.data.assign(p, p + length);
        }
    }
    if (!r.ok || r.left() != 0)
        return std::nullopt;
    return disk;
}

}  // namespace upd765
