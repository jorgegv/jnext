#pragma once

#include "core/sdcard_file_add.h"   // FileAddStatus: every SD card verb shares its statuses

#include <cstdint>
#include <string>

/// A new, empty SD card image (GH #640): `--sdcard-create FILE SIZE` and the SD card file
/// manager's "New Card Image...". The card is a SPARSE file (only the bytes written are allocated,
/// where the host filesystem has holes), with the distribution's MBR (one active 0x0C entry at
/// LBA 63 running to the end) and one empty FAT32 volume formatted by FatFs, which picks the
/// cluster size from the volume size. Every result has at least 65 525 clusters, the firmware's
/// FatFs rule, because f_mkfs refuses to make a FAT32 with fewer.
///
/// Nothing is ever replaced: the file is created exclusively, so an existing entry of that name
/// (file, directory, symlink) is refused and left untouched. The card has no NextZXOS on it: it
/// is a data card (the second card, or a target for the file manager) until the user copies a
/// system on it.
namespace sdcard {

constexpr uint64_t kCreateMinBytes = 64ull << 20;   ///< 64 MiB
constexpr uint64_t kCreateMaxBytes = 32ull << 30;   ///< 32 GiB, SDHC's ceiling

/// "<integer><unit>", unit M, MB, MiB, G, GB or GiB (any case, optional spaces around the unit),
/// binary multiples. Refused, with `err` saying why: empty, no unit, another unit (K, T, bare B),
/// a fraction, a sign, overflow, out of [kCreateMinBytes, kCreateMaxBytes], not a whole MiB.
bool parse_card_size(const std::string& text, uint64_t& bytes, std::string& err);

/// What a created card looks like, for the success message.
struct CreatedCard {
    uint64_t bytes = 0;
    uint32_t cluster_bytes = 0;
    uint32_t clusters = 0;
};

/// Create `path` EXCLUSIVELY as a sparse card of `bytes` (see above). Ok; DestExists when anything
/// is at `path` (left untouched); DestInvalid for a size out of range or any create, length or
/// format failure, after removing the file THIS call created.
FileAddStatus create_card(const std::string& path, uint64_t bytes, std::string& err,
                          CreatedCard* info = nullptr);

}  // namespace sdcard
