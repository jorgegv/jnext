// SPDX-License-Identifier: GPL-3.0-or-later
// A DriveBus of its own, independent of the library's medium and drive layers:
// four units, tracks of bytes turning once per 800,000 clocks (300 rpm at
// 4 MHz), and counters of what the controller did with them.
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <vector>

#include "upd765/bus.h"

namespace fake {

using upd765::Cell;
using upd765::Clock;
using upd765::DriveLines;
using upd765::Encoding;
using upd765::Mark;
using upd765::Write;

constexpr Clock kTurn = 800'000;

// The disk CRC written out from its polynomial, x^16 + x^12 + x^5 + 1.
inline std::uint16_t crc(std::uint16_t c, std::uint8_t v)
{
    for (int i = 7; i >= 0; --i) {
        const bool top = ((c >> 15) ^ (v >> i)) & 1;
        c = static_cast<std::uint16_t>(c << 1);
        if (top)
            c ^= 0x1021;
    }
    return c;
}
inline std::uint16_t crc(const std::vector<std::uint8_t>& v)
{
    std::uint16_t c = 0xFFFF;
    for (const auto b : v)
        c = crc(c, b);
    return c;
}

struct Byte {
    std::uint8_t value = 0x4E;
    bool mark = false;
};

struct SectorSpec {
    std::uint8_t c = 0, h = 0, r = 1, n = 2;
    std::vector<std::uint8_t> data;  // empty: 128 << n bytes of `fill`
    std::uint8_t fill = 0xE5;
    bool bad_id = false, bad_data = false, deleted = false, no_data = false;
    int gap2 = -1;  // bytes between the ID CRC and the data sync; -1: standard
};

struct Track {
    std::vector<Byte> bytes;
    bool fm = false;
    Clock cell() const { return kTurn / bytes.size(); }

    void put(std::uint8_t v, bool mark = false) { bytes.push_back({v, mark}); }
    void run(int count, std::uint8_t v)
    {
        for (int i = 0; i < count; ++i)
            put(v);
    }
    // Sync and mark byte; returns the CRC so far.
    std::uint16_t mark(std::uint8_t value)
    {
        run(fm ? 6 : 12, 0);
        std::uint16_t c = 0xFFFF;
        if (!fm) {
            for (int i = 0; i < 3; ++i) {
                put(0xA1, true);
                c = crc(c, 0xA1);
            }
        }
        put(value, fm);
        return crc(c, value);
    }
    void sector(const SectorSpec& s)
    {
        std::uint16_t c = mark(0xFE);
        for (const std::uint8_t b : {s.c, s.h, s.r, s.n}) {
            put(b);
            c = crc(c, b);
        }
        if (s.bad_id)
            c ^= 0x0101;
        put(static_cast<std::uint8_t>(c >> 8));
        put(static_cast<std::uint8_t>(c));
        run(s.gap2 >= 0 ? s.gap2 : (fm ? 11 : 22), fm ? 0xFF : 0x4E);
        if (s.no_data)
            return;
        c = mark(s.deleted ? 0xF8 : 0xFB);
        std::vector<std::uint8_t> data = s.data;
        if (data.empty())
            data.assign(128u << s.n, s.fill);
        for (const std::uint8_t b : data) {
            put(b);
            c = crc(c, b);
        }
        if (s.bad_data)
            c ^= 0x0101;
        put(static_cast<std::uint8_t>(c >> 8));
        put(static_cast<std::uint8_t>(c));
        run(fm ? 27 : 54, fm ? 0xFF : 0x4E);
    }
    // The index gap, the sectors and gap up to the end of the turn.
    static Track of(const std::vector<SectorSpec>& sectors, bool fm = false)
    {
        Track t;
        t.fm = fm;
        t.run(fm ? 73 : 146, fm ? 0xFF : 0x4E);
        for (const SectorSpec& s : sectors)
            t.sector(s);
        const std::size_t length = fm ? 3125 : 6250;
        while (t.bytes.size() < length)
            t.put(fm ? 0xFF : 0x4E);
        return t;
    }
};

struct Unit {
    bool ready = true, protect = false, fault = false, two_side = false;
    bool track0_stuck_off = false;
    int cylinder = 0;
    std::map<std::pair<int, int>, Track> tracks;  // cylinder, head
};

class Bus final : public upd765::DriveBus {
public:
    std::array<Unit, 4> units;
    std::uint64_t calls = 0;
    std::vector<std::pair<Clock, bool>> steps;       // when, inward
    std::vector<std::pair<Clock, bool>> head_loads;  // when, loaded
    std::vector<Clock> searches;                     // where each mark search began

    Bus()
    {
        for (int u = 1; u < 4; ++u)
            units[u].ready = false;
    }
    Track& track(int unit, int cylinder, int head = 0)
    {
        return units[unit].tracks[{cylinder, head}];
    }

    DriveLines lines(unsigned unit, Clock) override
    {
        ++calls;
        const Unit& u = units[unit];
        DriveLines l;
        l.ready = u.ready;
        l.write_protected = u.protect;
        l.fault = u.fault;
        l.two_side = u.two_side;
        l.track0 = u.cylinder == 0 && !u.track0_stuck_off;
        return l;
    }
    void step(unsigned unit, bool inward, Clock at) override
    {
        ++calls;
        steps.push_back({at, inward});
        units[unit].cylinder += inward ? 1 : (units[unit].cylinder > 0 ? -1 : 0);
    }
    void head_load(unsigned, bool loaded, Clock at) override
    {
        ++calls;
        head_loads.push_back({at, loaded});
    }
    Clock next_index(unsigned, Clock after) override
    {
        ++calls;
        return (after / kTurn + 1) * kTurn;
    }
    Track* under(unsigned unit, unsigned head)
    {
        auto& tracks = units[unit].tracks;
        const auto it = tracks.find({units[unit].cylinder, static_cast<int>(head)});
        return it == tracks.end() || it->second.bytes.empty() ? nullptr : &it->second;
    }
    bool next_mark(unsigned unit, unsigned head, Encoding encoding, Clock from, Clock until,
                   Mark& out) override
    {
        ++calls;
        searches.push_back(from);
        const Track* t = under(unit, head);
        if (!t || t->fm != (encoding == Encoding::FM))
            return false;
        const Clock cell = t->cell();
        const std::size_t size = t->bytes.size();
        for (Clock k = (from + cell - 1) / cell; k * cell < until; ++k) {
            const auto at = [&](Clock i) { return t->bytes[static_cast<std::size_t>(i % size)]; };
            const Byte b = at(k);
            if (t->fm) {
                if (!b.mark)
                    continue;
                out = {k * cell, (k + 1) * cell, b.value};
                return true;
            }
            const auto sync = [&](Clock i) { return at(i).mark && at(i).value == 0xA1; };
            if (sync(k) && sync(k + 1) && sync(k + 2) && !sync(k + 3)) {
                out = {k * cell, (k + 4) * cell, at(k + 3).value};
                return true;
            }
        }
        return false;
    }
    Cell read(unsigned unit, unsigned head, Encoding encoding, Clock at) override
    {
        ++calls;
        const Track* t = under(unit, head);
        const Clock cell = t ? t->cell() : (encoding == Encoding::FM ? 256 : 128);
        const Clock k = (at + cell - 1) / cell;
        return {k * cell, (k + 1) * cell, t ? t->bytes[k % t->bytes.size()].value : std::uint8_t{0}};
    }
    Cell write(unsigned unit, unsigned head, Encoding encoding, Clock at, std::uint8_t value,
               Write kind) override
    {
        ++calls;
        Track& t = track(static_cast<int>(unit), units[unit].cylinder, static_cast<int>(head));
        if (t.bytes.empty()) {
            t.fm = encoding == Encoding::FM;
            t.bytes.assign(t.fm ? 3125 : 6250, Byte{0, false});
        }
        const Clock cell = t.cell();
        const Clock k = (at + cell - 1) / cell;
        if (!units[unit].protect)
            t.bytes[k % t.bytes.size()] = {value, kind != Write::Data};
        return {k * cell, (k + 1) * cell, value};
    }
};

}  // namespace fake
