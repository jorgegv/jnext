#pragma once

#include <functional>
#include <string>
#include <string_view>

#include "core/sdcard_provisioner.h"   // DownloadFn / ProgressFn

/// The new-version check (GH #593): one small HTTPS fetch of GitHub's "latest
/// release" reply, a strict read of its `tag_name`, and a comparison with the
/// running version. Qt-free; the GUI half is src/gui/update_checker.{h,cpp}.
///
/// The fetch is the project's own `sdcard::DownloadFn` (libcurl, WinHTTP), so no
/// networking library is added. The reply is network data: it is size-bounded,
/// only its `tag_name` is read, and that is accepted only as `[v]N.N.N`
/// (`parse_version`), so nothing else in it can reach the screen.
///
/// The API's "latest" is never a draft or a pre-release; only the tags in
/// releases.yaml become GitHub Releases, so it is the newest PUBLIC release.
namespace update_check {

constexpr const char* kLatestReleaseApi = "https://api.github.com/repos/jorgegv/jnext/releases/latest";
constexpr const char* kReleasesPage     = "https://github.com/jorgegv/jnext/releases";

/// A reply larger than this is refused unparsed (the real one is ~25 KB).
constexpr unsigned long long kMaxReply = 1024ULL * 1024ULL;

/// The URL to fetch: `$JNEXT_UPDATE_CHECK_URL` when set and non-empty, else
/// kLatestReleaseApi. A test seam (the regression library and PGO training point
/// it at a dead file:// URL, so no run touches GitHub), like
/// `$JNEXT_SDCARD_DISTRO_URL`; never documented to users.
std::string check_url();

struct Version { unsigned major = 0, minor = 0, patch = 0; };

/// `[v]N.N.N`: an optional single lowercase `v`, exactly three dot-separated
/// decimal fields of 1 to 5 digits, nothing else (no blank, sign or suffix).
bool parse_version(std::string_view s, Version& out);

/// Strictly greater, field by field (numeric, not textual).
bool is_newer(const Version& latest, const Version& running);

/// The string value of the first `"tag_name"` key that is followed (blanks
/// allowed) by `:` and a string. A scanner, not a JSON parser. Fails on a
/// non-string value, an unterminated string or any backslash escape in it.
bool latest_tag(std::string_view json, std::string& tag);

enum class Outcome { Newer, Current, Failed };

struct Result {
    Outcome     outcome = Outcome::Failed;
    std::string latest;   ///< "vX.Y.Z" re-formatted from the parsed tag, never the raw text
    std::string error;    ///< the reason, when Failed
};

/// A reply body against the running version (`MAJOR.MINOR.PATCH`).
Result evaluate(std::string_view body, std::string_view running);

/// The whole worker body: fetch `url` into `<scratch_dir>/latest.json` (the
/// ProgressFn ends the transfer once `cancelled()` is true), refuse a reply over
/// kMaxReply, read it, remove it, `evaluate` it. Never throws.
Result run(const sdcard::DownloadFn& fetch, const std::string& url, const std::string& scratch_dir,
           std::string_view running, const std::function<bool()>& cancelled);

} // namespace update_check
