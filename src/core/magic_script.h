#pragma once

// The magic script port's line parser (GH #644). A program writes a command
// line to an opt-in port, one byte at a time; this class turns the bytes into
// results. Pure: no logging, no Emulator, so a suite drives it byte by byte.
//
// Grammar: a line ends at CR, LF or NUL; an empty line is ignored. Bytes are
// printable ASCII or TAB (anything else makes the line invalid); at most 255
// bytes per line (a longer one is invalid, once, and the rest of it is
// discarded). Words split on blanks; the command word is case-insensitive.
// Two commands: `exit [N]`, N decimal 0..255 (default 0), and
// `printf "FORMAT"[, EXPR]...` (the format is parsed here, the expressions are
// kept as text for the host to evaluate; render() formats the values).

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class MagicScript {
public:
    static constexpr size_t kMaxLine = 255;

    struct Result {
        enum class Kind { None, Exit, Printf, Invalid };

        // One piece of a printf format: literal bytes (escapes decoded), or a
        // conversion (conv is one of d i u x X o c s; %% is a literal '%').
        struct Piece {
            bool        literal = true;
            std::string text;          // literal: the bytes
            char        conv = 0;      // conversion: the letter
            std::string flags;         // conversion: a subset of "-+ 0#"
            int         width = -1;    // -1: none
            int         precision = -1;
        };

        Kind        kind = Kind::None;
        int         code = 0;      // Exit: the status
        std::string line;          // Exit / Printf / Invalid: the line as received (printable)
        std::string message;       // Invalid: the reason
        std::vector<Piece>       pieces;   // Printf: the format
        std::vector<std::string> args;     // Printf: the argument expressions, trimmed
    };

    /// Feed one byte; the result is not None only on the byte that ends a line.
    Result feed(uint8_t byte);

    /// Format a Printf line. `values` holds one int32 per argument (a %s one is
    /// an address); `peek` reads one byte of the guest's 64 KB view. On success
    /// `out` holds the bytes (raw, possibly with NULs) and true is returned; on
    /// failure `error` says why and `out` is empty. `capped` is set when a %s
    /// read stopped at kMaxString bytes without finding a NUL.
    static constexpr size_t kMaxString = 65536;
    static bool render(const Result& r, const std::vector<int32_t>& values,
                       const std::function<uint8_t(uint16_t)>& peek,
                       std::string& out, std::string& error, bool* capped = nullptr);

    /// Parse the conversion at `s[i] == '%'` (the next byte is not '%') into `p`.
    /// On success `i` is past the conversion letter and "" is returned; otherwise
    /// the reason, with no `printf: ` prefix. A non-zero `quote` is a byte that
    /// ends the format (the port's `"`): a conversion cut by it is an error.
    /// Shared with a debugger script's `log` (GH #653).
    static std::string parse_conversion(const std::string& s, size_t& i, Result::Piece& p, char quote = 0);

private:
    std::string buf_;
    bool        overlong_ = false;   // dropping the rest of an overlong line
    bool        bad_byte_ = false;   // a byte outside the grammar was seen
};
