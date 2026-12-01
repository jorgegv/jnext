#include "core/update_check.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <iterator>
#include <system_error>
#include <filesystem>

namespace update_check {

std::string check_url()
{
    const char* e = std::getenv("JNEXT_UPDATE_CHECK_URL");
    return (e && *e) ? std::string(e) : std::string(kLatestReleaseApi);
}

bool parse_version(std::string_view s, Version& out)
{
    if (!s.empty() && s.front() == 'v') s.remove_prefix(1);
    unsigned f[3] = {0, 0, 0};
    for (int i = 0; i < 3; ++i) {
        size_t n = 0;
        unsigned v = 0;
        while (n < s.size() && s[n] >= '0' && s[n] <= '9') {
            v = v * 10 + static_cast<unsigned>(s[n] - '0');
            if (++n > 5) return false;
        }
        if (n == 0) return false;
        f[i] = v;
        s.remove_prefix(n);
        if (i < 2) {
            if (s.empty() || s.front() != '.') return false;
            s.remove_prefix(1);
        }
    }
    if (!s.empty()) return false;
    out = {f[0], f[1], f[2]};
    return true;
}

bool is_newer(const Version& l, const Version& r)
{
    if (l.major != r.major) return l.major > r.major;
    if (l.minor != r.minor) return l.minor > r.minor;
    return l.patch > r.patch;
}

namespace {
bool is_json_blank(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
}

bool latest_tag(std::string_view json, std::string& tag)
{
    static constexpr std::string_view key = "\"tag_name\"";
    size_t from = 0;
    for (;;) {
        const size_t k = json.find(key, from);
        if (k == std::string_view::npos) return false;
        from = k + 1;
        size_t p = k + key.size();
        while (p < json.size() && is_json_blank(json[p])) ++p;
        if (p >= json.size() || json[p] != ':') continue;
        ++p;
        while (p < json.size() && is_json_blank(json[p])) ++p;
        if (p >= json.size() || json[p] != '"') continue;
        ++p;
        const size_t end = json.find('"', p);
        if (end == std::string_view::npos) return false;
        const std::string_view v = json.substr(p, end - p);
        if (v.find('\\') != std::string_view::npos) return false;
        tag.assign(v);
        return true;
    }
}

namespace {
Result failed(std::string why)
{
    Result r;
    r.outcome = Outcome::Failed;
    r.error = std::move(why);
    return r;
}
}

Result evaluate(std::string_view body, std::string_view running)
{
    std::string tag;
    if (!latest_tag(body, tag)) return failed("no tag_name in the reply");
    Version latest, now;
    if (!parse_version(tag, latest)) {
        // The tag is network data: name it only when it is plain printable ASCII.
        std::string shown;
        for (char c : tag.substr(0, 40)) shown += (c >= 0x20 && c < 0x7f) ? c : '?';
        return failed("tag '" + shown + "' is not a version");
    }
    if (!parse_version(running, now)) return failed("the running version is not N.N.N");
    Result r;
    r.latest = "v" + std::to_string(latest.major) + "." + std::to_string(latest.minor) + "." +
               std::to_string(latest.patch);
    r.outcome = is_newer(latest, now) ? Outcome::Newer : Outcome::Current;
    return r;
}

Result run(const sdcard::DownloadFn& fetch, const std::string& url, const std::string& scratch_dir,
           std::string_view running, const std::function<bool()>& cancelled)
{
    try {
        if (cancelled && cancelled()) return failed("cancelled");
        const std::filesystem::path file = std::filesystem::path(scratch_dir) / "latest.json";
        std::string err;
        // The transfer itself is bounded too: past kMaxReply bytes the ProgressFn ends it.
        bool too_big = false;
        const sdcard::ProgressFn progress = [&](uint64_t got, uint64_t) {
            if (got > kMaxReply) too_big = true;
            return !too_big && !(cancelled && cancelled());
        };
        const bool fetched = fetch(url, file.string(), progress, err);
        if (too_big) {
            std::error_code rm;
            std::filesystem::remove(file, rm);
            return failed("reply too large");
        }
        if (!fetched) return failed(err.empty() ? "download failed" : err);
        std::error_code ec;
        const auto size = std::filesystem::file_size(file, ec);
        if (ec) return failed("no reply file");
        if (size > kMaxReply) {
            std::filesystem::remove(file, ec);
            return failed("reply too large");
        }
        std::string body;
        {
            std::ifstream in(file, std::ios::binary);
            body.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        std::filesystem::remove(file, ec);
        return evaluate(body, running);
    } catch (const std::exception& e) {
        return failed(e.what());
    }
}

} // namespace update_check
