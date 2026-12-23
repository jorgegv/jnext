#include "core/magic_script.h"

#include <vector>

namespace {

std::string lower(std::string s) {
    for (auto& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c | 0x20);   // ASCII only: no locale
    return s;
}

// The line as received, non-printables as \xNN (it goes into a log).
std::string printable(const std::string& s) {
    std::string out;
    for (unsigned char c : s) {
        if ((c >= 0x20 && c <= 0x7E)) { out += static_cast<char>(c); continue; }
        static const char* hex = "0123456789ABCDEF";
        out += "\\x";
        out += hex[c >> 4];
        out += hex[c & 15];
    }
    return out;
}

}  // namespace

MagicScript::Result MagicScript::feed(uint8_t byte) {
    Result r;
    if (byte == '\r' || byte == '\n' || byte == 0) {
        const bool was_overlong = overlong_;
        const bool was_bad      = bad_byte_;
        std::string line        = std::move(buf_);
        buf_.clear();
        overlong_ = false;
        bad_byte_ = false;

        if (was_overlong) {
            r.kind = Result::Kind::Invalid;
            r.message = "line longer than 255 bytes";
            r.line = printable(line);
            return r;
        }
        if (line.empty() && !was_bad) return r;        // CRLF's second half, a lone NUL
        r.line = printable(line);
        if (was_bad) {
            r.kind = Result::Kind::Invalid;
            r.message = "byte outside printable ASCII";
            return r;
        }

        std::vector<std::string> words;
        std::string cur;
        for (char c : line) {
            if (c == ' ' || c == '\t') {
                if (!cur.empty()) { words.push_back(cur); cur.clear(); }
            } else {
                cur += c;
            }
        }
        if (!cur.empty()) words.push_back(cur);
        if (words.empty()) return r;                   // blanks only

        if (lower(words[0]) != "exit") {
            r.kind = Result::Kind::Invalid;
            r.message = "unknown command '" + words[0] + "'";
            return r;
        }
        if (words.size() > 2) {
            r.kind = Result::Kind::Invalid;
            r.message = "exit takes at most one argument";
            return r;
        }
        int code = 0;
        if (words.size() == 2) {
            const std::string& a = words[1];
            for (char c : a) {
                if (c < '0' || c > '9') {
                    r.kind = Result::Kind::Invalid;
                    r.message = "exit argument '" + a + "' is not a decimal number";
                    return r;
                }
                code = code * 10 + (c - '0');
                if (code > 255) {
                    r.kind = Result::Kind::Invalid;
                    r.message = "exit argument '" + a + "' is above 255";
                    return r;
                }
            }
        }
        r.kind = Result::Kind::Exit;
        r.code = code;
        return r;
    }

    if (overlong_) return r;
    if (buf_.size() >= kMaxLine) {                     // this is byte 256
        overlong_ = true;
        return r;
    }
    if (!(byte >= 0x20 && byte <= 0x7E) && byte != '\t') bad_byte_ = true;
    buf_ += static_cast<char>(byte);
    return r;
}
