#pragma once

// ---------------------------------------------------------------------------
// File > Recent Files list logic (GH #406), kept free of Qt so a Linux unit
// test reaches every rule; MainWindow holds the QStringList that
// AppConfigData persists and calls these on its std::string copy.
//
// The list is most-recent-first and capped at kMax. Two spellings of one file
// (a symlink, "a/../b") are one entry: entries are compared by key(), which is
// the canonical path while the file exists and, when it does not, the weakly
// canonical one (symlinks resolved as far as the path exists, the rest
// lexically normalised), so a vanished file is still removable.
// ---------------------------------------------------------------------------

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace recent_files {

inline constexpr std::size_t kMax = 10;

using List = std::vector<std::string>;

/// The absolute, lexically normalised form (what key() falls back to).
inline std::string normalise(const std::string& path)
{
    std::error_code ec;
    std::filesystem::path p = std::filesystem::absolute(path, ec);
    if (ec) return path;
    return p.lexically_normal().string();
}

/// The identity two spellings of one file share.
inline std::string key(const std::string& path)
{
    std::error_code ec;
    std::filesystem::path c = std::filesystem::canonical(path, ec);
    if (!ec) return c.string();
    // Vanished file: still resolve symlinks in the part that exists, so it
    // keys like the same spelling of a file that does (/var -> /private/var).
    ec.clear();
    c = std::filesystem::weakly_canonical(normalise(path), ec);
    return ec ? normalise(path) : c.string();
}

/// Record a successful load: `path` goes to the front, any earlier spelling of
/// the same file is dropped, and the list is cut to kMax.
inline void push(List& list, const std::string& path)
{
    if (path.empty()) return;
    const std::string k = key(path);
    for (auto it = list.begin(); it != list.end();) {
        if (key(*it) == k) it = list.erase(it);
        else ++it;
    }
    // Stored as given, made absolute but NOT folded: a lexical "link/../x"
    // crosses the symlink, and a canonical path would freeze a re-pointed
    // symlink (latest.nex) at its old target. The OS resolves it at open time.
    std::error_code ec;
    const std::filesystem::path abs = std::filesystem::absolute(path, ec);
    list.insert(list.begin(), ec ? path : abs.string());
    if (list.size() > kMax) list.resize(kMax);
}

/// Drop `path` (any spelling of it) from the list.
inline void remove(List& list, const std::string& path)
{
    const std::string k = key(path);
    for (auto it = list.begin(); it != list.end();) {
        if (key(*it) == k) it = list.erase(it);
        else ++it;
    }
}

/// What a load dialog is seeded with: the most recent file, when it still
/// exists and sits in `last_dir` (or `last_dir` is empty), so the dialog opens
/// with that file selected; otherwise `last_dir` itself (the pre-#406 seed).
/// A file recorded from another directory is not offered, because the user's
/// last browse (last_dir) has moved on from it.
inline std::string dialog_seed(const List& list, const std::string& last_dir)
{
    if (list.empty()) return last_dir;
    const std::string& f = list.front();
    std::error_code ec;
    if (!std::filesystem::is_regular_file(f, ec)) return last_dir;
    // "link/../x": Qt folds ".." lexically when it seeds a dialog, which would
    // preselect a different file, so such an entry offers its folder only.
    if (key(normalise(f)) != key(f)) return last_dir;
    if (!last_dir.empty() &&
        key(std::filesystem::path(f).parent_path().string()) != key(last_dir))
        return last_dir;
    return f;
}

// ---------------------------------------------------------------------------
// Reload on change (GH #616): the newest entry is polled and, once its file
// has changed and then held still for one poll, Reload Last File is run.
// Pure state machine, so the rules are tested on every OS; MainWindow takes
// the stamps (QFileInfo, so a non-ASCII path works on Windows) and the timer.
// ---------------------------------------------------------------------------

/// What a poll saw of one file. Any difference between two stamps is a change.
struct Stamp {
    bool    exists   = false;   ///< a regular file (a directory, FIFO or dangling link is "not there")
    int64_t size     = 0;
    int64_t mtime_ms = 0;
    bool operator==(const Stamp& o) const {
        return exists == o.exists && size == o.size && mtime_ms == o.mtime_ms;
    }
    bool operator!=(const Stamp& o) const { return !(*this == o); }
};

struct Watch {
    std::string path;
    Stamp       baseline;   ///< the state already loaded (or deliberately ignored)
    Stamp       last;       ///< the previous poll's, for the debounce
};

/// One poll of `path` (the newest entry) with its current stamp; true = reload
/// now. A newly watched path is never reloaded on sight; a missing file never
/// is (reloading it would drop it from the list); a changed one only when the
/// stamp is the same as at the previous poll (the build has stopped writing).
inline bool poll(Watch& w, const std::string& path, const Stamp& now)
{
    if (path.empty()) { w = Watch{}; return false; }
    if (path != w.path) { w = Watch{path, now, now}; return false; }
    if (!now.exists) { w.last = now; return false; }
    if (now == w.baseline) { w.last = now; return false; }
    if (now != w.last) { w.last = now; return false; }
    w.baseline = now;
    return true;
}

/// Make `now` the baseline: a change jnext made itself is not one to reload. (`last` needs no
/// update: a poll that equals the baseline returns before it is read, and sets it.)
inline void rebaseline(Watch& w, const Stamp& now)
{
    w.baseline = now;
}

}  // namespace recent_files
