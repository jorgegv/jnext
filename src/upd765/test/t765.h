// SPDX-License-Identifier: GPL-3.0-or-later
// The row reporter of the library's suites. Each row is one check() with a
// literal ID. When the environment variable T765_ROW_IDS_ENV names a file, each
// row also appends its ID there, so that an outer harness can count them.
#pragma once

#include <cstdio>
#include <cstdlib>
#include <string>

#ifndef T765_ROW_IDS_ENV
#define T765_ROW_IDS_ENV "UPD765_TEST_ROW_IDS"
#endif

namespace t765 {

inline int total = 0, passed = 0, failed = 0;

inline void report_row_id(const char* id)
{
    static std::FILE* const out = [] {
        const char* path = std::getenv(T765_ROW_IDS_ENV);
        return (path && *path) ? std::fopen(path, "ab") : nullptr;  // binary: no CRLF
    }();
    if (out) {
        std::fprintf(out, "%s\n", id);
        std::fflush(out);
    }
}

inline void check(const char* id, const char* description, bool ok, const std::string& detail = "")
{
    report_row_id(id);
    ++total;
    if (ok) {
        ++passed;
    } else {
        ++failed;
        std::printf("  FAIL %s: %s%s%s\n", id, description, detail.empty() ? "" : " | ",
                    detail.c_str());
    }
}

inline std::string hex(const std::uint8_t* p, std::size_t n)
{
    std::string s;
    char buf[4];
    for (std::size_t i = 0; i < n; ++i) {
        std::snprintf(buf, sizeof buf, "%02X ", p[i]);
        s += buf;
    }
    return s;
}
template <class V>
std::string hex(const V& v)
{
    return hex(v.data(), v.size());
}

inline int summary()
{
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n", total, passed, failed, 0);
    return failed ? 1 : 0;
}

}  // namespace t765
