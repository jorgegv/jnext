#pragma once

#include <string>

#include "core/emulator.h"
#include "peripheral/plus3_floppy.h"
#include "core/log.h"

/// The end of a session (GH #657): with --disk-save (floppy.save_on_exit) write every changed
/// floppy disk back to its file, else say which ones are lost. False when a save failed.
inline bool floppy_at_exit(Emulator& emu)
{
    const Plus3Floppy* floppy = emu.floppy();
    if (!floppy) return true;
    bool ok = true;
    for (int d = 0; d < Plus3Floppy::kDrives; ++d) {
        if (!floppy->modified(d)) continue;
        const char letter = d ? 'B' : 'A';
        if (!emu.config().floppy_save_on_exit) {
            Log::emulator()->warn("floppy {}: the changes to '{}' were not saved (--disk-save saves them)",
                                  letter, floppy->medium(d).path);
            continue;
        }
        std::string why;
        if (emu.floppy_save(d, why)) continue;
        Log::emulator()->error("floppy {}: '{}' was not saved: {}", letter, floppy->medium(d).path, why);
        ok = false;
    }
    return ok;
}
