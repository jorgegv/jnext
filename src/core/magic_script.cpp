#include "core/magic_script.h"

#include <cstdio>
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

bool is_blank(char c) { return c == ' ' || c == '\t'; }

int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && is_blank(s[b])) ++b;
    while (e > b && is_blank(s[e - 1])) --e;
    return s.substr(b, e - b);
}

// Parse `"FORMAT"[, EXPR]...` (`rest` is the line after the command word).
// Fills pieces/args; returns an empty string, or the reason it is invalid.
std::string parse_printf(const std::string& rest, MagicScript::Result& r) {
    using Piece = MagicScript::Result::Piece;
    size_t i = 0;
    while (i < rest.size() && is_blank(rest[i])) ++i;
    if (i >= rest.size() || rest[i] != '"') return "printf needs a quoted format";
    ++i;
    std::string lit;
    auto flush = [&] {
        if (lit.empty()) return;
        Piece p;
        p.text = lit;
        r.pieces.push_back(p);
        lit.clear();
    };
    bool closed = false;
    size_t convs = 0;
    while (i < rest.size()) {
        const char c = rest[i];
        if (c == '"') { closed = true; ++i; break; }
        if (c == '\\') {
            if (i + 1 >= rest.size()) return "printf: format ends in a backslash";
            const char e = rest[i + 1];
            if (e == 'n')       { lit += '\n'; i += 2; }
            else if (e == 't')  { lit += '\t'; i += 2; }
            else if (e == '\\') { lit += '\\'; i += 2; }
            else if (e == '"')  { lit += '"';  i += 2; }
            else if (e == 'x') {
                const int h = (i + 2 < rest.size()) ? hexval(rest[i + 2]) : -1;
                const int l = (i + 3 < rest.size()) ? hexval(rest[i + 3]) : -1;
                if (h < 0 || l < 0) return "printf: \\x needs two hex digits";
                lit += static_cast<char>(h * 16 + l);
                i += 4;
            } else {
                return std::string("printf: unknown escape '\\") + e + "'";
            }
            continue;
        }
        if (c != '%') { lit += c; ++i; continue; }

        // A conversion: %[flags][width][.precision]conv
        if (i + 1 < rest.size() && rest[i + 1] == '%') { lit += '%'; i += 2; continue; }
        Piece p;
        const std::string why = MagicScript::parse_conversion(rest, i, p, '"');
        if (!why.empty()) return "printf: " + why;
        flush();
        r.pieces.push_back(p);
        ++convs;
    }
    if (!closed) return "printf: the format has no closing quote";
    flush();

    // Arguments: blanks, or `, EXPR` repeated, split at top-level commas.
    while (i < rest.size() && is_blank(rest[i])) ++i;
    if (i < rest.size()) {
        if (rest[i] != ',') return "printf: expected ',' after the format";
        int depth = 0;
        std::string cur;
        for (++i; i <= rest.size(); ++i) {
            const bool end = i == rest.size();
            const char c = end ? ',' : rest[i];
            if (!end && (c == '[' || c == '(')) ++depth;
            if (!end && (c == ']' || c == ')')) {
                if (--depth < 0) return "printf: unbalanced bracket in an argument";
            }
            if (c == ',' && depth == 0) {
                const std::string a = trim(cur);
                if (a.empty()) return "printf: empty argument";
                r.args.push_back(a);
                cur.clear();
                continue;
            }
            cur += c;
        }
        if (depth != 0) return "printf: unbalanced bracket in an argument";
    }
    if (convs != r.args.size())
        return "printf: " + std::to_string(convs) + " conversions, " +
               std::to_string(r.args.size()) + " arguments";
    return {};
}

}  // namespace

// The conversion at s[i] == '%' (the next byte is not '%'). On success `i` is past
// the conversion letter and "" is returned; otherwise the reason, with no prefix.
// `quote`, when non-zero, is a byte that ends the format: a conversion cut by it
// is "format ends inside a conversion".
std::string MagicScript::parse_conversion(const std::string& rest, size_t& i, Result::Piece& p, char quote) {
    const size_t start = i;
    ++i;
    p.literal = false;
    while (i < rest.size() && std::string("-+ 0#").find(rest[i]) != std::string::npos)
        p.flags += rest[i++];
    auto number = [&](int& out) {
        long v = 0;
        while (i < rest.size() && rest[i] >= '0' && rest[i] <= '9') {
            v = v * 10 + (rest[i++] - '0');
            if (v > 65535) return false;
        }
        out = static_cast<int>(v);
        return true;
    };
    bool has_width = i < rest.size() && rest[i] >= '0' && rest[i] <= '9';
    if (has_width) {
        int w = 0;
        if (!number(w)) return "width above 65535 in '" + rest.substr(start, i - start) + "'";
        p.width = w;
    }
    if (i < rest.size() && rest[i] == '.') {
        ++i;
        int pr = 0;
        if (!number(pr)) return "precision above 65535 in '" + rest.substr(start, i - start) + "'";
        p.precision = pr;
    }
    if (i >= rest.size()) return "format ends inside a conversion";
    if (quote != 0 && rest[i] == quote) return "format ends inside a conversion";
    const char conv = rest[i++];
    if (std::string("diuxXocs").find(conv) == std::string::npos)
        return "conversion '" + rest.substr(start, i - start) + "' is not supported";
    p.conv = conv;
    const std::string spec = rest.substr(start, i - start);
    if (p.flags.find('#') != std::string::npos && std::string("diucs").find(conv) != std::string::npos)
        return "flag '#' is undefined for '" + spec + "'";
    if (p.flags.find('0') != std::string::npos && (conv == 'c' || conv == 's'))
        return "flag '0' is undefined for '" + spec + "'";
    if (p.precision >= 0 && conv == 'c')
        return "a precision is undefined for '" + spec + "'";
    return {};
}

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

        if (lower(words[0]) == "printf") {
            size_t p = 0;
            while (p < line.size() && is_blank(line[p])) ++p;
            const std::string rest = line.substr(p + 6);
            const std::string why = parse_printf(rest, r);
            if (!why.empty()) {
                r.kind = Result::Kind::Invalid;
                r.message = why;
                r.pieces.clear();
                r.args.clear();
            } else {
                r.kind = Result::Kind::Printf;
            }
            return r;
        }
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

bool MagicScript::render(const Result& r, const std::vector<int32_t>& values,
                         const std::function<uint8_t(uint16_t)>& peek,
                         std::string& out, std::string& error, bool* capped) {
    out.clear();
    error.clear();
    if (capped) *capped = false;
    size_t arg = 0;
    std::string res;
    for (const Result::Piece& p : r.pieces) {
        if (p.literal) { res += p.text; continue; }
        if (arg >= values.size()) { error = "printf: missing value"; return false; }
        const int32_t v = values[arg++];
        const bool left = p.flags.find('-') != std::string::npos;
        std::string body;
        if (p.conv == 'c' || p.conv == 's') {
            if (p.conv == 'c') {
                body.assign(1, static_cast<char>(static_cast<uint8_t>(v & 0xFF)));
            } else {
                if (v < 0 || v > 0xFFFF) {
                    error = "printf: %s address " + std::to_string(v) + " is outside 0..0xFFFF";
                    return false;
                }
                uint16_t a = static_cast<uint16_t>(v);
                const size_t limit = p.precision >= 0 ? static_cast<size_t>(p.precision) : kMaxString;
                bool nul = false;
                while (body.size() < limit) {
                    const uint8_t b = peek(a++);
                    if (b == 0) { nul = true; break; }
                    body += static_cast<char>(b);
                }
                if (!nul && p.precision < 0 && capped) *capped = true;
            }
            const size_t w = p.width > 0 ? static_cast<size_t>(p.width) : 0;
            if (body.size() < w) {
                const std::string pad(w - body.size(), ' ');
                body = left ? body + pad : pad + body;
            }
            res += body;
            continue;
        }
        std::string spec = "%" + p.flags;
        if (p.width >= 0) spec += std::to_string(p.width);
        if (p.precision >= 0) spec += "." + std::to_string(p.precision);
        spec += p.conv;
        const bool is_signed = p.conv == 'd' || p.conv == 'i';
        const int n = is_signed ? std::snprintf(nullptr, 0, spec.c_str(), static_cast<int>(v))
                                : std::snprintf(nullptr, 0, spec.c_str(), static_cast<unsigned>(v));
        if (n < 0) { error = "printf: cannot format '" + spec + "'"; return false; }
        std::string buf(static_cast<size_t>(n) + 1, '\0');
        if (is_signed) std::snprintf(&buf[0], buf.size(), spec.c_str(), static_cast<int>(v));
        else           std::snprintf(&buf[0], buf.size(), spec.c_str(), static_cast<unsigned>(v));
        res.append(buf, 0, static_cast<size_t>(n));
    }
    out = std::move(res);
    return true;
}
