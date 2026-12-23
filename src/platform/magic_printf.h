#pragma once

// The magic script port's `printf` (GH #652): the host side. The pure parser
// and formatter live in core/magic_script; the expression library cannot be
// reached from jnext_core, so this installs Emulator::on_magic_printf, which
// evaluates each argument through the read-only debugger facade, formats, and
// writes the raw bytes to a sink: stdout, or a file named on the command line.

#include "core/emulator.h"

#include <cstdio>
#include <string>

namespace jnext::dbg { class Debugger; }

/// The sink. Opened once per process by the frontend, so a hard reset does not
/// truncate it again. Binary mode on every platform: a "\n" stays one byte.
class MagicPrintfOutput {
public:
    MagicPrintfOutput() = default;
    MagicPrintfOutput(const MagicPrintfOutput&) = delete;
    MagicPrintfOutput& operator=(const MagicPrintfOutput&) = delete;
    ~MagicPrintfOutput() { close(); }

    /// An empty `path` is standard output. Otherwise the file is opened "wb",
    /// or "ab" when `append`. On failure `why` names the file and the reason.
    bool open(const std::string& path, bool append, std::string& why);

    /// Write and flush; false (with `why`) when either fails.
    bool write(const std::string& bytes, std::string& why);

    void close();

private:
    std::FILE*  f_ = nullptr;
    bool        owned_ = false;   // stdout is never closed
    std::string path_;
};

/// Set emu.on_magic_printf. `dbg` and `out` must outlive every cold boot (they
/// are frontend members).
void install_magic_printf(Emulator& emu, const jnext::dbg::Debugger& dbg, MagicPrintfOutput& out);
