#include "core/fat_time.h"

#include <chrono>
#include <ctime>

extern "C" {
#include "third_party/fatfs/ff.h"
}

namespace {
// The date FatFs wrote when it was built with FF_FS_NORTC = 1: FF_NORTC_* in ffconf.h, 00:00:00
// (2025-06-01). Provisioning's byte-reproducible hash gate depends on it.
constexpr uint32_t kDefaultFatTime = static_cast<uint32_t>(FF_NORTC_YEAR - 1980) << 25 |
                                     static_cast<uint32_t>(FF_NORTC_MON) << 21 |
                                     static_cast<uint32_t>(FF_NORTC_MDAY) << 16;
thread_local uint32_t t_fat_time = kDefaultFatTime;
}  // namespace

extern "C" DWORD get_fattime(void) { return t_fat_time; }

FatTimeScope::FatTimeScope(uint16_t date, uint16_t time) : saved_(t_fat_time) {
    t_fat_time = (static_cast<uint32_t>(date) << 16) | time;
}

FatTimeScope::~FatTimeScope() { t_fat_time = saved_; }

void fat_timestamp(std::filesystem::file_time_type mtime, uint16_t& date, uint16_t& time)
{
    namespace fs = std::filesystem;
    // C++17 has no portable file_clock -> system_clock cast (that is C++20's
    // std::chrono::clock_cast), so use the documented offset idiom.
    const auto sctp = std::chrono::time_point_cast<
        std::chrono::system_clock::duration>(
        mtime - fs::file_time_type::clock::now() +
        std::chrono::system_clock::now());
    // ROUND to the nearest second, do not truncate. The idiom above samples
    // two clocks at slightly different instants, so an mtime that is exactly
    // 08:55:04 arrives as 08:55:03.999999 about half the time — and to_time_t
    // truncates, which would report 08:55:03 on those runs and 08:55:04 on the
    // others. The sub-second part carries no information here (FAT's own
    // resolution is two seconds), so rounding removes the wobble instead of
    // preserving a value that was never meaningful.
    std::time_t when = std::chrono::system_clock::to_time_t(
        sctp + std::chrono::milliseconds(500));

    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &when);
#else
    localtime_r(&when, &tm);
#endif

    // MS-DOS packing. The year field is 7 bits (1980..2107): a time outside
    // it is clamped as a whole stamp, never wrapped into a plausible wrong date.
    const int year = tm.tm_year + 1900;
    if (year < 1980) {
        date = 0x0021;  // 1980-01-01
        time = 0x0000;  // 00:00:00
        return;
    }
    if (year > 2107) {
        date = 0xFF9F;  // 2107-12-31
        time = 0xBF7D;  // 23:59:58
        return;
    }
    date = static_cast<uint16_t>(((year - 1980) << 9) |
                                 ((tm.tm_mon + 1) << 5) | tm.tm_mday);
    time = static_cast<uint16_t>((tm.tm_hour << 11) | (tm.tm_min << 5) |
                                 (tm.tm_sec / 2));
}

void fat_timestamp_now(uint16_t& date, uint16_t& time)
{
    fat_timestamp(std::filesystem::file_time_type::clock::now(), date, time);
}
