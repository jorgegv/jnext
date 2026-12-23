#pragma once

// The magic script port's line parser (GH #644). A program writes a command
// line to an opt-in port, one byte at a time; this class turns the bytes into
// results. Pure: no logging, no Emulator, so a suite drives it byte by byte.
//
// Grammar: a line ends at CR, LF or NUL; an empty line is ignored. Bytes are
// printable ASCII or TAB (anything else makes the line invalid); at most 255
// bytes per line (a longer one is invalid, once, and the rest of it is
// discarded). Words split on blanks; the command word is case-insensitive.
// The only command is `exit [N]`, N decimal 0..255 (default 0).

#include <cstdint>
#include <string>

class MagicScript {
public:
    static constexpr size_t kMaxLine = 255;

    struct Result {
        enum class Kind { None, Exit, Invalid };
        Kind        kind = Kind::None;
        int         code = 0;      // Exit: the status
        std::string line;          // Exit / Invalid: the line as received (printable)
        std::string message;       // Invalid: the reason
    };

    /// Feed one byte; the result is not None only on the byte that ends a line.
    Result feed(uint8_t byte);

private:
    std::string buf_;
    bool        overlong_ = false;   // dropping the rest of an overlong line
    bool        bad_byte_ = false;   // a byte outside the grammar was seen
};
