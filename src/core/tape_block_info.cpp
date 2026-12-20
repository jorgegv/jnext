#include "core/tape_block_info.h"

#include <cstdio>

std::string tape_text(const uint8_t* p, size_t n, bool spectrum) {
    std::string out;
    size_t chars = 0;
    for (size_t i = 0; i < n; ++i) {
        const uint8_t b = p[i];
        if (spectrum && b == 0x5E)      out += "\xE2\x86\x91";   // up arrow
        else if (spectrum && b == 0x60) out += "\xC2\xA3";       // pound
        else if (spectrum && b == 0x7F) out += "\xC2\xA9";       // copyright
        else if (b >= 0x20 && b <= 0x7E) out += static_cast<char>(b);
        else if (b == 0x0D)             out += ' ';
        else                            out += '?';
        ++chars;
    }
    // Trailing spaces trimmed (every glyph above that is not a space is
    // multi-byte or non-space ASCII, so trimming bytes trims characters).
    while (!out.empty() && out.back() == ' ') { out.pop_back(); --chars; }
    if (chars > kMaxDetailChars) {
        // Cut after kMaxDetailChars characters: step over UTF-8 continuation bytes.
        size_t pos = 0, seen = 0;
        while (pos < out.size() && seen < kMaxDetailChars) {
            ++pos;
            while (pos < out.size() && (static_cast<uint8_t>(out[pos]) & 0xC0) == 0x80) ++pos;
            ++seen;
        }
        out.resize(pos);
        out += "...";
    }
    return out;
}

std::string data_block_detail(int flag, const uint8_t* payload, size_t payload_len) {
    if (flag == 0x00 && payload_len == 17) {
        static const char* const types[] = {"Program", "Number array", "Character array", "Bytes"};
        const uint8_t t = payload[0];
        const std::string name = tape_text(payload + 1, 10, true);
        if (t < 4) return std::string(types[t]) + ": " + name;
        return "Header type " + std::to_string(t) + ": " + name;
    }
    std::string s = std::to_string(payload_len) + " bytes";
    if (flag >= 0 && flag != 0x00 && flag != 0xFF) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), ", flag $%02X", flag);
        s += buf;
    }
    return s;
}
