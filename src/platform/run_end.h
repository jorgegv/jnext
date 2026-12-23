#pragma once

// What ended a frontend's run, so the error for a --delayed-screenshot or
// --delayed-snapshot that was asked for and never taken names the real cause
// (GH #622). Each frontend owns one RunEnd and records the cause where its
// loop ends; shutdown() reads it. The FIRST cause wins: a signal arriving
// during the teardown that follows an automatic exit must not relabel it.
//
// Header-only and toolkit-free, shared by HeadlessApp, SdlApp and QtApp.

#include <string>
#include <utility>

namespace run_end {

inline std::string auto_exit()                { return "--delayed-automatic-exit fired"; }
inline std::string script(int status)         { return "a script exit (status " + std::to_string(status) + ") ended the run"; }
inline std::string guest_exit(int status)     { return "the program's magic script exit (status " + std::to_string(status) + ") ended the run"; }
inline std::string signal(const char* name)   { return std::string(name) + " ended the run"; }
inline std::string window_closed()            { return "closing the window ended the run"; }
inline std::string benchmark()                { return "--benchmark ended the run"; }
inline std::string startup_error()            { return "the error above ended the run"; }

}  // namespace run_end

class RunEnd {
public:
    /// Record why the run ended. A no-op once a cause is recorded.
    void set(std::string cause) {
        if (cause_.empty()) cause_ = std::move(cause);
    }
    /// The recorded cause, or `fallback` when no site recorded one.
    const std::string& cause_or(const std::string& fallback) const {
        return cause_.empty() ? fallback : cause_;
    }

private:
    std::string cause_;
};

/// The missed-capture error. `head` is "--delayed-screenshot: NO screenshot was
/// written to 'F' (layers: L)" or "--delayed-snapshot: NO snapshot was written
/// to 'F'"; `noun` is "capture" or "save". frames_left > 0: the run ended
/// before the point came due; otherwise it came due and was never taken.
inline std::string missed_capture_message(const std::string& head, const std::string& cause,
                                          long long frames_left, const char* noun) {
    std::string m = head + "; " + cause;
    if (frames_left > 0)
        m += " " + std::to_string(frames_left) + " frame(s) before the " + noun + " was due.";
    else
        m += std::string(" with the ") + noun + " still pending.";
    return m + " Exiting non-zero.";
}
