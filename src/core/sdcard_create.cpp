#include "core/sdcard_create.h"

#include "core/fat32_image.h"
#include "core/sparse_file.h"

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>

namespace sdcard {

namespace {
constexpr uint32_t kPartLba = 63;   // the distribution's first partition sector

uint32_t rd32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
}  // namespace

bool parse_card_size(const std::string& text, uint64_t& bytes, std::string& err) {
    size_t i = 0;
    const size_t n = text.size();
    while (i < n && text[i] == ' ') ++i;
    const size_t digits = i;
    uint64_t v = 0;
    bool overflow = false;
    while (i < n && std::isdigit(static_cast<unsigned char>(text[i]))) {
        const unsigned d = static_cast<unsigned>(text[i] - '0');
        if (v > (std::numeric_limits<uint64_t>::max() - d) / 10) overflow = true;
        else v = v * 10 + d;
        ++i;
    }
    if (i == digits) { err = text.empty() ? "no size given" : "'" + text + "' does not start with a whole number"; return false; }
    if (i < n && (text[i] == '.' || text[i] == ',')) { err = "'" + text + "': the size must be a whole number"; return false; }
    while (i < n && text[i] == ' ') ++i;
    std::string unit;
    while (i < n && text[i] != ' ') unit += static_cast<char>(std::tolower(static_cast<unsigned char>(text[i++])));
    while (i < n && text[i] == ' ') ++i;
    if (i != n) { err = "'" + text + "': unexpected text after the unit"; return false; }
    uint64_t mult = 0;
    if (unit == "m" || unit == "mb" || unit == "mib") mult = 1ull << 20;
    else if (unit == "g" || unit == "gb" || unit == "gib") mult = 1ull << 30;
    else if (unit.empty()) { err = "'" + text + "' has no unit: write M or G (for example 512M or 2G)"; return false; }
    else { err = "'" + text + "': the unit must be M or G (MiB or GiB)"; return false; }
    if (overflow || v > std::numeric_limits<uint64_t>::max() / mult) { err = "'" + text + "' is too large"; return false; }
    bytes = v * mult;
    if (bytes < kCreateMinBytes) { err = "the smallest card is 64M"; return false; }
    if (bytes > kCreateMaxBytes) { err = "the largest card is 32G"; return false; }
    return true;
}

FileAddStatus create_card(const std::string& path, uint64_t bytes, std::string& err, CreatedCard* info) {
    if (bytes < kCreateMinBytes || bytes > kCreateMaxBytes || (bytes & ((1ull << 20) - 1)) != 0) {
        err = "the card size must be a whole number of MiB between 64M and 32G";
        return FileAddStatus::DestInvalid;
    }
    if (path.empty()) { err = "no file name given"; return FileAddStatus::DestInvalid; }
    std::FILE* f = create_exclusive(path);
    if (!f) {
        if (errno == EEXIST) { err = "destination exists, not overwritten: " + path; return FileAddStatus::DestExists; }
        err = "cannot create " + path + ": " + std::strerror(errno);
        return FileAddStatus::DestInvalid;
    }
    // From here on the file is ours: any failure removes it.
    const uint32_t sectors = static_cast<uint32_t>(bytes / 512);
    uint8_t mbr[512];
    fat32_make_mbr(mbr, kPartLba, sectors);
    const bool wrote = std::fwrite(mbr, 1, 512, f) == 512;
    const bool closed = std::fclose(f) == 0;
    if (!wrote || !closed) {
        err = "cannot write " + path;
        std::remove(path.c_str());
        return FileAddStatus::DestInvalid;
    }
    if (!set_sparse_length(path, bytes, err)) { std::remove(path.c_str()); return FileAddStatus::DestInvalid; }
    Fat32WriteOptions wo;
    wo.au_size = 0;   // FatFs's own table
    wo.apply_meta = false;
    if (!fat32_format_and_populate(path, kPartLba, sectors - kPartLba, Fat32Tree{}, err, wo)) {
        std::remove(path.c_str());
        return FileAddStatus::DestInvalid;
    }
    if (info) {
        info->bytes = bytes;
        info->cluster_bytes = info->clusters = 0;
        std::ifstream in(path, std::ios::binary);
        uint8_t bpb[512];
        in.seekg(static_cast<std::streamoff>(kPartLba) * 512);
        if (in.read(reinterpret_cast<char*>(bpb), 512)) {
            const uint32_t spc = bpb[0x0D];
            const uint32_t rsvd = bpb[0x0E] | (bpb[0x0F] << 8);
            const uint32_t fats = bpb[0x10];
            const uint32_t data = rd32(bpb + 0x20) - rsvd - fats * rd32(bpb + 0x24);
            if (spc) { info->cluster_bytes = spc * 512; info->clusters = data / spc; }
        }
    }
    return FileAddStatus::Ok;
}

}  // namespace sdcard
