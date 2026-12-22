#pragma once

#include <cstdint>
#include <filesystem>

/// Pack a host time into the FAT date and time words (local time, 2-second
/// resolution, 1980-01-01 .. 2107-12-31). A time outside that range is clamped
/// as a whole stamp, the way the Linux vfat driver does (fs/fat/misc.c,
/// fat_time_unix2fat()): before 1980 -> 1980-01-01 00:00:00 (date 0x0021, time
/// 0x0000); 2108 or later -> 2107-12-31 23:59:58 (date 0xFF9F, time 0xBF7D).
/// Shared by the esxDOS host file system and the SD card file engines.
void fat_timestamp(std::filesystem::file_time_type t, uint16_t& date, uint16_t& time);

/// fat_timestamp() of the host's current time.
void fat_timestamp_now(uint16_t& date, uint16_t& time);

/// While one is alive on this thread, every entry FatFs creates or closes (files,
/// folders and their "." entry) is dated with this FAT date and time instead of
/// FatFs's fixed default (2025-06-01 00:00:00, which everything that opens no
/// scope keeps writing, so provisioned cards stay byte-identical).
class FatTimeScope {
public:
    FatTimeScope(uint16_t date, uint16_t time);
    ~FatTimeScope();
    FatTimeScope(const FatTimeScope&) = delete;
    FatTimeScope& operator=(const FatTimeScope&) = delete;
private:
    uint32_t saved_;
};
