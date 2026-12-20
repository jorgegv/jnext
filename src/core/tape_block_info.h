#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

/// What the tape browser shows of one block: its kind and a short detail.
/// Both are display text built from untrusted tape bytes by tape_text().
struct TapeBlockInfo {
    std::string kind;
    std::string detail;
};

/// The most characters of a tape's own text shown (names, texts, archive strings).
inline constexpr size_t kMaxDetailChars = 64;

/// Tape bytes -> display text, always printable ASCII plus, with `spectrum`, the
/// Spectrum character set's three non-ASCII glyphs 0x5E (up arrow), 0x60 (pound)
/// and 0x7F (copyright) as UTF-8. 0x20..0x7E as they are, 0x0D a space, every
/// other byte '?'. Trailing spaces are trimmed; more than kMaxDetailChars
/// characters give the first kMaxDetailChars and "...". The output is therefore
/// always valid UTF-8.
std::string tape_text(const uint8_t* p, size_t n, bool spectrum);

/// The detail of a standard-data block: `flag` is the block's first byte (-1 when
/// the block is empty), `payload` the bytes between flag and checksum. A ROM
/// header (flag 0x00, 17 payload bytes) gives "<type>: <name>" (type 0 Program,
/// 1 Number array, 2 Character array, 3 Bytes, else "Header type <t>"); anything
/// else "<payload_len> bytes", with ", flag $XX" when the flag is neither 0x00
/// nor 0xFF.
std::string data_block_detail(int flag, const uint8_t* payload, size_t payload_len);
