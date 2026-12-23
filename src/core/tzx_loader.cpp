#include "core/tzx_loader.h"
#include "core/tap_loader.h"
#include "core/emulator.h"
#include "core/log.h"
#include "core/host_path.h"
#include "core/tape_trap.h"
#include "core/sha256.h"

extern "C" {
#include "tzx.h"
}

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

// Cast opaque player_ pointer to ZOT's TZXPlayer*.
#define P() (static_cast<TZXPlayer*>(player_))

// Helper: read little-endian uint16_t
static uint16_t read_u16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

// Helper: read little-endian 24-bit value
static uint32_t read_u24(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16);
}

TzxLoader::TzxLoader() {
    player_ = new TZXPlayer;
    std::memset(P(), 0, sizeof(TZXPlayer));
}

TzxLoader::~TzxLoader() {
    delete P();
}

TzxLoader::TzxLoader(TzxLoader&& other) noexcept
    : holds_code_(other.holds_code_)
    , last_data_end_(other.last_data_end_)
    , file_data_(std::move(other.file_data_))
    , block_offsets_(std::move(other.block_offsets_))
    , blocks_truncated_(other.blocks_truncated_)
    , player_(other.player_)
    , loaded_(other.loaded_)
    , fast_load_(other.fast_load_)
    , filename_(std::move(other.filename_))
    , path_(std::move(other.path_))
    , sha256_(std::move(other.sha256_))
    , fast_load_offset_(other.fast_load_offset_)
    , handover_pending_(other.handover_pending_)
    , is_tzx_(other.is_tzx_)
    , stopped_(other.stopped_)
    , stop_edge_in_(other.stop_edge_in_)
{
    other.player_ = new TZXPlayer;
    std::memset(static_cast<TZXPlayer*>(other.player_), 0, sizeof(TZXPlayer));
    other.loaded_ = false;

    // ZOT player holds a pointer into file_data_; update it.
    if (loaded_ && !file_data_.empty()) {
        P()->data = file_data_.data();
        P()->len = static_cast<int>(file_data_.size());
    }
}

TzxLoader& TzxLoader::operator=(TzxLoader&& other) noexcept {
    if (this != &other) {
        file_data_ = std::move(other.file_data_);
        block_offsets_ = std::move(other.block_offsets_);
        blocks_truncated_ = other.blocks_truncated_;
        std::swap(player_, other.player_);
        loaded_ = other.loaded_;
        fast_load_ = other.fast_load_;
        filename_ = std::move(other.filename_);
        path_ = std::move(other.path_);
        sha256_ = std::move(other.sha256_);
        fast_load_offset_ = other.fast_load_offset_;
        handover_pending_ = other.handover_pending_;
        is_tzx_ = other.is_tzx_;
        holds_code_ = other.holds_code_;
        last_data_end_ = other.last_data_end_;
        stopped_ = other.stopped_;
        stop_edge_in_ = other.stop_edge_in_;

        other.loaded_ = false;

        // Update ZOT's data pointer to our owned buffer.
        if (loaded_ && !file_data_.empty()) {
            P()->data = file_data_.data();
            P()->len = static_cast<int>(file_data_.size());
        }
    }
    return *this;
}

// ---------------------------------------------------------------------------
// Container validation — the oracle is libspectrum 1.5.0's internal_tzx_read()
// (tzx_read.c), the TZX reader FUSE loads tapes with. Each case below is that
// function's per-block reader reduced to its length rules; the comments name
// the reader. ZOT's own tzx_load() checks nothing: it took any file of two
// bytes or more, and one without the signature as TAP data, so a random or
// truncated .tzx "loaded".
// ---------------------------------------------------------------------------

// Body length (the bytes after the ID) of a block libspectrum does not
// implement, from the TZX specification (worldofspectrum.net/TZXformat.html,
// "length:" of each block, in its notation: [a,b] = the value read at those
// offsets). -1 when `remaining` cannot hold the block's length fields or the
// body they declare. The player plays none of these; it skips them.
//
//   $16, $17 (C64 data, deprecated)  [00,01,02,03]  the DWORD is "Length of the
//                                    WHOLE block including the data", so it
//                                    counts itself and cannot be below 4
//   $18 (CSW recording)              [00,01,02,03]+04
//   $26 (call sequence)              [00,01]*02+02
//   $27 (return from sequence)       00
//   $34 (emulation info, deprecated) 08
//   $40 (snapshot, deprecated)       [01,02,03]+04
//   any other ID                     the General Extension Rule: "ALL custom
//                                    blocks that will be added after version
//                                    1.10 will have the length of the block in
//                                    first 4 bytes (long word) after the ID
//                                    (this length does not include these 4
//                                    length bytes). This should enable programs
//                                    that can only handle older versions to
//                                    skip that block." Every ID up to 1.10 has
//                                    its own entry, so this gives every
//                                    unknown ID a length; none is refused for
//                                    lacking one.
static int64_t spec_skip_body(uint8_t id, const uint8_t* b, size_t remaining)
{
    auto u = [b](int at, int n) {
        uint64_t v = 0;
        for (int i = 0; i < n; ++i) v |= static_cast<uint64_t>(b[at + i]) << (8 * i);
        return v;
    };
    uint64_t body = 0;
    switch (id) {
    case 0x16:
    case 0x17:
        if (remaining < 4 || u(0, 4) < 4) return -1;
        body = u(0, 4);
        break;
    case 0x26:
        if (remaining < 2) return -1;
        body = 2 + 2 * u(0, 2);
        break;
    case 0x27:
        body = 0;
        break;
    case 0x34:
        body = 8;
        break;
    case 0x40:
        if (remaining < 4) return -1;
        body = 4 + u(1, 3);
        break;
    default:   // $18 and every unknown ID: DWORD + 4
        if (remaining < 4) return -1;
        body = 4 + u(0, 4);
        break;
    }
    return body <= remaining ? static_cast<int64_t>(body) : -1;
}

bool TzxLoader::validate(const std::vector<uint8_t>& data, std::string& error,
                         std::vector<std::pair<size_t, uint8_t>>* unplayed,
                         std::vector<int>* offsets, bool* truncated)
{
    char msg[160];
    const size_t size = data.size();

    // internal_tzx_read(): the 8-byte signature plus the 2 version bytes.
    if (size < 10) {
        std::snprintf(msg, sizeof(msg),
                      "%zu bytes, too short for the 10-byte TZX header", size);
        error = msg;
        return false;
    }
    if (std::memcmp(data.data(), "ZXTape!\x1A", 8) != 0) {
        error = "no \"ZXTape!\" signature";
        return false;
    }

    size_t pos = 10;      // libspectrum skips the version bytes unread
    size_t blocks = 0;    // blocks libspectrum would append to the tape

    // Bytes left at `at` (0 once past the end).
    auto left = [&](size_t at) -> size_t { return at < size ? size - at : 0; };
    auto le = [&](size_t at, int n) -> uint32_t {
        uint32_t v = 0;
        for (int i = 0; i < n; ++i) v |= static_cast<uint32_t>(data[at + i]) << (8 * i);
        return v;
    };
    // tzx_read_string(): a 1-byte length (present — every caller checks it
    // first) and that many bytes.
    auto skip_string = [&](size_t& p) -> bool {
        const size_t n = data[p];
        if (left(p + 1) < n) return false;
        p += 1 + n;
        return true;
    };

    while (pos < size) {
        const size_t start = pos;
        const uint8_t id = data[pos++];
        bool ok = true;

        switch (id) {
        case 0x10:  // tzx_read_rom_block: pause(2) + 2-byte length + data
            ok = left(pos) >= 4 && left(pos + 4) >= le(pos + 2, 2);
            if (ok) pos += 4 + le(pos + 2, 2);
            break;
        case 0x11:  // tzx_read_turbo_block: 15 bytes of timing + 3-byte length
            ok = left(pos) >= 18 && left(pos + 18) >= le(pos + 15, 3);
            if (ok) pos += 18 + le(pos + 15, 3);
            break;
        case 0x12:  // tzx_read_pure_tone
            ok = left(pos) >= 4;
            pos += 4;
            break;
        case 0x13:  // tzx_read_pulses_block: count + 2 bytes per pulse
            ok = left(pos) >= 1 && left(pos + 1) >= 2u * data[pos];
            if (ok) pos += 1 + 2u * data[pos];
            break;
        case 0x14:  // tzx_read_pure_data: 7 bytes of timing + 3-byte length
            ok = left(pos) >= 10 && left(pos + 10) >= le(pos + 7, 3);
            if (ok) pos += 10 + le(pos + 7, 3);
            break;
        case 0x15:  // tzx_read_raw_data: 5 bytes + 3-byte length
            ok = left(pos) >= 8 && left(pos + 8) >= le(pos + 5, 3);
            if (ok) pos += 8 + le(pos + 5, 3);
            break;
        case 0x19: {  // tzx_read_generalised_data, check for check.
            // Its arithmetic is kept as written, 32-bit unsigned `length`
            // and all: `length -= ptr2 - *ptr` ADDS each symbol table's size
            // back rather than subtracting it, and the data table's size
            // error is ignored (the table is then simply not skipped). Both
            // only loosen the intermediate checks; the final one — the parts
            // must end exactly where the block's declared length ends —
            // decides. Anything that would read past the end of the file
            // (libspectrum does not guard every such read) is refused.
            if (left(pos) < 4) { ok = false; break; }
            uint32_t length = le(pos, 4);
            pos += 4;
            const size_t blockend = pos + length;
            if (length < 14 || left(pos) < length) { ok = false; break; }
            const uint32_t totp = le(pos + 2, 4);
            const uint32_t npp  = data[pos + 6];
            const uint32_t asp  = (data[pos + 7] == 0 && totp) ? 256u : data[pos + 7];
            const uint32_t totd = le(pos + 8, 4);
            const uint32_t npd  = data[pos + 12];
            const uint32_t asd  = (data[pos + 13] == 0 && totd) ? 256u : data[pos + 13];
            pos += 14;
            length -= 14;
            // Pilot symbol table (libspectrum_tape_block_read_symbol_table).
            if (totp) {
                const uint32_t table = (2 * npp + 1) * asp;
                if (length < table) { ok = false; break; }
                pos += table;
                length += table;                         // the quirk, as written
            }
            // Pilot stream: 3 bytes per symbol.
            if (length < 3u * totp) { ok = false; break; }
            pos += 3u * static_cast<size_t>(totp);
            length -= 3u * totp;
            if (pos > size) { ok = false; break; }
            // Data symbol table: size error ignored, table then not skipped.
            if (totd) {
                const uint32_t table = (2 * npd + 1) * asd;
                if (length >= table) {
                    pos += table;
                    length += table;
                }
            }
            if (pos > size) { ok = false; break; }
            // Data stream: ceil(log2(symbols in table)) bits per symbol.
            // (32-bit, like libspectrum's `( bits_per_symbol * symbol_count
            // + 7 ) / 8`; its floating-point ceil(log()) gives the exact
            // integer for every table size 1..256.)
            uint32_t bits = 0;
            while (totd && (1u << bits) < asd) ++bits;
            const uint32_t data_count = (bits * totd + 7u) / 8u;
            if (left(pos) < data_count) { ok = false; break; }
            pos += data_count;
            ok = pos == blockend;   // "sanity check failed"
            if (ok && unplayed) unplayed->emplace_back(blocks, id);   // ZOT has no $19
            break;
        }
        case 0x20:  // tzx_read_pause
        case 0x23:  // tzx_read_jump
        case 0x24:  // tzx_read_loop_start
            ok = left(pos) >= 2;
            pos += 2;
            break;
        case 0x21:  // tzx_read_group_start: a string
        case 0x30:  // tzx_read_comment: a string
            ok = left(pos) >= 1 && skip_string(pos);
            break;
        case 0x22:  // group end: tzx_read_empty_block
        case 0x25:  // loop end: tzx_read_empty_block
            break;
        case 0x28: {  // tzx_read_select: 2-byte length (checked, then unused)
                      // + count + per entry an offset and a string
            ok = left(pos) >= 3 && left(pos + 2) >= le(pos, 2);
            if (!ok) break;
            const size_t count = data[pos + 2];
            pos += 3;
            for (size_t i = 0; ok && i < count; ++i) {
                ok = left(pos) >= 3;
                if (!ok) break;
                pos += 2;
                ok = skip_string(pos);
            }
            break;
        }
        case 0x2A:  // tzx_read_stop
            ok = left(pos) >= 4;
            pos += 4;
            break;
        case 0x2B:  // tzx_read_set_signal_level: 4-byte length (unused) + level
            ok = left(pos) >= 5;
            pos += 5;
            break;
        case 0x31:  // tzx_read_message: time + a string
            ok = left(pos) >= 2;
            if (!ok) break;
            pos += 1;
            ok = skip_string(pos);
            break;
        case 0x32: {  // tzx_read_archive_info: 2-byte length (unused) + count
                      // + per entry an ID and a string
            ok = left(pos) >= 3;
            if (!ok) break;
            const size_t count = data[pos + 2];
            pos += 3;
            for (size_t i = 0; ok && i < count; ++i) {
                ok = left(pos) >= 2;
                if (!ok) break;
                pos += 1;
                ok = skip_string(pos);
            }
            break;
        }
        case 0x33:  // tzx_read_hardware: count + 3 bytes per entry
            ok = left(pos) >= 1 && left(pos + 1) >= 3u * data[pos];
            if (ok) pos += 1 + 3u * data[pos];
            break;
        case 0x35:  // tzx_read_custom: 16-byte name + 4-byte length + data
            ok = left(pos) >= 20 && left(pos + 20) >= le(pos + 16, 4);
            if (ok) pos += 20 + static_cast<size_t>(le(pos + 16, 4));
            break;
        case 0x5A:  // tzx_read_concat: the rest of a second header; appends no block
            ok = left(pos) >= 9;
            pos += 9;
            break;
        default: {
            // libspectrum stops here ("For now, don't handle anything else")
            // and refuses the tape. jnext follows the TZX specification
            // instead: the block is valid when its length fields fit the file
            // (spec_skip_body() above), and the player skips it.
            const int64_t body = spec_skip_body(id, data.data() + pos, left(pos));
            ok = body >= 0;
            if (ok) {
                pos += static_cast<size_t>(body);
                // $26/$27 have no content to lose (ZOT already skipped them);
                // the others carry data or settings nothing plays.
                if (unplayed && id != 0x26 && id != 0x27)
                    unplayed->emplace_back(blocks, id);
            }
            break;
        }
        }

        if (!ok) {
            std::snprintf(msg, sizeof(msg),
                          "block %zu (ID $%02X) at offset %zu runs past the end of "
                          "the file or is inconsistent", blocks, id, start);
            error = msg;
            return false;
        }
        if (id != 0x5A) {
            if (offsets) {
                if (offsets->size() < kMaxBlocks) offsets->push_back(static_cast<int>(start));
                else if (truncated) *truncated = true;
            }
            ++blocks;
        }
    }

    // libspectrum reads a header-only file but finds no tape in it
    // (libspectrum_tape_present() == 0).
    if (blocks == 0) {
        error = "no blocks after the header";
        return false;
    }
    return true;
}

bool TzxLoader::load(const std::string& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) {
        Log::emulator()->error("TZX: cannot open '{}'", path);
        return false;
    }

    const auto file_size = f.tellg();
    std::vector<uint8_t> bytes(file_size > 0 ? static_cast<size_t>(file_size) : 0);
    f.seekg(0);
    f.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!f) {
        Log::emulator()->error("TZX: cannot read '{}'", path);
        return false;
    }

    // Refuse before touching any member, so a failed load leaves this loader
    // (and whatever tape it held) exactly as it was.
    std::string why;
    std::vector<std::pair<size_t, uint8_t>> unplayed;
    std::vector<int> offsets;
    bool truncated = false;
    if (!validate(bytes, why, &unplayed, &offsets, &truncated)) {
        Log::emulator()->error("TZX: '{}' is not a valid TZX file: {}", path, why);
        return false;
    }
    for (const auto& [index, id] : unplayed) {
        Log::emulator()->warn("TZX: '{}' block {} (ID ${:02X}) is a valid block the tape "
                              "player does not play; it is skipped", path, index, id);
    }
    const std::string digest = sdcard::sha256_hex(bytes);
    file_data_ = std::move(bytes);
    block_offsets_ = std::move(offsets);
    blocks_truncated_ = truncated;

    // Load into ZOT player. validate() has seen the signature, so ZOT takes
    // the TZX branch; its TAP branch is unreachable from here.
    if (tzx_load(P(), file_data_.data(), static_cast<int>(file_data_.size())) != 0) {
        Log::emulator()->error("TZX: failed to parse '{}'", path);
        file_data_.clear();
        block_offsets_.clear();
        blocks_truncated_ = false;
        loaded_ = false;
        return false;
    }

    is_tzx_ = !P()->is_tap;
    loaded_ = true;
    sha256_ = digest;
    fast_load_offset_ = is_tzx_ ? 10 : 0;  // skip TZX header
    scan_tape();   // GH #548

    // Extract filename for UI. (std::filesystem splits on the host's own
    // separators: a Windows path from `--load C:\...` or a native dialog has
    // backslashes, which rfind('/') never saw).
    filename_ = std::filesystem::path(path).filename().string();
    path_ = jnext::absolute_host_path(path);

    Log::emulator()->info("TZX: loaded '{}' - {} format, {} bytes",
                           filename_, is_tzx_ ? "TZX" : "TAP",
                           file_data_.size());
    return true;
}

void TzxLoader::eject() {
    tzx_stop(P());
    P()->held = 0;
    file_data_.clear();
    block_offsets_.clear();
    blocks_truncated_ = false;
    loaded_ = false;
    fast_load_offset_ = 0;
    holds_code_ = false;
    last_data_end_ = 0;
    handover_pending_ = false;
    stopped_ = false;
    stop_edge_in_ = 0;
    filename_.clear();
    path_.clear();
    sha256_.clear();
    Log::emulator()->info("TZX: tape ejected");
}

// ---------------------------------------------------------------------------
// Block positions (GH #617)
// ---------------------------------------------------------------------------

static_assert(TzxLoader::kMaxBlocks == TapLoader::kMaxBlocks, "one block ceiling for both decks");

size_t TzxLoader::current_block() const {
    if (!loaded_) return 0;
    // Index of the first block starting at or after `off`.
    auto first_at_or_after = [&](int off) {
        return static_cast<size_t>(
            std::lower_bound(block_offsets_.begin(), block_offsets_.end(), off) -
            block_offsets_.begin());
    };
    if (fast_load_) return first_at_or_after(fast_load_offset_);
    switch (P()->phase) {
    case TZX_PHASE_PILOT: case TZX_PHASE_SYNC1: case TZX_PHASE_SYNC2: case TZX_PHASE_DATA:
    case TZX_PHASE_TONE:  case TZX_PHASE_PULSES: case TZX_PHASE_DIRECT: {
        // The player's offset is already past the block it plays.
        const size_t after = first_at_or_after(P()->offset);
        return after ? after - 1 : 0;
    }
    default:
        return first_at_or_after(P()->offset);
    }
}

TapeBlockInfo TzxLoader::block_info(size_t i) const {
    if (!loaded_ || i >= block_offsets_.size()) return {};
    const size_t off = static_cast<size_t>(block_offsets_[i]);
    // The block ends where the next listed one starts (a $5A glue block between
    // them is part of this block's span), or at the end of the file.
    const size_t end = i + 1 < block_offsets_.size()
                           ? static_cast<size_t>(block_offsets_[i + 1]) : file_data_.size();
    const uint8_t id = file_data_[off];
    const uint8_t* b = file_data_.data() + off + 1;   // the body
    const size_t blen = end - off - 1;                // bytes of it inside this block
    auto u8 = [&](size_t at) -> unsigned { return at < blen ? b[at] : 0; };
    auto u16 = [&](size_t at) -> unsigned { return u8(at) | (u8(at + 1) << 8); };
    auto u24 = [&](size_t at) -> unsigned { return u16(at) | (u8(at + 2) << 16); };
    // A TZX string at `at`: a length byte then the text, clipped to the block.
    auto text = [&](size_t at, bool spectrum) -> std::string {
        if (at >= blen) return {};
        const size_t n = std::min<size_t>(b[at], blen - at - 1);
        return tape_text(b + at + 1, n, spectrum);
    };
    // Standard or turbo data: `len` bytes of flag + payload + checksum at `at`.
    auto data = [&](size_t at, size_t len) -> std::string {
        len = std::min(len, blen > at ? blen - at : 0);
        if (len == 0) return data_block_detail(-1, nullptr, 0);
        return data_block_detail(b[at], b + at + 1, len >= 2 ? len - 2 : 0);
    };
    // "1 entry", "2 entries": a count of one takes the singular ("ms" has none).
    auto num = [](unsigned n, const char* unit) {
        std::string u = unit;
        if (n == 1 && u != "ms")
            u = u == "entries" ? std::string("entry") : u.substr(0, u.size() - 1);
        return std::to_string(n) + " " + u;
    };

    switch (id) {
    case 0x10: return {"Standard data", data(4, u16(2))};
    case 0x11: return {"Turbo data", data(18, u24(15))};
    case 0x12: return {"Pure tone", num(u16(2), "pulses")};
    case 0x13: return {"Pulse sequence", num(u8(0), "pulses")};
    case 0x14: return {"Pure data", num(u24(7), "bytes")};
    case 0x15: return {"Direct recording", num(u24(5), "bytes")};
    case 0x16: return {"C64 data", "(not played)"};
    case 0x17: return {"C64 data", "(not played)"};
    case 0x18: return {"CSW recording", "(not played)"};
    case 0x19: return {"Generalized data", "(not played)"};
    case 0x20: return {"Pause", u16(0) == 0 ? std::string("Stop the tape") : num(u16(0), "ms")};
    case 0x21: return {"Group start", text(0, false)};
    case 0x22: return {"Group end", ""};
    case 0x23: return {"Jump", "(ignored)"};
    case 0x24: return {"Loop start", num(u16(0), "times")};
    case 0x25: return {"Loop end", ""};
    case 0x26: return {"Call sequence", "(ignored)"};
    case 0x27: return {"Return from sequence", "(ignored)"};
    case 0x28: return {"Select block", num(u8(2), "choices")};
    case 0x2A: return {"Stop if 48K", ""};
    case 0x2B: return {"Signal level", u8(4) ? "high" : "low"};
    case 0x30: return {"Text", text(0, false)};
    case 0x31: return {"Message", text(1, false)};
    case 0x32: {
        // Entries: an ID byte and a string each, as many as fit; the Title (ID 0)
        // wins, else the first.
        std::string first, title;
        bool have_first = false, have_title = false;
        size_t at = 3;
        for (unsigned n = u8(2); n && at + 1 < blen; --n) {
            const std::string t = text(at + 1, false);
            if (!have_first) { first = t; have_first = true; }
            if (b[at] == 0x00 && !have_title) { title = t; have_title = true; }
            at += 2 + b[at + 1];
        }
        return {"Archive info", have_title ? title : first};
    }
    case 0x33: return {"Hardware type", num(u8(0), "entries")};
    case 0x34: return {"Emulation info", "(not played)"};
    case 0x35: return {"Custom info", tape_text(b, std::min<size_t>(16, blen), false)};
    case 0x40: return {"Snapshot", "(not played)"};
    default: {
        char kind[24];
        std::snprintf(kind, sizeof(kind), "Unknown ($%02X)", id);
        return {kind, "(not played)"};
    }
    }
}

bool TzxLoader::select_block(size_t i, uint64_t now, bool play) {
    if (!loaded_ || i >= block_offsets_.size()) return false;
    const int off = block_offsets_[i];
    fast_load_offset_ = off;
    P()->offset = off;
    P()->phase = TZX_PHASE_IDLE;
    P()->level = 0;
    P()->gap_done = 0;
    P()->direct_level = 0;
    P()->loop_count = 0;       // a jump out of or into a loop leaves no pending repeat
    P()->loop_start_offset = 0;
    P()->playing = 0;
    // A pending handover to fast loading completes at the next update(), at this
    // block, as on TAP: the deck is not played.
    if (handover_pending_ || stopped_) play = false;
    P()->held = (play || !fast_load_) ? 1 : 0;
    if (play) tzx_resume(P(), now);
    return true;
}

void TzxLoader::start_playback(uint64_t cpu_clocks) {
    if (!loaded_ || stopped_) return;
    tzx_play(P(), cpu_clocks);
    Log::emulator()->debug("TZX: playback started");
}

void TzxLoader::start_playback_from_fast_position(uint64_t cpu_clocks, bool held) {
    if (!loaded_) return;
    tzx_play(P(), cpu_clocks);
    P()->offset = fast_load_offset_;
    fast_load_ = false;
    handover_pending_ = false;
    if (held && fast_load_offset_ < static_cast<int>(file_data_.size())) {
        P()->playing = 0;
        P()->held = 1;
        P()->phase = TZX_PHASE_IDLE;
    }
    if (stopped_) {   // GH #619: at the fast cursor, at rest; Play starts it
        P()->playing = 0;
        P()->held = 0;
    }
    Log::emulator()->debug("TZX: playback started at offset {}", fast_load_offset_);
}

bool TzxLoader::handover_to_fast_at_gap() {
    if (!loaded_) return false;
    if (!P()->playing) {   // the RAW state: a stopped mid-block deck is still playing underneath
        P()->held = 0;
        fast_load_offset_ = P()->offset;
        fast_load_ = true;
        handover_pending_ = false;
        return true;
    }
    handover_pending_ = true;
    return false;
}

void TzxLoader::hold_if_stopped() {
    if (loaded_ && !P()->playing && !P()->held &&
        P()->offset < static_cast<int>(file_data_.size()))
        P()->held = 1;
}

void TzxLoader::stop_playback() {
    tzx_stop(P());
}

bool TzxLoader::is_playing() const {
    return loaded_ && !stopped_ && tzx_is_playing(static_cast<TZXPlayer*>(player_));
}

void TzxLoader::stop(uint64_t now) {
    if (!loaded_ || stopped_) return;
    stopped_ = true;
    const int64_t left = static_cast<int64_t>(P()->edge_clock) - static_cast<int64_t>(now);
    stop_edge_in_ = (P()->playing && left > 0) ? left : 0;
    Log::emulator()->info("TZX: stopped at offset {}", P()->offset);
}

void TzxLoader::play(uint64_t now) {
    if (!loaded_) return;
    if (stopped_) {
        stopped_ = false;
        Log::emulator()->info("TZX: play at offset {}", P()->offset);
        if (fast_load_) return;
        if (P()->playing) {
            P()->edge_clock = now + static_cast<uint64_t>(stop_edge_in_);
            return;
        }
    } else if (fast_load_ || P()->playing) {
        return;
    }
    if (P()->offset < static_cast<int>(file_data_.size())) {
        P()->held = 1;
        tzx_resume(P(), now);
    }
}

bool TzxLoader::played_out() const {
    return loaded_ && !P()->playing && !P()->held &&
           P()->offset >= static_cast<int>(file_data_.size());
}

uint8_t TzxLoader::update(uint64_t cpu_clocks) {
    if (!loaded_) return 0;
    const int was_held = P()->held;
    const uint8_t level = tzx_update(P(), cpu_clocks);
    if (P()->held && !was_held)
        Log::emulator()->info("TZX: deck held before offset {}", P()->offset);
    if (handover_pending_ && !P()->playing) {
        // The gap boundary (or the end of the tape, or a stop block): the player
        // stands at the next block. GH #402.
        P()->held = 0;
        fast_load_offset_ = P()->offset;
        fast_load_ = true;
        handover_pending_ = false;
        Log::emulator()->info("TZX: handed over to fast loading at offset {}", fast_load_offset_);
    }
    return level;
}

// ---------------------------------------------------------------------------
// Automatic play/stop (GH #395)
// ---------------------------------------------------------------------------

void TzxLoader::set_auto_policy(bool hold_at_gap, bool auto_play, bool is_48k) {
    // A pending handover to fast loading wants the player to stop at the next gap.
    P()->hold_request = (hold_at_gap || handover_pending_) ? 1 : 0;
    P()->stop_holds = auto_play ? 1 : 0;
    P()->is_48k = is_48k ? 1 : 0;
}

bool TzxLoader::is_held() const {
    return loaded_ && !stopped_ && static_cast<TZXPlayer*>(player_)->held != 0;
}

bool TzxLoader::resume(uint64_t cpu_clocks) {
    if (!loaded_ || stopped_) return false;
    const bool ok = tzx_resume(P(), cpu_clocks) != 0;
    if (ok) Log::emulator()->debug("TZX: auto play resumed at offset {}", P()->offset);
    return ok;
}

// ---------------------------------------------------------------------------
// Fast-load: scan TZX/TAP for standard data blocks
// ---------------------------------------------------------------------------

const uint8_t* TzxLoader::next_data_block(int& out_len) {
    const uint8_t* data = file_data_.data();
    int len = static_cast<int>(file_data_.size());

    if (!is_tzx_) {
        // TAP format: [2-byte LE length][data bytes]
        if (fast_load_offset_ + 2 > len) return nullptr;
        uint16_t block_len = read_u16(data + fast_load_offset_);
        if (block_len == 0 || fast_load_offset_ + 2 + block_len > len)
            return nullptr;
        const uint8_t* result = data + fast_load_offset_ + 2;
        out_len = block_len;
        fast_load_offset_ += 2 + block_len;
        return result;
    }

    // TZX format: scan blocks, return data from 0x10 (standard speed) blocks.
    // Skip all non-data blocks.
    while (fast_load_offset_ < len) {
        uint8_t id = data[fast_load_offset_];
        const uint8_t* b = data + fast_load_offset_ + 1;
        int remaining = len - fast_load_offset_ - 1;
        if (id == 0x11 || id == 0x14 || id == 0x15 || id == 0x18 || id == 0x19) scan_exotic_ = true;

        switch (id) {
        case 0x10: {
            // Standard speed data block: [2-byte pause][2-byte len][data...]
            if (remaining < 4) return nullptr;
            uint16_t data_len = read_u16(b + 2);
            if (remaining < 4 + data_len) return nullptr;
            fast_load_offset_ += 1 + 4 + data_len;
            out_len = data_len;
            return b + 4;
        }
        case 0x11: {
            // Turbo speed data: 18-byte header + data.
            // We can fast-load these too — the data format is the same.
            if (remaining < 18) return nullptr;
            uint32_t data_len = read_u24(b + 15);
            if (remaining < static_cast<int>(18 + data_len)) return nullptr;
            fast_load_offset_ += 1 + 18 + static_cast<int>(data_len);
            out_len = static_cast<int>(data_len);
            return b + 18;
        }
        // Skip all non-data blocks (same logic as ZOT's parser).
        case 0x12: fast_load_offset_ += 1 + 4; break;
        case 0x13: {
            if (remaining < 1) return nullptr;
            fast_load_offset_ += 1 + 1 + b[0] * 2;
            break;
        }
        case 0x14: {
            if (remaining < 10) return nullptr;
            uint32_t dl = read_u24(b + 7);
            fast_load_offset_ += 1 + 10 + static_cast<int>(dl);
            scan_exotic_end_ = fast_load_offset_;   // GH #548: a pure-data block is data too
            break;
        }
        case 0x15: {
            if (remaining < 8) return nullptr;
            uint32_t dl = read_u24(b + 5);
            fast_load_offset_ += 1 + 8 + static_cast<int>(dl);
            scan_exotic_end_ = fast_load_offset_;   // GH #548: a direct recording is data too
            break;
        }
        case 0x20: fast_load_offset_ += 1 + 2; break;
        case 0x21: {
            if (remaining < 1) return nullptr;
            fast_load_offset_ += 1 + 1 + b[0];
            break;
        }
        case 0x22: fast_load_offset_ += 1; break;
        case 0x24: fast_load_offset_ += 1 + 2; break;
        case 0x25: fast_load_offset_ += 1; break;
        case 0x2A: fast_load_offset_ += 1 + 4; break;
        case 0x2B: fast_load_offset_ += 1 + 5; break;
        case 0x30: {
            if (remaining < 1) return nullptr;
            fast_load_offset_ += 1 + 1 + b[0];
            break;
        }
        case 0x32: {
            if (remaining < 2) return nullptr;
            fast_load_offset_ += 1 + 2 + read_u16(b);
            break;
        }
        // Every other block carries no standard-speed data: skip it by its
        // length. load() has validated the structure, so each is known.
        default: {
            int64_t body_size = -1;
            switch (id) {
                case 0x19: if (remaining >= 4) body_size = 4 + static_cast<int64_t>(
                               static_cast<uint32_t>(b[0]) |
                               (static_cast<uint32_t>(b[1]) << 8) |
                               (static_cast<uint32_t>(b[2]) << 16) |
                               (static_cast<uint32_t>(b[3]) << 24));
                           break;
                case 0x23: body_size = 2; break;
                case 0x28: if (remaining >= 2) body_size = 2 + read_u16(b); break;
                case 0x31: if (remaining >= 2) body_size = 2 + b[1]; break;
                case 0x33: if (remaining >= 1) body_size = 1 + b[0] * 3; break;
                case 0x35: if (remaining >= 20) body_size = 20 + static_cast<int>(
                               static_cast<uint32_t>(b[16]) |
                               (static_cast<uint32_t>(b[17]) << 8) |
                               (static_cast<uint32_t>(b[18]) << 16) |
                               (static_cast<uint32_t>(b[19]) << 24));
                           break;
                case 0x5A: body_size = 9; break;
                default:   // $16-$18, $26, $27, $34, $40 and unknown IDs
                    body_size = spec_skip_body(id, b, static_cast<size_t>(remaining));
                    break;
            }
            if (body_size >= 0 && 1 + body_size <= len - fast_load_offset_) {
                fast_load_offset_ += 1 + static_cast<int>(body_size);
            } else {
                Log::emulator()->warn("TZX fast-load: unknown block 0x{:02X} at offset {}, stopping",
                                       id, fast_load_offset_);
                fast_load_offset_ = len;  // mark as exhausted
                return nullptr;
            }
            break;
        }
        }
    }
    return nullptr;
}

void TzxLoader::scan_tape() {
    holds_code_ = false;
    last_data_end_ = 0;
    scan_exotic_ = false;
    scan_exotic_end_ = 0;
    const int save = fast_load_offset_;
    fast_load_offset_ = is_tzx_ ? 10 : 0;
    int prev_type = -1;
    unsigned prev_len = 0, prev_start = 0;
    int len = 0;
    while (const uint8_t* b = next_data_block(len)) {
        last_data_end_ = fast_load_offset_;
        if (len == 19 && b[0] == 0x00) {   // a header: flag, type, name, length, params
            prev_type  = b[1];
            prev_len   = static_cast<unsigned>(b[12] | (b[13] << 8));
            prev_start = static_cast<unsigned>(b[14] | (b[15] << 8));
            continue;
        }
        const bool basic = prev_type >= 0 && prev_type <= 2;
        const bool screen = prev_type == 3 && prev_start == 16384 && prev_len == 6912;
        if (!basic && !screen) holds_code_ = true;
        prev_type = -1;
    }
    if (scan_exotic_) holds_code_ = true;
    // A trailing 0x14 / 0x15 block is data that plays after the last standard one: real-time
    // delivery waits for it (fast load never serves it, so there it cannot).
    if (scan_exotic_end_ > last_data_end_) last_data_end_ = scan_exotic_end_;
    fast_load_offset_ = save;
}

bool TzxLoader::data_delivered() {
    if (!loaded_) return false;
    if (fast_load_) {
        const int save = fast_load_offset_;
        int len = 0;
        const bool more = next_data_block(len) != nullptr;
        fast_load_offset_ = save;
        return !more;
    }
    const TZXPlayer* p = static_cast<const TZXPlayer*>(player_);
    if (p->offset < last_data_end_) return false;
    return p->phase != TZX_PHASE_PILOT && p->phase != TZX_PHASE_SYNC1 &&
           p->phase != TZX_PHASE_SYNC2 && p->phase != TZX_PHASE_DATA;
}

bool TzxLoader::handle_ld_bytes_trap(Emulator& emu) {
    // The CPU stands at LD-BREAK (0x056B): the expected flag is in A',
    // LOAD/VERIFY in the carry of F'. The ROM's transfer, checksum and exit
    // are tape_trap::rom_ld_bytes (shared with the TAP loader).
    auto regs = emu.cpu().get_registers();
    Log::emulator()->debug("TZX trap: flag={:#04x} {} IX={:#06x} DE={:#06x}",
                            regs.AF2 >> 8, (regs.AF2 & 1) ? "LOAD" : "VERIFY", regs.IX, regs.DE);

    int block_len = 0;
    const uint8_t* block_data = next_data_block(block_len);
    if (!block_data || block_len < 1) {
        Log::emulator()->warn("TZX: no more data blocks on tape");
        tape_trap::rom_ld_bytes(emu, nullptr, 0);
        return false;
    }
    tape_trap::rom_ld_bytes(emu, block_data, static_cast<size_t>(block_len));
    return true;
}

// ---------------------------------------------------------------------------
// The deck's position, for a `.jns` (GH #402)
//
// What restore_deck() checks is derived from every place tzx_next_pulse() and
// tzx_parse_next_block() (third_party/zot/tzx.c) read through the player:
//   offset / loop_start_offset  data[offset] only while offset < len (a parse
//                               reads nothing at offset >= len), and the loop
//                               end jumps to loop_start_offset;
//   block_data[data_pos]        DATA and DIRECT phases, data_pos < data_len;
//   r16(pulse_lengths + 2 * pulse_idx)   PULSES phase, pulse_idx < pulse_count;
//   bit_pos                     a shift count, -1..7 (-1 after the last bit);
//   everything else is a counter or a flag that selects a branch.
// A position the player itself can reach satisfies all of them, so a deck the
// loader saved always restores.
// ---------------------------------------------------------------------------

static const char* const kTzxPhaseNames[] = {
    "idle", "pilot", "sync1", "sync2", "data", "pause", "tone", "pulses", "direct", "pause2"};

uint32_t TzxLoader::ticks_since_edge(uint64_t now) const {
    const TZXPlayer* p = static_cast<const TZXPlayer*>(player_);
    if (!loaded_ || !p->playing) return 0;
    uint32_t len = 0;
    if (p->phase == TZX_PHASE_PAUSE2)                              len = 3500;               // the 1 ms hold at the final level
    else if (p->phase == TZX_PHASE_IDLE && p->gap_done)            len = p->pause_tstates;   // the pause's remainder
    else return 0;
    const int64_t left = static_cast<int64_t>(p->edge_clock) - static_cast<int64_t>(now);
    if (left <= 0) return len;
    return left >= static_cast<int64_t>(len) ? 0 : len - static_cast<uint32_t>(left);
}

TzxLoader::DeckState TzxLoader::deck_state(uint64_t now) const {
    const TZXPlayer* p = static_cast<const TZXPlayer*>(player_);
    DeckState d;
    d.fast_offset = fast_load_offset_;
    d.offset = p->offset;
    d.playing = p->playing != 0;
    d.held = p->held != 0;
    d.level = p->level;
    d.edge_in = (stopped_ && p->playing) ? stop_edge_in_   // GH #619: the frozen distance
                                         : static_cast<int64_t>(p->edge_clock - now);
    d.phase = kTzxPhaseNames[static_cast<int>(p->phase)];
    d.pilot_pulse = p->pilot_pulse;
    d.sync1 = p->sync1;
    d.sync2 = p->sync2;
    d.zero_pulse = p->zero_pulse;
    d.one_pulse = p->one_pulse;
    d.pilot_left = p->pilot_remaining;
    d.block_data = p->block_data ? static_cast<int32_t>(p->block_data - p->data) : -1;
    d.data_len = p->data_len;
    d.data_pos = p->data_pos;
    d.bit_pos = p->bit_pos;
    d.pulse_half = p->pulse_half;
    d.used_bits_last = p->used_bits_last;
    d.pause_tstates = p->pause_tstates;
    d.tone_pulse = p->tone_pulse;
    d.tone_left = p->tone_remaining;
    d.pulse_lengths = p->pulse_lengths ? static_cast<int32_t>(p->pulse_lengths - p->data) : -1;
    d.pulse_count = p->pulse_count;
    d.pulse_idx = p->pulse_idx;
    d.sample_tstates = p->sample_tstates;
    d.direct_level = static_cast<uint32_t>(p->direct_level);
    d.loop_start = p->loop_start_offset;
    d.loop_count = p->loop_count;
    d.gap_done = static_cast<uint32_t>(p->gap_done);
    return d;
}

bool TzxLoader::restore_deck(const DeckState& d, uint64_t now, std::string& why) {
    if (!loaded_) { why = "no tape is loaded"; return false; }
    int phase = -1;
    for (int i = 0; i < 10; ++i) if (d.phase == kTzxPhaseNames[i]) phase = i;
    if (phase < 0) { why = "unknown phase '" + d.phase + "'"; return false; }

    const int64_t len = static_cast<int64_t>(file_data_.size());
    const int64_t header = is_tzx_ ? 10 : 0;
    auto bad = [&](const char* what) { why = what; return false; };

    if (d.fast_offset < header || d.fast_offset > len) return bad("the fast-load offset is outside the file");
    if (d.offset < header || d.offset > len) return bad("the offset is outside the file");
    if (d.loop_start < 0 || d.loop_start > len) return bad("the loop start is outside the file");
    if (d.level > 1 || d.direct_level > 1 || d.gap_done > 1) return bad("a flag is not 0 or 1");
    if (d.playing && d.held) return bad("the deck is both playing and held");
    if (d.pilot_pulse > 65535 || d.sync1 > 65535 || d.sync2 > 65535 || d.zero_pulse > 65535 ||
        d.one_pulse > 65535 || d.tone_pulse > 65535 || d.sample_tstates > 65535)
        return bad("a pulse length is over 65535");
    if (d.pilot_left < 0 || d.pilot_left > 65535 || d.tone_left < 0 || d.tone_left > 65535 ||
        d.loop_count < 0 || d.loop_count > 65535)
        return bad("a pulse or loop count is out of range");
    if (d.used_bits_last < 0 || d.used_bits_last > 8) return bad("used_bits_last is out of range");
    if (d.pulse_half < 0 || d.pulse_half > 1) return bad("pulse_half is not 0 or 1");
    if (d.bit_pos < -1 || d.bit_pos > 7) return bad("bit_pos is out of range");

    // The data block the player is in.
    if (d.data_len < 0 || d.data_pos < 0 || d.data_pos > d.data_len)
        return bad("the data position is outside its block");
    if (d.block_data < -1) return bad("the data pointer is negative");
    if (d.block_data >= 0 && static_cast<int64_t>(d.block_data) + d.data_len > len)
        return bad("the data block runs past the end of the file");
    // Phases that go on to read block_data[data_pos]: PILOT and SYNC lead into DATA.
    const bool reads_data = phase == 1 || phase == 2 || phase == 3 || phase == 4 || phase == 8;
    if (reads_data && d.data_len > 0) {
        if (d.block_data < 0) return bad("a data phase without a data block");
        if (d.data_pos >= d.data_len) return bad("the data position is past its block");
        if (phase == 4 || phase == 8) {
            if (d.bit_pos < 0) return bad("bit_pos is out of range for a data phase");
        }
    }

    // The pulse sequence the player is in.
    if (d.pulse_count < 0 || d.pulse_count > 255 || d.pulse_idx < 0 || d.pulse_idx > d.pulse_count)
        return bad("the pulse index is outside its sequence");
    if (d.pulse_lengths < -1) return bad("the pulse pointer is negative");
    if (d.pulse_lengths >= 0 &&
        static_cast<int64_t>(d.pulse_lengths) + 2 * static_cast<int64_t>(d.pulse_count) > len)
        return bad("the pulse sequence runs past the end of the file");
    if (phase == 7 && d.pulse_idx < d.pulse_count && d.pulse_lengths < 0)
        return bad("a pulse phase without a pulse sequence");

    // The next edge is a T-state the clock can reach.
    if ((d.edge_in < 0 && static_cast<uint64_t>(-(d.edge_in + 1)) + 1 > now) ||
        (d.edge_in > 0 && static_cast<uint64_t>(d.edge_in) > UINT64_MAX - now))
        return bad("the next edge is outside the clock");

    TZXPlayer* p = P();
    const uint8_t* base = file_data_.data();
    fast_load_offset_ = d.fast_offset;
    p->offset = d.offset;
    p->playing = d.playing ? 1 : 0;
    p->held = d.held ? 1 : 0;
    p->level = static_cast<uint8_t>(d.level);
    p->edge_clock = now + static_cast<uint64_t>(d.edge_in);   // modular: exact for either sign
    p->phase = static_cast<TZXPhase>(phase);
    p->pilot_pulse = static_cast<uint16_t>(d.pilot_pulse);
    p->sync1 = static_cast<uint16_t>(d.sync1);
    p->sync2 = static_cast<uint16_t>(d.sync2);
    p->zero_pulse = static_cast<uint16_t>(d.zero_pulse);
    p->one_pulse = static_cast<uint16_t>(d.one_pulse);
    p->pilot_remaining = d.pilot_left;
    p->block_data = d.block_data >= 0 ? base + d.block_data : nullptr;
    p->data_len = d.data_len;
    p->data_pos = d.data_pos;
    p->bit_pos = d.bit_pos;
    p->pulse_half = d.pulse_half;
    p->used_bits_last = d.used_bits_last;
    p->pause_tstates = d.pause_tstates;
    p->tone_pulse = static_cast<uint16_t>(d.tone_pulse);
    p->tone_remaining = d.tone_left;
    p->pulse_lengths = d.pulse_lengths >= 0 ? base + d.pulse_lengths : nullptr;
    p->pulse_count = d.pulse_count;
    p->pulse_idx = d.pulse_idx;
    p->sample_tstates = static_cast<uint16_t>(d.sample_tstates);
    p->direct_level = static_cast<int>(d.direct_level);
    p->loop_start_offset = d.loop_start;
    p->loop_count = d.loop_count;
    p->gap_done = static_cast<int>(d.gap_done);
    return true;
}
