// The new-version check's Qt-free half (GH #593): the version grammar, the
// comparison, the reply scanner, the size bound and the cancellable fetch.
//
// No VHDL oracle: host software. The oracles are the GitHub "latest release"
// reply (the live reply of api.github.com/repos/jorgegv/jnext/releases/latest,
// read 2026-12-01, quoted trimmed in the fixtures below: compact JSON with
// "tag_name":"v1.4.26","draft":false,"prerelease":false) and the project's own
// version rule (version.yaml: MAJOR.MINOR.PATCH, no suffix).
//
// The DownloadFn is faked: nothing here touches the network.
//
// Run: ./build/test/update_check_test

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include "core/update_check.h"
#include "../row_id.h"
#include "../test_portable.h"

namespace {

int g_total = 0, g_pass = 0, g_fail = 0;

void check(const char* id, const char* desc, bool cond, const std::string& detail = {})
{
    report_row_id(id);
    ++g_total;
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("  FAIL %s: %s", id, desc);
        if (!detail.empty()) std::printf(" [%s]", detail.c_str());
        std::printf("\n");
    }
}

using update_check::Outcome;
using update_check::Version;

bool same(const Version& a, unsigned x, unsigned y, unsigned z)
{
    return a.major == x && a.minor == y && a.patch == z;
}

// The head of the real reply, trimmed.
std::string reply(const std::string& tag)
{
    return "{\"url\":\"https://api.github.com/repos/jorgegv/jnext/releases/462064291\","
           "\"html_url\":\"https://github.com/jorgegv/jnext/releases/tag/" + tag + "\","
           "\"id\":462064291,\"author\":{\"login\":\"jorgegv\"},\"tag_name\":\"" + tag +
           "\",\"draft\":false,\"prerelease\":false,\"name\":\"JNEXT\"}";
}

std::string scratch() { return jtp::make_temp_dir("update_check_test_"); }

sdcard::DownloadFn writing(const std::string& body, std::string* saw_url = nullptr)
{
    return [body, saw_url](const std::string& url, const std::string& dest, const sdcard::ProgressFn&,
                           std::string&) {
        if (saw_url) *saw_url = url;
        std::ofstream(dest, std::ios::binary) << body;
        return true;
    };
}

} // namespace

int main()
{
    std::printf("GH #593 - the new-version check (Qt-free half)\n");
    const std::string running = "1.4.40";
    const auto never = [] { return false; };

    {   // UPD-01
        Version a, b, c, d;
        const bool ok_a = update_check::parse_version("1.4.40", a);
        const bool ok_b = update_check::parse_version("v1.5.0", b);
        const bool ok_c = update_check::parse_version("1.4.99999", c);   // the widest field (5 digits)
        const bool ok_d = update_check::parse_version("v0.99.146", d);   // 3-digit fields, as the project has shipped
        check("UPD-01", "parse_version accepts 1.4.40, v1.5.0, a 5-digit field (1.4.99999) and 3-digit ones (v0.99.146)",
              ok_a && ok_b && ok_c && ok_d && same(a, 1, 4, 40) && same(b, 1, 5, 0) && same(c, 1, 4, 99999) &&
                  same(d, 0, 99, 146));
    }
    {   // UPD-02
        const char* bad[] = {"", "v", "1.4", "1.4.40.1", "1.4.x", "v1.4.40-rc1", " 1.4.40", "1.4.40 ",
                             "+1.4.40", "-1.4.0", "1..4", "1.4.100000", "V1.4.0", "vv1.4.0"};
        std::string accepted;
        for (const char* s : bad) {
            Version v;
            if (update_check::parse_version(s, v)) accepted += std::string("[") + s + "]";
        }
        check("UPD-02", "parse_version refuses blanks, signs, suffixes, short or long forms, 6-digit fields",
              accepted.empty(), "accepted: " + accepted);
    }
    {   // UPD-03
        const Version a{1, 5, 0}, b{1, 4, 40}, c{1, 4, 26}, d{1, 10, 0}, e{1, 9, 99}, f{2, 0, 0}, g{1, 99, 99};
        check("UPD-03", "is_newer is a strict numeric comparison (1.10.0 > 1.9.99, equal is not newer)",
              update_check::is_newer(a, b) && !update_check::is_newer(b, b) && !update_check::is_newer(c, b) &&
                  update_check::is_newer(d, e) && update_check::is_newer(f, g));
    }
    {   // UPD-04
        std::string t1, t2;
        const bool a = update_check::latest_tag(reply("v1.4.26"), t1);
        const bool b = update_check::latest_tag("{\n  \"tag_name\" :\n   \"v1.4.26\",\n  \"draft\": false\n}", t2);
        check("UPD-04", "latest_tag reads the compact real reply and a pretty-printed one",
              a && b && t1 == "v1.4.26" && t2 == "v1.4.26");
    }
    {   // UPD-05
        const std::string body =
            "{\"body\":\"see \\\"tag_name\\\":\\\"v9.9.9\\\" in the notes\",\"tag_name\":\"v1.4.26\"}";
        std::string t;
        const bool ok = update_check::latest_tag(body, t);
        check("UPD-05", "a tag_name escaped inside the release notes before the real key is not matched",
              ok && t == "v1.4.26", t);
    }
    {   // UPD-06
        const char* bad[] = {
            "{\"id\":1}", "{\"tag_name\":null}", "{\"tag_name\":123}", "{\"tag_name\":\"v1.4.2", "",
            "{\"message\":\"API rate limit exceeded for 1.2.3.4.\",\"documentation_url\":\"https://docs.github.com/\"}",
            "<html><head><title>Sign in</title></head><body>tag_name</body></html>",
            "{\"tag_name\":\"v1\\u002e4.0\"}"};
        std::string accepted;
        for (const char* s : bad) {
            std::string t;
            if (update_check::latest_tag(s, t)) accepted += std::string("[") + s + "]";
        }
        check("UPD-06", "latest_tag fails on a missing key, a non-string value, an unterminated value, an escape, an error JSON or HTML",
              accepted.empty(), "accepted: " + accepted);
    }
    {   // UPD-07
        const auto n = update_check::evaluate(reply("v1.5.0"), running);
        const auto c = update_check::evaluate(reply("v1.4.40"), running);
        const auto o = update_check::evaluate(reply("v1.4.26"), running);
        const auto w = update_check::evaluate(reply("nightly"), running);
        const auto m = update_check::evaluate(reply("<b>v9.0.0</b>"), running);
        check("UPD-07", "evaluate: newer, equal, older, a word and markup as the tag",
              n.outcome == Outcome::Newer && n.latest == "v1.5.0" && c.outcome == Outcome::Current &&
                  o.outcome == Outcome::Current && w.outcome == Outcome::Failed &&
                  w.error.find("nightly") != std::string::npos && m.outcome == Outcome::Failed &&
                  m.latest.empty());
    }
    {   // UPD-08
        const std::string dir = scratch();
        std::string saw;
        const auto r = update_check::run(writing(reply("v1.5.0"), &saw), "https://x.example/latest", dir,
                                         running, never);
        const bool gone = !std::filesystem::exists(std::filesystem::path(dir) / "latest.json");
        check("UPD-08", "run fetches the given url, reads the reply and removes the file",
              r.outcome == Outcome::Newer && r.latest == "v1.5.0" && saw == "https://x.example/latest" && gone);
        std::filesystem::remove_all(dir);
    }
    {   // UPD-09
        const std::string dir = scratch();
        const sdcard::DownloadFn fail = [](const std::string&, const std::string&, const sdcard::ProgressFn&,
                                           std::string& err) {
            err = "the server's name could not be found";
            return false;
        };
        const auto r = update_check::run(fail, "u", dir, running, never);
        check("UPD-09", "run reports a failed fetch with its reason",
              r.outcome == Outcome::Failed &&
                  r.error.find("the server's name could not be found") != std::string::npos, r.error);
        std::filesystem::remove_all(dir);
    }
    {   // UPD-10
        const std::string dir = scratch();
        std::string body = reply("v9.0.0");
        body.resize(update_check::kMaxReply + 1, ' ');
        const auto r = update_check::run(writing(body), "u", dir, running, never);
        check("UPD-10", "run refuses a reply over 1 MiB unparsed",
              r.outcome == Outcome::Failed && r.error.find("reply too large") != std::string::npos, r.error);
        std::filesystem::remove_all(dir);
    }
    {   // UPD-11
        const std::string dir = scratch();
        int calls = 0;
        const sdcard::DownloadFn spy = [&](const std::string&, const std::string&, const sdcard::ProgressFn&,
                                           std::string&) { ++calls; return true; };
        const auto pre = update_check::run(spy, "u", dir, running, [] { return true; });

        // The fetch calls its ProgressFn up to 50 times and raises the flag after the third call.
        bool flag = false, saw_false = false;
        int ticks = 0, false_at = -1;
        const sdcard::DownloadFn loop = [&](const std::string&, const std::string&, const sdcard::ProgressFn& p,
                                            std::string& err) {
            for (int i = 1; i <= 50; ++i) {
                ticks = i;
                if (!p(0, 0)) { saw_false = true; false_at = i; err = "cancelled by user"; return false; }
                if (i == 3) flag = true;
            }
            return false;
        };
        const auto mid = update_check::run(loop, "u", dir, running, [&] { return flag; });
        check("UPD-11", "run is cancelled before the fetch, and its ProgressFn stops the fetch once cancelled()",
              pre.outcome == Outcome::Failed && calls == 0 && mid.outcome == Outcome::Failed && saw_false &&
                  false_at == 4 && ticks == 4,
              "false_at=" + std::to_string(false_at));
        std::filesystem::remove_all(dir);
    }
    {   // UPD-12
        const char* old = std::getenv("JNEXT_UPDATE_CHECK_URL");
        const std::string saved = old ? old : "";
        jtp::unset_env("JNEXT_UPDATE_CHECK_URL");
        const std::string a = update_check::check_url();
        jtp::set_env("JNEXT_UPDATE_CHECK_URL", "file:///x");
        const std::string b = update_check::check_url();
        jtp::set_env("JNEXT_UPDATE_CHECK_URL", "");
        const std::string c = update_check::check_url();
        if (old) jtp::set_env("JNEXT_UPDATE_CHECK_URL", saved.c_str()); else jtp::unset_env("JNEXT_UPDATE_CHECK_URL");
        const std::string api = "https://api.github.com/repos/jorgegv/jnext/releases/latest";
        check("UPD-12", "check_url: the API by default, the env override when set, the API when empty",
              a == api && b == "file:///x" && c == api, a + " | " + b + " | " + c);
    }

    {   // UPD-13
        const std::string dir = scratch();
        std::string pad = reply("v99.0.0");
        pad.resize(256 * 1024, ' ');                       // a realistic, grown reply
        std::string edge = reply("v99.0.0");
        edge.resize(update_check::kMaxReply, ' ');         // exactly the cap
        const auto a = update_check::run(writing(pad), "u", dir, running, never);
        const auto b = update_check::run(writing(edge), "u", dir, running, never);
        check("UPD-13", "run accepts a valid reply padded to 256 KB and one of exactly kMaxReply bytes (Newer)",
              a.outcome == Outcome::Newer && b.outcome == Outcome::Newer && update_check::kMaxReply >= 1024 * 1024,
              a.error + " | " + b.error);
        std::filesystem::remove_all(dir);
    }
    {   // UPD-14
        const char* bodies[] = {
            "{\"name\":\"tag_name\",\"tag_name\":\"v1.4.26\"}",       // a value spelled tag_name before the key
            "{\"n\":\"a\\\"tag_name\",\"tag_name\":\"v1.4.26\"}",   // an escaped quote closing into a match
            "{\"tag_name\":null,\"tag_name\":\"v1.4.26\"}"};            // a non-string first, then the real key
        std::string bad;
        for (const char* b : bodies) {
            std::string t;
            if (!update_check::latest_tag(b, t) || t != "v1.4.26") bad += std::string("[") + b + "]";
        }
        check("UPD-14", "latest_tag skips a non-key tag_name and a non-string value, then reads the real key",
              bad.empty(), bad);
    }
    {   // UPD-15
        const std::string dir = scratch();
        bool at_cap_goes_on = false, over_stops = false;
        const sdcard::DownloadFn big = [&](const std::string&, const std::string& dest, const sdcard::ProgressFn& p,
                                           std::string& err) {
            std::ofstream(dest, std::ios::binary) << reply("v99.0.0");
            at_cap_goes_on = p(update_check::kMaxReply, 0);
            over_stops = !p(update_check::kMaxReply + 1, 0);
            if (over_stops) { err = "cancelled by user"; return false; }
            return true;
        };
        const auto r = update_check::run(big, "u", dir, running, never);
        check("UPD-15", "the ProgressFn ends the transfer once more than kMaxReply bytes arrived (not at kMaxReply), and the run says the reply is too large",
              at_cap_goes_on && over_stops && r.outcome == Outcome::Failed && r.error.find("reply too large") != std::string::npos, r.error);
        std::filesystem::remove_all(dir);
    }

    std::printf("\n==============================================\n");
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n", g_total, g_pass, g_fail, 0);
    return g_fail == 0 ? 0 : 1;
}
