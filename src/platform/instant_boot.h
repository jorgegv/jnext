#pragma once

// ---------------------------------------------------------------------------
// Instant boot: whether a launch starts from a recording of the firmware boot
// (GH #643).
//
// A plain Next start spends about 10 emulated seconds in the firmware before
// NextZXOS starts. With the setting on, main.cpp replaces that part by a
// recording (Emulator::instant_boot()); NextZXOS's own start-up, its autoexec and
// the menu run live. decide() is the table of when it is asked for and not given,
// free of Qt, SDL and the emulator so it is unit-testable, like fast_boot.h.
// ---------------------------------------------------------------------------

#include <cstdint>

#include "memory/contention.h"   // MachineType

namespace instant_boot {

/// What the launch looks like, resolved by main.cpp.
struct Launch {
    bool enabled = false;       ///< the resolved setting
    bool browser = false;       ///< the browser build (__EMSCRIPTEN__)
    bool next_machine = false;  ///< the resolved machine type is the Next
    bool no_card = false;       ///< --no-sdcard, or no SD card mounted: no firmware to boot
    bool program = false;       ///< --load (any format), --inject, --rzx-play: a program runs at start
};

/// The first matching reason, in this order, wins.
enum class Why { Armed, Off, Browser, NotNext, NoCard, Program };

/// The browser build declines: a recording is a synchronous boot of about two seconds, which
/// would block the page, and the NEX warm start needed a resumable recorder for that.
inline constexpr Why decide(const Launch& l)
{
    if (!l.enabled)       return Why::Off;
    if (l.browser)        return Why::Browser;
    if (!l.next_machine)  return Why::NotNext;
    if (l.no_card)        return Why::NoCard;
    if (l.program)        return Why::Program;
    return Why::Armed;
}

inline constexpr const char* why_text(Why w)
{
    switch (w) {
    case Why::Armed:   return "armed";
    case Why::Off:     return "off";
    case Why::Browser: return "not in the browser build";
    case Why::NotNext: return "not the Next machine";
    case Why::NoCard:  return "no SD card is mounted";
    case Why::Program: return "a program is loaded at start";
    }
    return "";
}

/// Fast boot's window after a restore at machine frame `frame`: it still ends at the same
/// machine frame as a real boot's, so `seconds` keeps its meaning.
inline constexpr uint32_t fast_boot_frames_after(uint32_t frames, uint32_t frame)
{
    return frames > frame ? frames - frame : 0;
}

} // namespace instant_boot
