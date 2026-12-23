#pragma once

// The magic script port's `exit [N]` (GH #644), taken by each frontend after
// run_frame(), before its cold-boot polls (a hard reset raised in the same
// frame reconstructs the Emulator and would drop a latched request).
//
// Header-only and toolkit-free, shared by HeadlessApp, SdlApp and QtApp.

#include "core/emulator.h"
#include "core/log.h"
#include "platform/run_end.h"

/// Fold the port's state into the frontend's exit status. An invalid line makes
/// the status 1 (polled every tick: a hard reset would drop the flag). The exit
/// rule is the script `exit`'s: a non-zero status is kept, 0 never hides an
/// earlier failure. True when the program asked to exit.
inline bool take_guest_exit(Emulator& emu, int& exit_code, RunEnd& run_end) {
    if (emu.take_magic_script_failure() && exit_code == 0) exit_code = 1;
    if (auto c = emu.take_guest_exit_request()) {
        Log::platform()->info("program requested exit {}", *c);
        if (*c != 0 || exit_code == 0) exit_code = *c;
        run_end.set(run_end::guest_exit(*c));
        return true;
    }
    return false;
}
