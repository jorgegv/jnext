#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

/// Host-side FAT32 volume read + "recluster" support (Task 27).
///
/// jnext fixes a freshly downloaded SD image IN-PROCESS (no external mtools /
/// bash dependency, works on Windows). Background: the shipped 1 GB CSpect /
/// NextZXOS image uses 32 KB clusters (sectors_per_cluster = 64), yielding only
/// ~32 758 data clusters — below the FAT32 spec minimum of 65 525. A strict
/// FatFs (like tbblue.fw's) classifies volumes with <= 65 525 clusters as FAT16
/// and then rejects this one because its BPB is FAT32-shaped (root_entries = 0).
/// The fix reformats the partition with 8 KB clusters (~131 k clusters, a valid
/// FAT32) while preserving the whole file tree.
///
/// Two pieces:
///   1. A lenient hand-rolled READER (fat32_find_partition / fat32_read_tree)
///      slurps the whole tree of the under-clustered source into memory. FatFs
///      itself cannot read the source (it rejects the sub-65 525-cluster
///      FAT32-shaped BPB — see fatfs_format.cpp), so the read side stays
///      hand-rolled.
///   2. A WRITER (fat32_format_and_populate) that reformats the partition to a
///      spec-valid FAT32 with 8 KB clusters and re-emits the tree, implemented
///      on top of the vendored ChaN FatFs (f_mkfs + f_write). This retires the
///      former hand-rolled VFAT-LFN volume writer.
///
/// Only the FAT32-LBA, MBR-partitioned, 512-byte-sector layout used by the
/// TBBlue distribution is supported. ASCII file names only (sufficient for the
/// NextZXOS distribution).

// ---------------------------------------------------------------------------
// In-memory directory tree
// ---------------------------------------------------------------------------

struct Fat32Node {
    std::string          name;      // display name (long name if present)
    bool                 is_dir = false;
    std::vector<uint8_t> data;      // file contents (empty for directories)
    std::vector<Fat32Node> children; // directory entries (empty for files)
    // The source entry's attribute byte and write date/time (FAT encoding). fat32_read_tree
    // fills them; fat32_format_and_populate writes them only with apply_meta (the minimal
    // card does, the 1 GB image recipe does not). A file made by fat32_tree_upsert is
    // 1980-01-01 00:00 with the archive bit; a directory it makes has no attribute bits.
    uint8_t              attr  = 0x20;
    uint16_t             wdate = 0x0021;
    uint16_t             wtime = 0;
};

/// One entry of a FAT directory, as fat32_parse_dir decodes it.
struct Fat32Entry {
    std::string name;       // long name if present, else the 8.3 name; "." and ".." never appear
    bool        is_dir = false;
    uint32_t    cluster = 0;  // first cluster (0 = none)
    uint32_t    size = 0;
    uint8_t     attr = 0;
    uint16_t    wdate = 0;
    uint16_t    wtime = 0;
};

/// Decode the entries of a directory's raw bytes (its whole cluster chain, in order): VFAT long
/// names are reassembled across slots (and cluster boundaries), deleted entries and the volume
/// label are skipped, parsing stops at the first end-of-directory marker. The one directory
/// parser: the tree reader and the minimal-card builder both use it.
std::vector<Fat32Entry> fat32_parse_dir(const std::vector<uint8_t>& bytes);

// The root directory's direct children.
struct Fat32Tree {
    std::vector<Fat32Node> root;
};

// ---------------------------------------------------------------------------
// Read (lenient, hand-rolled — the source is under-clustered)
// ---------------------------------------------------------------------------

/// Locate the first FAT32-LBA partition in the MBR of `image_path`.
/// On success sets `part_lba_out` (partition first sector) and returns true.
bool fat32_find_partition(const std::string& image_path, uint32_t& part_lba_out);

/// Read the entire directory tree of the FAT32 partition starting at
/// `part_lba` (sector index) in `image_path`. Long names are reconstructed
/// from VFAT LFN entries. Returns true on success.
bool fat32_read_tree(const std::string& image_path, uint32_t part_lba,
                     Fat32Tree& out);

/// The 512-byte MBR of a card of `card_sectors` sectors with ONE entry, the distribution's shape:
/// active (0x80), type 0x0C (FAT32 LBA), first sector `part_lba`, running to the end of the card,
/// CHS as sfdisk writes it, signature 55 AA. Shared by the minimal card and `sdcard::create_card`.
void fat32_make_mbr(uint8_t mbr[512], uint32_t part_lba, uint32_t card_sectors);

/// Insert or replace a file at `path` (forward-slash separated, case
/// preserved but matched case-insensitively) within `tree`, creating any
/// missing intermediate directories. Used to inject config.ini.
void fat32_tree_upsert(Fat32Tree& tree, const std::string& path,
                       const std::vector<uint8_t>& data);

// ---------------------------------------------------------------------------
// Write (via vendored ChaN FatFs — implemented in fatfs_format.cpp)
// ---------------------------------------------------------------------------

/// Reformat the FAT32 partition at `part_lba` (size `total_sectors` sectors)
/// of `image_path` IN PLACE as a spec-valid FAT32 with 8 KB clusters (via
/// FatFs f_mkfs), then write the whole `tree` into it (directories + files via
/// f_mkdir / f_open / f_write). The image's MBR and the partition's start LBA
/// and size are preserved. Returns true on success, else sets `err`.
///
/// `opts` (defaults = the 1 GB image recipe): `au_size` is the cluster size in bytes (0 = FatFs picks
/// it from the volume size),
/// `apply_meta` also gives every node its source attribute bits (R/H/S/A) and write time.
struct Fat32WriteOptions {
    uint32_t au_size = 8192;
    bool     apply_meta = false;
};
bool fat32_format_and_populate(const std::string& image_path, uint32_t part_lba,
                               uint32_t total_sectors, const Fat32Tree& tree,
                               std::string& err,
                               const Fat32WriteOptions& opts = Fat32WriteOptions());
