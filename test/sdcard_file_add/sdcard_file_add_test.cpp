// --sdcard-file-add compliance tests (GH #269).
//
// Covers src/core/sdcard_file_add.{h,cpp}: the copy-and-exit mode that puts a
// host file into the FAT32 partition of an SD-card image.
//
// WHAT THIS SUITE PROVES, AND WHAT IT DOES NOT.
//
// It proves the DECISIONS: path validation, missing-directory creation, the
// refuse-then-force overwrite policy, the free-space check, the status/exit-code
// mapping, and that a write does not disturb what was already on the card.
// GH #292 added directory trees (SDFA-T??), the root default when no dest is
// given (SDFA-D??) and the add/dest pairing rule (SDFA-U??): merge into
// existing directories, follow symlinks but refuse loops, refuse whole and
// untouched before writing, roll back a copy that fails part-way.
//
// It does NOT prove the bytes are FAT32 any foreign driver would accept, and it
// deliberately does not try: every reader used here is jnext's own, and a writer
// validated only by its own reader is exactly the .szx failure this project
// already had once. The foreign validation — fsck.vfat plus mtools mdir/mcopy on
// a real 1 GB NextZXOS card — is the `sdcard-file-add-func` row of the
// regression suite, and it is the acceptance test for this feature.
//
// FIXTURES ARE BUILT HERE, not checked in. Each test makes a small MBR +
// FAT32 image with FatFs f_mkfs and 512-byte clusters (1 sector per cluster,
// the smallest spec-valid FAT32 at ~34 MB, sparse on disk). That is also
// DISCRIMINATIVE: production cards use 8 KB clusters, so anything that only
// works at one cluster size shows up as a difference between this suite and
// the regression row.
//
// EXPLICITLY NOT COVERED — declared rather than hidden, and each one measured
// rather than assumed:
//   * A source whose size cannot be determined at all (tellg returning -1).
//     Every host path that reaches add_file_to_image either opens and reports a
//     size or fails to open outright; the guard stays because a negative size
//     would otherwise become an enormous unsigned one.
//   * The f_write-error and short-write-after-the-pre-check paths. They cannot
//     be provoked deterministically in a single-threaded test, and a racy test
//     is worse than none. Their SIBLING — the short READ — is covered by
//     SDFA-L01 in sdcard_file_add_linux_test (a sysfs attribute stats at
//     4096 bytes and reads fewer). A directory given as the source no longer
//     reaches it: add_file_to_image refuses any non-regular source up front
//     (SDFA-W30, W31, W72), because a directory opens with a size of 0 on XFS
//     and the copy then created an EMPTY file on the card.
//   * Directory-slot exhaustion (f_mkdir / f_open FR_DENIED -> ImageFull),
//     which needs a directory of 65536 entries to construct. (The same
//     FR_DENIED from running out of CLUSTERS while a directory grows IS
//     covered, by the tree rollback rows SDFA-T32..T36.)
//   * In a tree, a file that shrinks or an f_write that fails part-way. Both
//     end in the same rollback as the out-of-room case SDFA-T32..T36 drives.
//   * SDFA-T29/T30 (unreadable file / directory) need root to honour
//     permission bits. As root (CI's container) the suite first clears
//     CAP_DAC_OVERRIDE and CAP_DAC_READ_SEARCH from its EFFECTIVE set, which
//     makes root obey mode 0 like anyone else; only if that capset is refused
//     do the two rows SKIP.
//   * The COPY CHUNK SIZE. Shrinking it from 256 KB to 1 KB changes no row,
//     and must not: it is the one mutation here whose survival is the correct
//     answer, and it is also what says the multi-chunk loop works at all
//     (SDFA-W12's 9000-byte file is then nine iterations instead of one).
//
// Output follows the project-wide line:
//   Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d

#include "sdcard_file_add_includes.h"

namespace {

int g_pass = 0, g_fail = 0, g_total = 0, g_skip = 0;

void check(const char* id, const char* desc, bool cond,
           const std::string& detail = {}) {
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

}  // namespace

#include <functional>
#include <ctime>
#include "core/fat_time.h"
#include "sdcard_file_add_helpers.h"
#include "sdcard_dirent_oracle.h"

namespace {

// ---------------------------------------------------------------------------
// Destination-path validation (SDFA-P??)
// ---------------------------------------------------------------------------

void test_paths() {
    std::string out, err;

    check("SDFA-P01", "a root-level name normalises to a FatFs path",
          sdcard::normalize_dest_path("/FOO.BIN", out, err) && out == "0:/FOO.BIN", out);
    check("SDFA-P02", "the leading slash is optional",
          sdcard::normalize_dest_path("FOO.BIN", out, err) && out == "0:/FOO.BIN", out);
    check("SDFA-P03", "nested components join and empty ones collapse",
          sdcard::normalize_dest_path("//A//B/C.BIN", out, err) && out == "0:/A/B/C.BIN", out);
    check("SDFA-P04", "an empty path names no file",
          !sdcard::normalize_dest_path("", out, err) && !err.empty());
    // The message matters as much as the refusal: every "." and ".." component
    // also ends in a dot, so the trailing-dot rule below would reject them too
    // — and tell the user their name "ends in a '.' which FAT strips", which is
    // not what is wrong with "../foo".
    check("SDFA-P05", "a '.' component is refused, as a path component",
          !sdcard::normalize_dest_path("/A/./B.BIN", out, err) &&
          err.find("full path from the card root") != std::string::npos, err);
    check("SDFA-P06", "a '..' component is refused, as a path component",
          !sdcard::normalize_dest_path("/A/../B.BIN", out, err) &&
          err.find("'..'") != std::string::npos, err);
    // FatFs takes '\\' as a SECOND separator, so accepting it would silently
    // turn one file name into a chain of directories.
    check("SDFA-P07", "a backslash is refused and the message says to use '/'",
          !sdcard::normalize_dest_path("\\NEXTZXOS\\DRV-A.DSK", out, err) &&
          err.find("use '/'") != std::string::npos, err);
    check("SDFA-P08", "'*' is refused",
          !sdcard::normalize_dest_path("/A*.BIN", out, err));
    check("SDFA-P09", "':' is refused",
          !sdcard::normalize_dest_path("/A:B.BIN", out, err));
    check("SDFA-P10", "a non-ASCII byte is refused",
          !sdcard::normalize_dest_path("/CAF\xC3\xA9.BIN", out, err));
    check("SDFA-P11", "a control character is refused",
          !sdcard::normalize_dest_path("/A\x01" "B.BIN", out, err));
    // FAT strips a trailing dot or space, so the file would not carry the name
    // that was asked for — refused rather than silently renamed.
    check("SDFA-P12", "a name ending in '.' is refused",
          !sdcard::normalize_dest_path("/NAME.", out, err));
    check("SDFA-P13", "a name ending in a space is refused",
          !sdcard::normalize_dest_path("/NAME ", out, err));
    check("SDFA-P14", "a component longer than FF_MAX_LFN is refused",
          !sdcard::normalize_dest_path("/" + std::string(FF_MAX_LFN + 1, 'x'), out, err));
    check("SDFA-P15", "a component of exactly FF_MAX_LFN is accepted",
          sdcard::normalize_dest_path("/" + std::string(FF_MAX_LFN, 'x'), out, err));
    // There is no separate all-blank rule, and there does not need to be: a
    // component of nothing but spaces necessarily ends in one. (A dedicated
    // check for it was written, found to be unreachable by mutation, and
    // deleted.)
    check("SDFA-P16", "an all-blank name is refused by the trailing-space rule",
          !sdcard::normalize_dest_path("/A/   /B.BIN", out, err) &&
          err.find("ends in a '.' or a space") != std::string::npos, err);
    check("SDFA-P17", "a path that is only slashes names no file",
          !sdcard::normalize_dest_path("///", out, err));
}

// ---------------------------------------------------------------------------
// Copy behaviour (SDFA-W??)
// ---------------------------------------------------------------------------

void test_writes() {
    const fs::path img = g_scratch / "card.img";
    const fs::path src = g_scratch / "src.bin";
    std::string why, err;

    // ---- a plain add to the root ------------------------------------------
    if (!make_fixture(img, why)) {
        std::printf("FATAL: cannot build fixture image (%s)\n", why.c_str());
        std::exit(2);
    }
    const std::vector<uint8_t> small = payload(700, 3);   // > 1 cluster of 512
    write_host_file(src, small);
    const uint32_t free_before = fsinfo_free_count(img);
    FileAddStatus st = sdcard::add_file_to_image(img.string(), src.string(),
                                                 "/NEW.BIN", false, err);
    check("SDFA-W01", "a file is copied into the root", st == FileAddStatus::Ok, err);
    std::vector<uint8_t> got;
    check("SDFA-W02", "the copied bytes read back identical",
          extract_sd_rom(img.string(), "/NEW.BIN", got) && got == small,
          "read " + std::to_string(got.size()) + " of " + std::to_string(small.size()));
    check("SDFA-W03", "the files that were already there are untouched",
          fixture_tree_intact(img));
    std::string fat_detail;
    check("SDFA-W04", "both FAT copies still agree after the write",
          fats_agree(img, fat_detail), fat_detail);
    // 700 bytes at 512-byte clusters is 2 clusters.
    const uint32_t free_after = fsinfo_free_count(img);
    check("SDFA-W05", "the FSInfo free count drops by exactly the clusters used",
          free_before != 0xFFFFFFFFu && free_after == free_before - 2,
          std::to_string(free_before) + " -> " + std::to_string(free_after));

    // ---- overwrite policy ---------------------------------------------------
    const std::vector<uint8_t> other = payload(700, 99);
    write_host_file(src, other);
    st = sdcard::add_file_to_image(img.string(), src.string(), "/NEW.BIN", false, err);
    check("SDFA-W06", "an existing destination is refused by default",
          st == FileAddStatus::DestExists, err);
    check("SDFA-W07", "...and the file on the card still holds the ORIGINAL bytes",
          extract_sd_rom(img.string(), "/NEW.BIN", got) && got == small);
    check("SDFA-W08", "the refusal names the flag that allows it and the size it found",
          err.find("--sdcard-file-force") != std::string::npos &&
          err.find("(700 bytes)") != std::string::npos, err);
    st = sdcard::add_file_to_image(img.string(), src.string(), "/NEW.BIN", true, err);
    check("SDFA-W09", "--sdcard-file-force replaces it",
          st == FileAddStatus::Ok, err);
    check("SDFA-W10", "...and the card now holds the NEW bytes",
          extract_sd_rom(img.string(), "/NEW.BIN", got) && got == other);

    // ---- missing directories are created ------------------------------------
    const std::vector<uint8_t> demo = payload(9000, 5);   // 18 clusters
    write_host_file(src, demo);
    st = sdcard::add_file_to_image(img.string(), src.string(),
                                   "/DEMOS/SUB/DEMO.NEX", false, err);
    check("SDFA-W11", "missing directories along the path are created",
          st == FileAddStatus::Ok, err);
    check("SDFA-W12", "a multi-cluster file in a created directory reads back identical",
          extract_sd_rom(img.string(), "/DEMOS/SUB/DEMO.NEX", got) && got == demo,
          "read " + std::to_string(got.size()));
    // A second file in a directory the previous call created proves the new
    // directory is a real, re-openable directory and not a one-shot artefact.
    write_host_file(src, small);
    st = sdcard::add_file_to_image(img.string(), src.string(),
                                   "/DEMOS/SUB/TWO.BIN", false, err);
    check("SDFA-W13", "a second file lands in the directory a previous call made",
          st == FileAddStatus::Ok && extract_sd_rom(img.string(), "/DEMOS/SUB/TWO.BIN", got) &&
          got == small, err);
    check("SDFA-W14", "the first file in that directory survived the second",
          extract_sd_rom(img.string(), "/DEMOS/SUB/DEMO.NEX", got) && got == demo);

    // ---- empty file ---------------------------------------------------------
    write_host_file(src, {});
    st = sdcard::add_file_to_image(img.string(), src.string(), "/EMPTY.BIN", false, err);
    check("SDFA-W15", "a zero-byte source is copied as a zero-byte file",
          st == FileAddStatus::Ok &&
          extract_sd_rom(img.string(), "/EMPTY.BIN", got) && got.empty(), err);

    // ---- long file names ----------------------------------------------------
    const std::vector<uint8_t> lfn_data = payload(1500, 17);
    write_host_file(src, lfn_data);
    st = sdcard::add_file_to_image(img.string(), src.string(),
                                   "/A Long Demo Name.nex", false, err);
    check("SDFA-W16", "a name that is not 8.3 is accepted",
          st == FileAddStatus::Ok, err);
    check("SDFA-W17", "...and comes back with its long name intact",
          tree_has(img, "", "A Long Demo Name.nex", lfn_data.size()));
    // Two long names that share their first six characters must not collide:
    // the short names they generate differ only in the ~N tail.
    write_host_file(src, small);
    st = sdcard::add_file_to_image(img.string(), src.string(),
                                   "/A Long Demo Other.nex", false, err);
    check("SDFA-W18", "a second long name sharing a prefix does not collide",
          st == FileAddStatus::Ok &&
          tree_has(img, "", "A Long Demo Other.nex", small.size()) &&
          tree_has(img, "", "A Long Demo Name.nex", lfn_data.size()), err);
    // An 8.3-clean uppercase name must NOT be mangled to a ~N short name: the
    // Next's own SFN-only readers, and NextZXOS's DRV-x.DSK automount, look it
    // up by exactly that short name. extract_sd_rom is short-name-only, so
    // finding it there is the proof.
    const std::vector<uint8_t> dsk = payload(2048, 23);
    write_host_file(src, dsk);
    st = sdcard::add_file_to_image(img.string(), src.string(),
                                   "/NEXTZXOS/DRV-A.DSK", false, err);
    check("SDFA-W19", "an 8.3-clean name keeps its exact short name",
          st == FileAddStatus::Ok &&
          extract_sd_rom(img.string(), "/NEXTZXOS/DRV-A.DSK", got) && got == dsk, err);

    check("SDFA-W20", "the original fixture files survived every write above",
          fixture_tree_intact(img));
    check("SDFA-W21", "both FAT copies still agree after all of them",
          fats_agree(img, fat_detail) && free_counts_agree(img), fat_detail);

    // ---- a name that is another entry's 8.3 alias (GH #558) -------------------
    // FatFs resolves `ALONGD~1.NEX` to `A Long Demo Name.nex`: "replacing" it would overwrite a file the
    // caller never named. Oracle: the card as FatFs listed it (the alias is read back, not assumed), and
    // the image digest, which must not move on a refusal.
    {
        std::string alias;
        {
            std::vector<sdcard::cardops::CardEntry> ents;
            std::string lerr;
            sdcard::cardops::list_dir(img.string(), "/", ents, lerr);
            for (const auto& e : ents)
                if (e.name == "A Long Demo Name.nex") alias = e.altname;
        }
        const uint64_t before = file_digest(img);
        write_host_file(src, small);
        std::string aerr;
        const FileAddStatus ast =
            sdcard::add_file_to_image(img.string(), src.string(), "/" + alias, true, aerr);
        check("SDFA-W73", "a single file whose name is another entry's 8.3 alias is refused even with overwrite, naming that entry, the image untouched",
              !alias.empty() && ast == FileAddStatus::DestInvalid && aerr.find("A Long Demo Name.nex") != std::string::npos &&
                  file_digest(img) == before && tree_has(img, "", "A Long Demo Name.nex", lfn_data.size()),
              alias + " | " + aerr);
        // the same name inside a folder merge, with overwrite: all or nothing
        const fs::path hd = g_scratch / "aliasdir";
        std::error_code mec;
        fs::remove_all(hd, mec);
        fs::create_directories(hd);
        write_host_file(hd / "FRESH.BIN", small);
        write_host_file(hd / alias, small);
        const FileAddStatus mst = sdcard::add_to_image(img.string(), hd.string(), "/", true, aerr);
        check("SDFA-W74", "a folder merge holding a file named like another entry's 8.3 alias is refused with overwrite, naming that entry, the image untouched (nothing of the folder is copied)",
              mst == FileAddStatus::DestInvalid && aerr.find("A Long Demo Name.nex") != std::string::npos &&
                  file_digest(img) == before && !card_has(img, "/FRESH.BIN"),
              aerr);
        // a case variant of the stored name is still a plain replace
        write_host_file(src, small);
        const FileAddStatus cst =
            sdcard::add_file_to_image(img.string(), src.string(), "/a long demo name.NEX", true, aerr);
        check("SDFA-W75", "a case variant of the stored long name is a normal replace, not an alias refusal",
              cst == FileAddStatus::Ok && tree_has(img, "", "A Long Demo Name.nex", small.size()), aerr);

        // The merge plan's alias check is what stops a refusal HALFWAY: a file that sorts before the
        // alias-named one is written (or replaced, irreversibly) first unless the plan refuses up front, and a
        // folder reached through its alias is merged into without any file-level refusal at all. So three
        // merges, each with overwrite, whose image digest must not move.
        // Card /AD: Long Name One.txt (alias read back), D1.BIN, and the folder Long Folder Name.
        write_host_file(src, small);
        std::string ferr;
        sdcard::add_file_to_image(img.string(), src.string(), "/AD/Long Name One.txt", false, ferr);
        sdcard::add_file_to_image(img.string(), src.string(), "/AD/D1.BIN", false, ferr);
        sdcard::add_file_to_image(img.string(), src.string(), "/AD/Long Folder Name/x0.bin", false, ferr);
        std::string file_alias, dir_alias;
        {
            std::vector<sdcard::cardops::CardEntry> ents;
            std::string lerr;
            sdcard::cardops::list_dir(img.string(), "/AD", ents, lerr);
            for (const auto& e : ents) {
                if (e.name == "Long Name One.txt") file_alias = e.altname;
                if (e.name == "Long Folder Name") dir_alias = e.altname;
            }
        }
        const uint64_t before_merge = file_digest(img);
        auto merge = [&](const char* tag, const std::function<void(const fs::path&)>& fill, std::string& e) {
            const fs::path d = g_scratch / (std::string("merge-") + tag);
            std::error_code mec2;
            fs::remove_all(d, mec2);
            fs::create_directories(d);
            fill(d);
            return sdcard::add_to_image(img.string(), d.string(), "/AD", true, e);
        };
        std::string e1, e2, e3;
        // E1: D1.BIN (exists, will be REPLACED) sorts before the alias-named file
        const FileAddStatus s1 = merge("e1", [&](const fs::path& d) {
            write_host_file(d / "D1.BIN", payload(900, 61));
            write_host_file(d / file_alias, small);
        }, e1);
        // E3: A_NEW.BIN (new) sorts before the alias-named file
        const FileAddStatus s3 = merge("e3", [&](const fs::path& d) {
            write_host_file(d / "A_NEW.BIN", small);
            write_host_file(d / file_alias, small);
        }, e3);
        // E2: a FOLDER named like another folder's alias, with a file in it
        const FileAddStatus s2 = merge("e2", [&](const fs::path& d) {
            fs::create_directories(d / dir_alias);
            write_host_file(d / dir_alias / "y.bin", small);
        }, e2);
        const bool same = file_digest(img) == before_merge;
        check("SDFA-W76", "a folder merge with overwrite where an existing file that will be replaced sorts BEFORE an alias-named file is refused up front (naming the entry): the image is byte-identical and that file keeps its bytes",
              !file_alias.empty() && s1 == FileAddStatus::DestInvalid && e1.find("Long Name One.txt") != std::string::npos && same,
              file_alias + " | " + e1);
        check("SDFA-W77", "a folder merge where a NEW file sorts before an alias-named file is refused up front: nothing is created and the image is byte-identical (a rolled-back write would leave its deleted entry)",
              s3 == FileAddStatus::DestInvalid && e3.find("Long Name One.txt") != std::string::npos && same && !card_has(img, "/AD/A_NEW.BIN"),
              e3);
        check("SDFA-W78", "a folder merge whose folder is named like another folder's 8.3 alias is refused naming a FOLDER, nothing is merged into that folder, the image byte-identical",
              !dir_alias.empty() && s2 == FileAddStatus::DestInvalid && e2.find("folder 'Long Folder Name'") != std::string::npos &&
                  e2.find("merge into that folder") != std::string::npos && same && !card_has(img, "/AD/Long Folder Name/y.bin"),
              dir_alias + " | " + e2);
    }

    // ---- destination conflicts ---------------------------------------------
    write_host_file(src, small);
    st = sdcard::add_file_to_image(img.string(), src.string(), "/NEXTZXOS", false, err);
    check("SDFA-W22", "a destination that is an existing directory is refused",
          st == FileAddStatus::DestInvalid, err);
    st = sdcard::add_file_to_image(img.string(), src.string(),
                                   "/README.TXT/X.BIN", false, err);
    // Named, not merely refused: without the is-it-a-directory test the same
    // path still fails, but with FatFs's own FR_NO_PATH and nothing telling
    // the user which component of their path is the problem.
    check("SDFA-W23", "a path through an existing FILE is refused, and says which one",
          st == FileAddStatus::DestInvalid &&
          err.find("already exists on the card as a file") != std::string::npos, err);
    st = sdcard::add_file_to_image(img.string(), src.string(), "/BAD:NAME", false, err);
    check("SDFA-W24", "an invalid destination name is refused before anything is written",
          st == FileAddStatus::DestInvalid, err);

    // A read-only destination is not replaced even with force. FF_USE_CHMOD is
    // off, so the attribute is set by patching the directory entry directly —
    // the name is unique enough to find by its 11-byte short form.
    write_host_file(src, small);
    st = sdcard::add_file_to_image(img.string(), src.string(), "/ZQXRDONL.BIN", false, err);
    check("SDFA-W25", "the read-only fixture file is created", st == FileAddStatus::Ok, err);
    {
        std::fstream f(img, std::ios::in | std::ios::out | std::ios::binary);
        std::vector<char> whole((std::istreambuf_iterator<char>(f)),
                                std::istreambuf_iterator<char>());
        const std::string sfn = "ZQXRDONLBIN";
        const std::size_t at = std::string(whole.data(), whole.size()).find(sfn);
        check("SDFA-W26", "its 8.3 directory entry is on the card verbatim",
              at != std::string::npos);
        if (at != std::string::npos) {
            f.clear();
            f.seekp(static_cast<std::streamoff>(at + 11), std::ios::beg);
            const char attr = 0x21;  // AM_ARC | AM_RDO
            f.write(&attr, 1);
        }
    }
    st = sdcard::add_file_to_image(img.string(), src.string(), "/ZQXRDONL.BIN", true, err);
    check("SDFA-W27", "a read-only destination is not replaced even with force",
          st == FileAddStatus::DestInvalid, err);

    // ---- bad sources --------------------------------------------------------
    const uint64_t digest_before = file_digest(img);
    st = sdcard::add_file_to_image(img.string(), (g_scratch / "nope.bin").string(),
                                   "/X.BIN", false, err);
    check("SDFA-W28", "a missing source file is reported as unopenable",
          st == FileAddStatus::SourceUnreadable &&
          err.find("cannot open source file") != std::string::npos, err);
    check("SDFA-W29", "...without modifying a single byte of the image",
          file_digest(img) == digest_before);

    // A DIRECTORY as the source is refused up front, before any open, so the
    // outcome does not depend on the filesystem the scratch area is on (on
    // XFS it opens with size 0 and used to create an empty file; on btrfs and
    // ext4 it reported a size and failed on the first read; on tmpfs the open
    // failed). The status, the refusal's own message and an untouched image are
    // asserted; the short-read branch is exercised by SDFA-L01 instead.
    st = sdcard::add_file_to_image(img.string(), g_scratch.string(), "/X.BIN", false, err);
    check("SDFA-W30", "a directory given as the source is reported as such",
          st == FileAddStatus::SourceUnreadable, err);
    check("SDFA-W31", "...and leaves no partial file at the destination",
          !extract_sd_rom(img.string(), "/X.BIN", got));
    check("SDFA-W72", "...refused up front as a directory, the image byte-identical, on every filesystem",
          err.find("(it is a directory)") != std::string::npos &&
          file_digest(img) == digest_before, err);

    // FAT32 stores a 32-bit size, so >= 4 GiB cannot be represented. The
    // source is sparse: it costs no disk and is never read.
    {
        const fs::path huge = g_scratch / "huge.bin";
        std::error_code ec;
        { std::ofstream c(huge, std::ios::binary); }
        // Sparse: 4 GiB of apparent size, no blocks. It is refused on its
        // declared size alone, so not one byte of it is ever read.
        fs::resize_file(huge, 0x100000000ull, ec);
        st = ec ? FileAddStatus::Ok
                : sdcard::add_file_to_image(img.string(), huge.string(), "/HUGE.BIN",
                                            false, err);
        check("SDFA-W32", "a source of 4 GiB or more is refused",
              !ec && st == FileAddStatus::SourceUnreadable,
              ec ? "cannot create the sparse fixture: " + ec.message() : err);
        fs::remove(huge, ec);
    }

    // ---- no room ------------------------------------------------------------
    {
        const fs::path big = g_scratch / "big.bin";
        std::error_code ec;
        { std::ofstream c(big, std::ios::binary); }
        // Larger than the whole 34 MB volume, so the pre-check refuses it
        // without reading or writing anything.
        fs::resize_file(big, 64ull * 1024 * 1024, ec);
        const uint64_t before = file_digest(img);
        st = sdcard::add_file_to_image(img.string(), big.string(), "/BIG.BIN", false, err);
        check("SDFA-W33", "a source larger than the free space is refused",
              st == FileAddStatus::ImageFull, err);
        check("SDFA-W34", "...before writing anything to the image",
              file_digest(img) == before);
        fs::remove(big, ec);
    }

    // One byte past what fits. The interesting case is not "much too big" but
    // "too big by less than a cluster": a free-space test that rounds the
    // requirement DOWN passes this, writes until the volume is full, and only
    // then fails — leaving the image churned instead of untouched.
    {
        const uint64_t free_bytes =
            static_cast<uint64_t>(fsinfo_free_count(img)) * kClusterBytes;
        const fs::path edge = g_scratch / "edge.bin";
        std::error_code ec;
        { std::ofstream c(edge, std::ios::binary); }
        fs::resize_file(edge, free_bytes + 1, ec);
        const uint64_t before = file_digest(img);
        st = sdcard::add_file_to_image(img.string(), edge.string(), "/EDGE.BIN",
                                       false, err);
        check("SDFA-W46", "a source one byte past the free space is refused",
              !ec && st == FileAddStatus::ImageFull,
              ec ? "cannot create the sparse fixture: " + ec.message() : err);
        check("SDFA-W47", "...with the image still byte-for-byte as it was",
              file_digest(img) == before);
        fs::remove(edge, ec);
    }

    // ---- bad images ---------------------------------------------------------
    write_host_file(src, small);
    st = sdcard::add_file_to_image((g_scratch / "no-such.img").string(), src.string(),
                                   "/X.BIN", false, err);
    check("SDFA-W35", "a missing image is reported as unusable",
          st == FileAddStatus::ImageUnusable, err);
    // ...and says the file could not be OPENED. Answering "no FAT32-LBA
    // partition in its MBR" for a mistyped path sends the reader looking at
    // the wrong thing entirely.
    check("SDFA-W43", "...saying it could not be opened, not that it lacks a partition",
          err.find("cannot open SD image") != std::string::npos, err);

    const fs::path junk = g_scratch / "junk.img";
    write_host_file(junk, payload(1 << 20, 41));
    st = sdcard::add_file_to_image(junk.string(), src.string(), "/X.BIN", false, err);
    check("SDFA-W36", "a file with no MBR partition table is reported as unusable",
          st == FileAddStatus::ImageUnusable &&
          err.find("no FAT32-LBA partition") != std::string::npos, err);

    // An MBR that DOES declare a FAT32-LBA partition, over a boot sector that
    // is not a filesystem: this is the only way to reach the f_mount failure
    // (an under-clustered card lands here too).
    const fs::path nofs = g_scratch / "nofs.img";
    {
        std::error_code ec;
        { std::ofstream c(nofs, std::ios::binary); }
        fs::resize_file(nofs,
                        static_cast<std::uintmax_t>(kPartLba + kPartSectors) * kSectorSize, ec);
        write_mbr(nofs);
        std::fstream f(nofs, std::ios::in | std::ios::out | std::ios::binary);
        uint8_t bpb[kSectorSize] = {};
        bpb[11] = 0x00; bpb[12] = 0x02;               // 512 bytes per sector
        wr_u32(bpb + 32, kPartSectors);               // total sectors
        f.seekp(static_cast<std::streamoff>(static_cast<uint64_t>(kPartLba) * kSectorSize));
        f.write(reinterpret_cast<const char*>(bpb), kSectorSize);
    }
    st = sdcard::add_file_to_image(nofs.string(), src.string(), "/X.BIN", false, err);
    check("SDFA-W37", "a partition holding no mountable filesystem is refused",
          st == FileAddStatus::ImageUnusable, err);
    check("SDFA-W38", "...and the message points at the re-clustering tool",
          err.find("fix-sdcard-image.sh") != std::string::npos, err);

    // Sector sizes other than 512 cannot be presented to FatFs by the glue.
    const fs::path bigsec = g_scratch / "bigsec.img";
    {
        std::error_code ec;
        fs::copy_file(img, bigsec, fs::copy_options::overwrite_existing, ec);
        std::fstream f(bigsec, std::ios::in | std::ios::out | std::ios::binary);
        f.seekp(static_cast<std::streamoff>(
            static_cast<uint64_t>(kPartLba) * kSectorSize + 11), std::ios::beg);
        const char four_k[2] = {0x00, 0x10};          // 4096
        f.write(four_k, 2);
    }
    st = sdcard::add_file_to_image(bigsec.string(), src.string(), "/X.BIN", false, err);
    // FatFs would refuse a 4096-byte-sector volume on its own (FF_MAX_SS is
    // 512), so the STATUS alone does not show this check ran. The message does
    // — and it is the one that tells the user what is actually wrong, rather
    // than an FR_NO_FILESYSTEM code.
    check("SDFA-W39", "a non-512-byte sector size is refused",
          st == FileAddStatus::ImageUnusable, err);
    check("SDFA-W44", "...naming the sector size, not just failing to mount",
          err.find("4096-byte sectors") != std::string::npos, err);

    // A truncated image whose BPB still claims the full partition.
    const fs::path cut = g_scratch / "cut.img";
    {
        std::error_code ec;
        fs::copy_file(img, cut, fs::copy_options::overwrite_existing, ec);
        fs::resize_file(cut, static_cast<std::uintmax_t>(kPartLba + 100) * kSectorSize, ec);
    }
    st = sdcard::add_file_to_image(cut.string(), src.string(), "/X.BIN", false, err);
    check("SDFA-W40", "an image shorter than the partition it declares is refused",
          st == FileAddStatus::ImageUnusable, err);

    // A BPB claiming a zero-sector partition. Both size fields have to be
    // cleared: FAT32 carries the count at offset 32 and falls back to the
    // 16-bit one at offset 19. Nothing downstream can work with a zero-sector
    // volume, and FatFs is never asked to try.
    const fs::path zerosec = g_scratch / "zerosec.img";
    {
        std::error_code ec2;
        fs::copy_file(img, zerosec, fs::copy_options::overwrite_existing, ec2);
        std::fstream f(zerosec, std::ios::in | std::ios::out | std::ios::binary);
        const uint8_t zero[4] = {0, 0, 0, 0};
        f.seekp(static_cast<std::streamoff>(
            static_cast<uint64_t>(kPartLba) * kSectorSize + 19), std::ios::beg);
        f.write(reinterpret_cast<const char*>(zero), 2);
        f.seekp(static_cast<std::streamoff>(
            static_cast<uint64_t>(kPartLba) * kSectorSize + 32), std::ios::beg);
        f.write(reinterpret_cast<const char*>(zero), 4);
    }
    st = sdcard::add_file_to_image(zerosec.string(), src.string(), "/X.BIN", false, err);
    check("SDFA-W45", "a partition declaring zero sectors is refused",
          st == FileAddStatus::ImageUnusable &&
          err.find("zero-sector") != std::string::npos, err);

    // ---- naming the same image two different ways ---------------------------
    // The "you are writing the shared default image" warning is decided by
    // same_image_file(). It used to be `==` on the two strings, which any
    // relative spelling defeats — silently, and only for the user who is about
    // to clobber the image every other run and the whole test suite boot from.
    {
        const fs::path other = g_scratch / "other.img";
        write_host_file(other, payload(64, 61));
        std::error_code ec;

        check("SDFA-W48", "a path with './' and '..' in it names the same image",
              sdcard::same_image_file(
                  img.string(),
                  (g_scratch / "." / "sub" / ".." / img.filename()).string()));

        // The user's actual command: `cd <dir>; jnext --sdcard card.img ...`.
        const fs::path cwd = fs::current_path(ec);
        bool rel_ok = false;
        if (!ec) {
            fs::current_path(g_scratch, ec);
            if (!ec) rel_ok = sdcard::same_image_file(img.string(),
                                                      img.filename().string());
            std::error_code back;
            fs::current_path(cwd, back);
        }
        check("SDFA-W49", "a relative path from the image's own directory names it",
              rel_ok);


        // A HARD link is the case that needs filesystem identity rather than
        // path normalisation: there is no symlink to follow and no '.' to
        // fold, just two directory entries pointing at one inode. It is also
        // the only one of those cases this host can exercise — a
        // case-insensitive volume, where `CARD.IMG` and `card.img` are one
        // file, is answered by the same `equivalent` call and cannot be built
        // on Linux.
        const fs::path hard = g_scratch / "card-hard.img";
        fs::remove(hard, ec);
        std::error_code hard_ec;
        fs::create_hard_link(img, hard, hard_ec);
        check("SDFA-W55", "a hard link to the image names the same image",
              !hard_ec && sdcard::same_image_file(img.string(), hard.string()),
              hard_ec ? "cannot create a hard link here: " + hard_ec.message() : "");
        fs::remove(hard, ec);

        // The other direction matters as much: a warning that fires for every
        // path is a warning nobody reads.
        check("SDFA-W51", "two different files do not name the same image",
              !sdcard::same_image_file(img.string(), other.string()));
        check("SDFA-W52", "a path that does not exist does not name an existing image",
              !sdcard::same_image_file(img.string(),
                                       (g_scratch / "absent.img").string()));
        // Both absent: there is no filesystem identity to consult, so the
        // normalised paths decide. That fallback has to keep working, because
        // the default image legitimately does not exist on a machine that has
        // never provisioned one.
        check("SDFA-W53", "two spellings of the same ABSENT path still match",
              sdcard::same_image_file(
                  (g_scratch / "absent.img").string(),
                  (g_scratch / "." / "absent.img").string()));
        check("SDFA-W54", "an empty path never names an image",
              !sdcard::same_image_file("", img.string()) &&
              !sdcard::same_image_file(img.string(), "") &&
              !sdcard::same_image_file("", ""));
        fs::remove(other, ec);
    }

    // ---- the exit-code contract --------------------------------------------
    // These numbers are the documented process exit codes (jnext(1) EXIT
    // STATUS) and scripts branch on them, so they are pinned here rather than
    // left to whatever order the enum happens to be written in. 1 is absent on
    // purpose: it stays jnext's generic usage error.
    check("SDFA-W41", "the status values are the documented exit codes",
          static_cast<int>(FileAddStatus::Ok)               == 0 &&
          static_cast<int>(FileAddStatus::SourceUnreadable) == 2 &&
          static_cast<int>(FileAddStatus::DestInvalid)      == 3 &&
          static_cast<int>(FileAddStatus::DestExists)       == 4 &&
          static_cast<int>(FileAddStatus::ImageUnusable)    == 5 &&
          static_cast<int>(FileAddStatus::ImageFull)        == 6);
    check("SDFA-W42", "every status has a distinct name",
          std::strcmp(sdcard::file_add_status_name(FileAddStatus::Ok), "ok") == 0 &&
          std::strcmp(sdcard::file_add_status_name(FileAddStatus::DestExists),
                      "dest-exists") == 0 &&
          std::strcmp(sdcard::file_add_status_name(FileAddStatus::ImageFull),
                      "image-full") == 0);
}

// ---------------------------------------------------------------------------
// GH #292 — how --sdcard-file-add / -dest / -force combine (SDFA-U??)
// ---------------------------------------------------------------------------

void test_usage() {
    using sdcard::file_add_usage_error;
    // add, dest, dest-empty, force
    check("SDFA-U01", "an add with no dest is accepted (the dest is optional)",
          file_add_usage_error(1, 0, true, false).empty(),
          file_add_usage_error(1, 0, true, false));
    check("SDFA-U02", "an add with one non-empty dest, and force, is accepted",
          file_add_usage_error(1, 1, false, true).empty());
    check("SDFA-U03", "nothing given at all is not an error",
          file_add_usage_error(0, 0, true, false).empty());
    std::string e = file_add_usage_error(0, 1, false, false);
    check("SDFA-U04", "a dest with nothing to copy is refused, naming what it needs",
          e.find("--sdcard-file-dest requires --sdcard-file-add") == 0, e);
    e = file_add_usage_error(0, 0, true, true);
    check("SDFA-U05", "a force with nothing to copy is refused, naming what it needs",
          e.find("--sdcard-file-force requires --sdcard-file-add") == 0, e);
    // The repeat used to overwrite silently: copy only the last, report success.
    e = file_add_usage_error(2, 0, true, false);
    check("SDFA-U06", "--sdcard-file-add given twice is refused, by name",
          e.find("--sdcard-file-add was given more than once") == 0, e);
    e = file_add_usage_error(1, 2, false, false);
    check("SDFA-U07", "--sdcard-file-dest given twice is refused, by name",
          e.find("--sdcard-file-dest was given more than once") == 0, e);
    e = file_add_usage_error(1, 1, true, false);
    check("SDFA-U08", "an EMPTY dest is refused rather than read as 'not given'",
          e.find("empty PATH") != std::string::npos, e);
}

// ---------------------------------------------------------------------------
// GH #292 — the default destination: the card root (SDFA-D??)
// ---------------------------------------------------------------------------

void test_defaults() {
    std::string dest, err;
    check("SDFA-D01", "a file lands in the root under its own name",
          sdcard::default_dest_path("some/dir/game.nex", dest, err) &&
          dest == "/game.nex", dest + err);
    check("SDFA-D02", "a trailing separator on a directory does not lose its name",
          sdcard::default_dest_path("some/games/", dest, err) && dest == "/games",
          dest + err);
    // `.` has no name of its own; the directory it means does.
    {
        const fs::path named = g_scratch / "cwdname";
        std::error_code ec;
        fs::create_directories(named, ec);
        const fs::path cwd = fs::current_path(ec);
        bool ok = false;
        if (!ec) {
            fs::current_path(named, ec);
            if (!ec) ok = sdcard::default_dest_path(".", dest, err) && dest == "/cwdname";
            std::error_code back;
            fs::current_path(cwd, back);
        }
        check("SDFA-D03", "'.' takes the name of the current directory", ok, dest + err);
        fs::create_directories(named / "child", ec);
        ok = false;
        if (!ec) {
            fs::current_path(named / "child", ec);
            if (!ec) ok = sdcard::default_dest_path("..", dest, err) && dest == "/cwdname";
            std::error_code back;
            fs::current_path(cwd, back);
        }
        check("SDFA-D14", "'..' takes the name of the parent directory", ok, dest + err);
    }
    check("SDFA-D04", "the host root has no name to take, and says to give a dest",
          !sdcard::default_dest_path("/", dest, err) &&
          err.find("cannot take a card name from '/'") != std::string::npos &&
          err.find("--sdcard-file-dest") != std::string::npos, err);
    check("SDFA-D05", "a host name FAT cannot hold is refused, not renamed",
          !sdcard::default_dest_path("dir/caf\xC3\xA9.nex", dest, err) &&
          err.find("--sdcard-file-dest") != std::string::npos, err);

    // ...and add_to_image() really uses it.
    const fs::path img = g_scratch / "defaults.img";
    std::string why;
    if (!make_fixture(img, why)) {
        std::printf("FATAL: cannot build fixture image (%s)\n", why.c_str());
        std::exit(2);
    }
    const fs::path file = g_scratch / "rootme.bin";
    const std::vector<uint8_t> data = payload(1234, 77);
    write_host_file(file, data);
    sdcard::AddSummary sum;
    FileAddStatus st = sdcard::add_to_image(img.string(), file.string(), "", false,
                                            err, &sum);
    check("SDFA-D07", "with no dest a FILE is copied to the card root",
          st == FileAddStatus::Ok && card_file_is(img, "/rootme.bin", data), err);
    check("SDFA-D08", "...and the summary names where it went",
          !sum.is_dir && sum.dest == "/rootme.bin" && sum.files == 1 &&
          sum.bytes == data.size(), sum.dest);

    const fs::path dir = g_scratch / "rootdir";
    fs::create_directories(dir / "inner");
    write_host_file(dir / "inner" / "x.bin", payload(40, 78));
    st = sdcard::add_to_image(img.string(), dir.string(), "", false, err, &sum);
    check("SDFA-D09", "with no dest a DIRECTORY is copied to the card root by name",
          st == FileAddStatus::Ok &&
          card_file_is(img, "/rootdir/inner/x.bin", payload(40, 78)) &&
          sum.is_dir && sum.dest == "/rootdir", err + sum.dest);

    // `/` for a directory: its CONTENTS go into the root.
    const fs::path flat = g_scratch / "flat";
    fs::create_directories(flat);
    write_host_file(flat / "flatfile.bin", payload(33, 79));
    st = sdcard::add_to_image(img.string(), flat.string(), "/", false, err, &sum);
    check("SDFA-D10", "a directory with dest '/' is merged into the card root",
          st == FileAddStatus::Ok && card_file_is(img, "/flatfile.bin", payload(33, 79)) &&
          !card_has(img, "/flat") && sum.dest == "/", err);
    // ...but a FILE cannot become the root.
    const uint64_t before = file_digest(img);
    st = sdcard::add_to_image(img.string(), file.string(), "/", false, err);
    check("SDFA-D11", "a file with dest '/' is refused, card untouched",
          st == FileAddStatus::DestInvalid && file_digest(img) == before, err);
    check("SDFA-D13", "the fixture tree and both FATs survived the default-dest copies",
          fixture_tree_intact(img) && fats_agree(img, why) && free_counts_agree(img), why);
}

// ---------------------------------------------------------------------------
// GH #292 — directory trees (SDFA-T??)
// ---------------------------------------------------------------------------

// The host tree the copy rows use. Created in REVERSE name order, so a writer
// that copies in whatever order the host lists a directory, instead of
// sorting, shows up in SDFA-T05.
void make_host_tree(const fs::path& root) {
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);
    write_host_file(root / "zero.bin", {});
    fs::create_directories(root / "sub" / "nested");
    fs::create_directories(root / "sub" / "empty");
    write_host_file(root / "sub" / "nested" / "inner.dat", payload(300, 104));
    write_host_file(root / "sub" / "deep.bin", payload(9000, 103));
    write_host_file(root / "alpha.bin", payload(700, 101));
    write_host_file(root / "Long Name File.txt", payload(1500, 102));
    write_host_file(root / ".hidden", payload(10, 105));
}

void test_tree() {
    const fs::path img  = g_scratch / "tree.img";
    const fs::path tree = g_scratch / "tree";
    std::string why, err;
    if (!make_fixture(img, why)) {
        std::printf("FATAL: cannot build fixture image (%s)\n", why.c_str());
        std::exit(2);
    }
    make_host_tree(tree);

    const uint32_t free_before = fsinfo_free_count(img);
    sdcard::AddSummary sum;
    FileAddStatus st = sdcard::add_to_image(img.string(), tree.string(), "/TREE",
                                            false, err, &sum);
    check("SDFA-T01", "a directory tree is copied", st == FileAddStatus::Ok, err);
    check("SDFA-T02", "every file in it reads back identical, at its depth",
          card_file_is(img, "/TREE/alpha.bin", payload(700, 101)) &&
          card_file_is(img, "/TREE/Long Name File.txt", payload(1500, 102)) &&
          card_file_is(img, "/TREE/sub/deep.bin", payload(9000, 103)) &&
          card_file_is(img, "/TREE/sub/nested/inner.dat", payload(300, 104)) &&
          card_file_is(img, "/TREE/zero.bin", {}));
    // Hidden files are copied: "nothing is silently skipped" includes them.
    check("SDFA-T03", "a dot-file is copied too, under its own name",
          card_file_is(img, "/TREE/.hidden", payload(10, 105)));
    {
        Fat32Tree t;
        const Fat32Node* e = read_tree(img, t) ? find_node(t, "/TREE/sub/empty") : nullptr;
        check("SDFA-T04", "an empty directory is created, and is empty",
              e && e->is_dir && e->children.empty());
    }
    {
        Fat32Tree t;
        const Fat32Node* d = read_tree(img, t) ? find_node(t, "/TREE") : nullptr;
        std::string order;
        if (d) for (const auto& n : d->children) order += n.name + "|";
        check("SDFA-T05", "entries are written in name order",
              order == ".hidden|Long Name File.txt|alpha.bin|sub|zero.bin|", order);
    }
    check("SDFA-T06", "the summary counts files, new directories and bytes",
          sum.is_dir && sum.dest == "/TREE" && sum.files == 6 &&
          sum.dirs_created == 4 && sum.bytes == 700 + 1500 + 9000 + 300 + 10,
          std::to_string(sum.files) + " files, " +
          std::to_string(sum.dirs_created) + " dirs, " + std::to_string(sum.bytes));
    // Data: 700->2, 1500->3, 9000->18, 300->1, 10->1, 0->0 = 25 clusters.
    // Directories TREE, sub, nested, empty: one 512-byte cluster each (the
    // largest, TREE, holds 10 entries = 320 bytes). Nothing else may move.
    const uint32_t free_after = fsinfo_free_count(img);
    check("SDFA-T07", "the free count drops by exactly the clusters the tree uses",
          free_before != 0xFFFFFFFFu && free_after == free_before - 29,
          std::to_string(free_before) + " -> " + std::to_string(free_after));
    check("SDFA-T08", "the files already on the card are untouched",
          fixture_tree_intact(img));
    check("SDFA-T09", "both FAT copies agree after the tree copy",
          fats_agree(img, why) && free_counts_agree(img), why);

    // ---- merging into what is there -------------------------------------------
    const fs::path more = g_scratch / "more";
    fs::create_directories(more / "sub");
    write_host_file(more / "sub" / "extra.bin", payload(64, 106));
    st = sdcard::add_to_image(img.string(), more.string(), "/TREE", false, err, &sum);
    check("SDFA-T10", "a tree whose directories already exist is MERGED into them",
          st == FileAddStatus::Ok &&
          card_file_is(img, "/TREE/sub/extra.bin", payload(64, 106)) &&
          card_file_is(img, "/TREE/sub/deep.bin", payload(9000, 103)) &&
          sum.dirs_created == 0, err);

    // ---- clashes: refused whole, before anything is written -----------------
    write_host_file(tree / "zzz-new.bin", payload(50, 107));  // not on the card yet
    uint64_t before = file_digest(img);
    st = sdcard::add_to_image(img.string(), tree.string(), "/TREE", false, err);
    check("SDFA-T11", "existing files in the way refuse the WHOLE copy",
          st == FileAddStatus::DestExists, err);
    check("SDFA-T12", "...counting them all and naming the flag that allows it",
          err.find("'/TREE/.hidden' already exists") != std::string::npos &&
          err.find("and so do 5 more files") != std::string::npos &&
          err.find("--sdcard-file-force") != std::string::npos, err);
    check("SDFA-T13", "...with the card byte-for-byte untouched (the new file too)",
          file_digest(img) == before && !card_has(img, "/TREE/zzz-new.bin"));

    write_host_file(tree / "alpha.bin", payload(700, 201));
    st = sdcard::add_to_image(img.string(), tree.string(), "/TREE", true, err, &sum);
    check("SDFA-T14", "--sdcard-file-force replaces the files in the way",
          st == FileAddStatus::Ok &&
          card_file_is(img, "/TREE/alpha.bin", payload(700, 201)) &&
          card_file_is(img, "/TREE/zzz-new.bin", payload(50, 107)), err);
    check("SDFA-T15", "...and a file only the card had is left alone",
          card_file_is(img, "/TREE/sub/extra.bin", payload(64, 106)));

    // A host DIRECTORY where the card has a FILE. A new file sorts ahead of
    // it, so a writer that found the clash only while writing would already
    // have written (and then rolled back) that file, moving bytes.
    const fs::path onfile = g_scratch / "onfile";
    fs::create_directories(onfile / "README.TXT");
    write_host_file(onfile / "README.TXT" / "in.bin", payload(5, 110));
    write_host_file(onfile / "AFIRST.BIN", payload(5, 111));
    before = file_digest(img);
    st = sdcard::add_to_image(img.string(), onfile.string(), "/", false, err);
    check("SDFA-T16", "a directory onto an existing FILE is refused, card untouched",
          st == FileAddStatus::DestInvalid &&
          err.find("already exists on the card as a file") != std::string::npos &&
          file_digest(img) == before, err);
    // A host FILE where the card has a DIRECTORY: `NEXTZXOS` merged into root,
    // again behind a new file.
    const fs::path clash = g_scratch / "clash";
    fs::create_directories(clash);
    write_host_file(clash / "AFIRST.BIN", payload(5, 112));
    write_host_file(clash / "NEXTZXOS", payload(5, 108));
    st = sdcard::add_to_image(img.string(), clash.string(), "/", false, err);
    check("SDFA-T17", "a file onto an existing DIRECTORY is refused, card untouched",
          st == FileAddStatus::DestInvalid &&
          err.find("already exists on the card as a directory") != std::string::npos &&
          file_digest(img) == before, err);

    // A read-only file in the way is not replaced even with force. As in
    // SDFA-W27 the attribute is patched straight into the directory entry.
    const fs::path ro = g_scratch / "ro";
    fs::create_directories(ro);
    write_host_file(ro / "AAFIRST.BIN", payload(20, 113));
    write_host_file(ro / "ZQXTREEO.BIN", payload(20, 109));
    st = sdcard::add_to_image(img.string(), ro.string(), "/", false, err);
    // New bytes for the file that sorts first: replacing it before reaching
    // the read-only one would change the card.
    write_host_file(ro / "AAFIRST.BIN", payload(20, 114));
    bool patched = false;
    if (st == FileAddStatus::Ok) {
        std::fstream f(img, std::ios::in | std::ios::out | std::ios::binary);
        std::vector<char> whole((std::istreambuf_iterator<char>(f)),
                                std::istreambuf_iterator<char>());
        const std::size_t at = std::string(whole.data(), whole.size()).find("ZQXTREEOBIN");
        if (at != std::string::npos) {
            f.clear();
            f.seekp(static_cast<std::streamoff>(at + 11), std::ios::beg);
            const char attr = 0x21;  // AM_ARC | AM_RDO
            f.write(&attr, 1);
            patched = f.good();
        }
    }
    before = file_digest(img);
    st = sdcard::add_to_image(img.string(), ro.string(), "/", true, err);
    check("SDFA-T18", "a read-only file in the way is not replaced even with force",
          patched && st == FileAddStatus::DestInvalid &&
          err.find("read-only") != std::string::npos && file_digest(img) == before,
          patched ? err : "could not build the read-only fixture");
    // The destination of a DIRECTORY is validated like a file's: FAT would
    // strip the trailing dot and create "NAME", which is not what was asked.
    before = file_digest(img);
    st = sdcard::add_to_image(img.string(), more.string(), "/NAME.", false, err);
    check("SDFA-T38", "a directory's malformed destination is refused, card untouched",
          st == FileAddStatus::DestInvalid &&
          err.find("ends in a '.' or a space") != std::string::npos &&
          file_digest(img) == before, err);
    check("SDFA-T19", "after all of it the fixture files and both FATs are intact",
          fixture_tree_intact(img) && fats_agree(img, why) && free_counts_agree(img), why);
}

// Host-side refusals: each one leaves the card byte-for-byte as it was.
void test_tree_refusals() {
    const fs::path img = g_scratch / "refuse.img";
    std::string why, err;
    if (!make_fixture(img, why)) {
        std::printf("FATAL: cannot build fixture image (%s)\n", why.c_str());
        std::exit(2);
    }
    const uint64_t pristine = file_digest(img);
    std::error_code ec;
    auto fresh = [&](const char* name) {
        const fs::path d = g_scratch / name;
        fs::remove_all(d, ec);
        fs::create_directories(d / "sub", ec);
        // A valid file BEFORE the bad entry in name order, so a writer that
        // checked as it went would already have written it.
        write_host_file(d / "a-first.bin", payload(100, 110));
        return d;
    };

    // The link rows that used to copy into the card here live in
    // sdcard_file_add_posix_test (GH #214); SDFA-T31 below still asserts that
    // the card differs from `pristine`, so a plain successful copy comes first.
    {
        const fs::path d = g_scratch / "plain";
        fs::remove_all(d, ec);
        fs::create_directories(d / "sub", ec);
        write_host_file(d / "sub" / "p.bin", payload(66, 119));
        sdcard::add_to_image(img.string(), d.string(), "/PLAIN", false, err);
    }
    const uint64_t base = file_digest(img);
    // Every refusal starts from this card, not from whatever the previous row
    // left: one row that fails by WRITING must not fail every row after it.
    const fs::path base_img = g_scratch / "refuse-base.img";
    fs::copy_file(img, base_img, fs::copy_options::overwrite_existing, ec);

    auto refused = [&](const char* id, const char* desc, FileAddStatus want,
                       const fs::path& d, const char* must_say) {
        std::error_code restore_ec;
        fs::copy_file(base_img, img, fs::copy_options::overwrite_existing, restore_ec);
        const FileAddStatus st =
            sdcard::add_to_image(img.string(), d.string(), "/BAD", false, err);
        check(id, desc,
              st == want && err.find(must_say) != std::string::npos &&
              file_digest(img) == base && !card_has(img, "/BAD"), err);
    };
    {
        const fs::path d = fresh("names");
        write_host_file(d / "sub" / fs::u8path("caf\xC3\xA9.txt"), payload(3, 113));
        refused("SDFA-T25", "a host name FAT cannot hold is refused, card untouched",
                FileAddStatus::DestInvalid, d, "not printable ASCII");
    }
    {
        const fs::path d = fresh("huge");
        { std::ofstream c(d / "sub" / "huge.bin", std::ios::binary); }
        fs::resize_file(d / "sub" / "huge.bin", 0x100000000ull, ec);
        refused("SDFA-T27", "a 4 GiB file inside the tree is refused, card untouched",
                FileAddStatus::SourceUnreadable, d, "4 GiB");
        // ...and one byte less is the largest FAT32 file: it is not refused
        // for its size, only (on this 34 MB card) for want of space.
        fs::resize_file(d / "sub" / "huge.bin", 0xFFFFFFFFull, ec);
        refused("SDFA-T43", "a file of exactly 4 GiB - 1 is not refused for its size",
                FileAddStatus::ImageFull, d, "KB free");
        fs::remove(d / "sub" / "huge.bin", ec);
    }
    {
        // Bigger than the whole 34 MB volume, so the pre-check refuses it.
        const fs::path d = fresh("full");
        { std::ofstream c(d / "sub" / "big.bin", std::ios::binary); }
        fs::resize_file(d / "sub" / "big.bin", 64ull * 1024 * 1024, ec);
        refused("SDFA-T28", "a tree larger than the free space is refused, card untouched",
                FileAddStatus::ImageFull, d, "KB free");
    }
    check("SDFA-T31", "no refusal touched the card: it is the image the links left",
          file_digest(img) != pristine && fixture_tree_intact(img) &&
          fats_agree(img, why) && free_counts_agree(img), why);
}

// A copy that fails PART-WAY is rolled back.
//
// The free-space pre-check is a lower bound — one cluster per new directory —
// so a directory of many long names passes it and then runs out while its
// entries are being written. The card is filled first so that exactly three
// clusters are left: the new directory takes one, two more hold 32 of its
// entries, and the next file cannot be created.
void test_tree_rollback() {
    const fs::path img = g_scratch / "rollback.img";
    std::string why, err;
    if (!make_fixture(img, why)) {
        std::printf("FATAL: cannot build fixture image (%s)\n", why.c_str());
        std::exit(2);
    }
    std::error_code ec;
    // Something to REPLACE, in a directory that already exists, so the
    // rollback has a replaced file it cannot restore.
    const fs::path keep = g_scratch / "keep.bin";
    write_host_file(keep, payload(20, 120));
    sdcard::add_file_to_image(img.string(), keep.string(), "/RB/AAA.BIN", false, err);

    const uint32_t leave = 3;
    const fs::path filler = g_scratch / "filler.bin";
    { std::ofstream c(filler, std::ios::binary); }
    const uint32_t now = fsinfo_free_count(img);
    fs::resize_file(filler, static_cast<std::uintmax_t>(now - leave) * kClusterBytes, ec);
    const FileAddStatus fst =
        sdcard::add_file_to_image(img.string(), filler.string(), "/FILLER.BIN", false, err);
    fs::remove(filler, ec);
    const uint32_t free_before = fsinfo_free_count(img);

    const fs::path many = g_scratch / "many";
    fs::remove_all(many, ec);
    fs::create_directories(many / "lots", ec);
    write_host_file(many / "AAA.BIN", payload(20, 121));      // replaces /RB/AAA.BIN
    for (int i = 0; i < 40; ++i) {
        char name[64];
        std::snprintf(name, sizeof name, "a rather long file name %02d.txt", i);
        write_host_file(many / "lots" / name, {});
    }
    const FileAddStatus st =
        sdcard::add_to_image(img.string(), many.string(), "/RB", true, err);
    check("SDFA-T32", "a copy that runs out of room part-way fails as image-full",
          fst == FileAddStatus::Ok && free_before == leave &&
          st == FileAddStatus::ImageFull,
          "fixture free=" + std::to_string(free_before) + "; " + err);
    check("SDFA-T33", "...says it was rolled back, and that a replaced file is lost",
          err.find("rolled back") != std::string::npos &&
          err.find("1 existing file(s) had already been replaced") != std::string::npos,
          err);
    check("SDFA-T34", "...and nothing it created is left on the card",
          !card_has(img, "/RB/lots") && card_has(img, "/RB"));
    check("SDFA-T35", "...with every cluster it took given back",
          fsinfo_free_count(img) == free_before && fat_scan_free(img) == free_before,
          std::to_string(free_before) + " -> " + std::to_string(fsinfo_free_count(img)) +
          " (FAT scan " + std::to_string(fat_scan_free(img)) + ")");
    check("SDFA-T36", "...and the volume consistent: fixture intact, FATs agree",
          fixture_tree_intact(img) && fats_agree(img, why) && free_counts_agree(img), why);

    // One cluster per new directory is the pre-check's floor: four empty
    // directories cannot fit in three clusters, and that is known before
    // anything is written.
    const fs::path dirs = g_scratch / "dirs";
    fs::remove_all(dirs, ec);
    for (const char* d : {"D1", "D2", "D3", "D4"})
        fs::create_directories(dirs / d, ec);
    const uint64_t before = file_digest(img);
    const FileAddStatus st2 =
        sdcard::add_to_image(img.string(), dirs.string(), "/", false, err);
    check("SDFA-T37", "directories that cannot possibly fit are refused, card untouched",
          fsinfo_free_count(img) == leave && st2 == FileAddStatus::ImageFull &&
          file_digest(img) == before, err);

    // Data is counted in WHOLE clusters: one byte past the three free
    // clusters needs a fourth. Rounding down would pass the pre-check and
    // then run out while writing.
    const fs::path edge = g_scratch / "edge";
    fs::remove_all(edge, ec);
    fs::create_directories(edge, ec);
    write_host_file(edge / "EDGE.BIN", payload(leave * kClusterBytes + 1, 122));
    const FileAddStatus st3 =
        sdcard::add_to_image(img.string(), edge.string(), "/", false, err);
    check("SDFA-T39", "a tree one byte past the free space is refused, card untouched",
          st3 == FileAddStatus::ImageFull && file_digest(img) == before, err);

    // A rollback removes what THIS run created and nothing else — not even a
    // directory it merged into that happens to be empty, which an unlink
    // would succeed on.
    const fs::path emptyd = g_scratch / "emptyd";
    fs::remove_all(emptyd, ec);
    fs::create_directories(emptyd, ec);
    const FileAddStatus mk =
        sdcard::add_to_image(img.string(), emptyd.string(), "/EMPTYDST", false, err);
    const fs::path into = g_scratch / "into";
    fs::remove_all(into, ec);
    fs::create_directories(into / "lots", ec);
    for (int i = 0; i < 40; ++i) {
        char name[64];
        std::snprintf(name, sizeof name, "a rather long file name %02d.txt", i);
        write_host_file(into / "lots" / name, {});
    }
    const uint32_t free4 = fsinfo_free_count(img);
    const FileAddStatus st4 =
        sdcard::add_to_image(img.string(), into.string(), "/EMPTYDST", false, err);
    check("SDFA-T44", "a rollback keeps an empty directory it only merged into",
          mk == FileAddStatus::Ok && st4 == FileAddStatus::ImageFull &&
          card_has(img, "/EMPTYDST") && !card_has(img, "/EMPTYDST/lots") &&
          err.find("could not be removed") == std::string::npos &&
          fsinfo_free_count(img) == free4 && fat_scan_free(img) == free4 &&
          fats_agree(img, why), err + why);
}

// A card whose /P directory holds exactly one FULL 512-byte cluster of
// entries (".", ".." and 14 empty 8.3 files), with `leave` clusters free.
// Anything new in /P makes /P grow by a cluster — which no free-space
// pre-check counts, so it is how a copy runs out AFTER it has started.
fs::path full_parent_fixture(const char* name, uint32_t leave, uint32_t& free_out) {
    const fs::path img = g_scratch / name;
    std::string why, err;
    if (!make_fixture(img, why)) {
        std::printf("FATAL: cannot build fixture image (%s)\n", why.c_str());
        std::exit(2);
    }
    std::error_code ec;
    const fs::path zero = g_scratch / "zero-entry.bin";
    write_host_file(zero, {});
    for (int i = 0; i < 14; ++i) {
        char dest[32];
        std::snprintf(dest, sizeof dest, "/P/F%02d.BIN", i);
        sdcard::add_file_to_image(img.string(), zero.string(), dest, false, err);
    }
    const fs::path filler = g_scratch / "filler-p.bin";
    { std::ofstream c(filler, std::ios::binary); }
    fs::resize_file(filler,
                    static_cast<std::uintmax_t>(fsinfo_free_count(img) - leave) *
                    kClusterBytes, ec);
    sdcard::add_file_to_image(img.string(), filler.string(), "/FILLER.BIN", false, err);
    fs::remove(filler, ec);
    free_out = fsinfo_free_count(img);
    return img;
}

// GH #292 review — a single FILE into directories that do not exist yet.
void test_file_new_dirs() {
    std::string err;
    std::error_code ec;
    const fs::path two = g_scratch / "two-clusters.bin";
    write_host_file(two, payload(2 * kClusterBytes, 140));

    // The pre-check counts the directory to be made: 2 data + 1 directory
    // cannot fit in 2, and that is known before anything is written.
    uint32_t free0 = 0;
    fs::path img = full_parent_fixture("newdir-refuse.img", 2, free0);
    uint64_t before = file_digest(img);
    FileAddStatus st = sdcard::add_file_to_image(img.string(), two.string(),
                                                 "/P/NEWDIR/x.bin", false, err);
    check("SDFA-W56", "a file whose new directory does not fit is refused, card untouched",
          free0 == 2 && st == FileAddStatus::ImageFull && file_digest(img) == before &&
          err.find("(2 clusters of 512 bytes)") != std::string::npos &&
          err.find("needs 2 KB (3 clusters)") != std::string::npos,
          "free=" + std::to_string(free0) + "; " + err);

    // 3 free passes the pre-check, but /P has to grow to hold NEWDIR, so the
    // write runs out. The directory made for the file goes with it.
    uint32_t free1 = 0;
    img = full_parent_fixture("newdir-rollback.img", 3, free1);
    st = sdcard::add_file_to_image(img.string(), two.string(),
                                   "/P/NEWDIR/x.bin", false, err);
    std::string why;
    check("SDFA-W57", "a file that runs out after making its directory removes that directory",
          free1 == 3 && st == FileAddStatus::ImageFull &&
          !card_has(img, "/P/NEWDIR") &&
          err.find("the 1 new directory made for it was removed too") != std::string::npos &&
          err.find("could not be removed") == std::string::npos,
          "free=" + std::to_string(free1) + "; " + err);
    // Everything it made is given back. /P keeps the cluster it grew by —
    // FAT never shrinks a directory — and that is the only residue.
    check("SDFA-W58", "...every cluster it made is given back but /P's growth; FATs agree",
          fsinfo_free_count(img) == free1 - 1 && fat_scan_free(img) == free1 - 1 &&
          fixture_tree_intact(img) && fats_agree(img, why),
          std::to_string(free1) + " -> " + std::to_string(fsinfo_free_count(img)) + why);

    // The largest file FAT32 can hold is 4 GiB - 1: refused only for space.
    {
        const fs::path big = g_scratch / "max.bin";
        { std::ofstream c(big, std::ios::binary); }
        fs::resize_file(big, 0xFFFFFFFFull, ec);
        before = file_digest(img);
        st = sdcard::add_file_to_image(img.string(), big.string(), "/MAX.BIN", false, err);
        check("SDFA-W59", "a file of exactly 4 GiB - 1 is not refused for its size",
              !ec && st == FileAddStatus::ImageFull && file_digest(img) == before, err);
        fs::remove(big, ec);
    }

    // In a tree, a directory that cannot be made for want of room is
    // image-full (6), not an unusable destination (3): one free cluster
    // passes the pre-check for one new directory, but /P must grow too.
    uint32_t free2 = 0;
    img = full_parent_fixture("mkdir-full.img", 1, free2);
    const fs::path t = g_scratch / "onedir";
    fs::remove_all(t, ec);
    fs::create_directories(t / "D1", ec);
    st = sdcard::add_to_image(img.string(), t.string(), "/P", false, err);
    // ...and the cluster f_mkdir took and gave back is free ON THE CARD: no
    // later operation flushes FatFs's FAT window for it (review round 3).
    check("SDFA-T45", "a directory that runs out of room mid-tree is image-full, nothing lost",
          free2 == 1 && st == FileAddStatus::ImageFull && !card_has(img, "/P/D1") &&
          fsinfo_free_count(img) == free2 && fat_scan_free(img) == free2 &&
          fats_agree(img, why),
          "free=" + std::to_string(free2) + " after: FSInfo " +
          std::to_string(fsinfo_free_count(img)) + " FAT scan " +
          std::to_string(fat_scan_free(img)) + "; " + err + why);

    // The same for a single FILE whose one new directory cannot be made.
    uint32_t free3 = 0;
    img = full_parent_fixture("mkdir1-file.img", 1, free3);
    const fs::path z = g_scratch / "z-empty.bin";
    write_host_file(z, {});
    st = sdcard::add_to_image(img.string(), z.string(), "/P/A/z.bin", false, err);
    check("SDFA-W67", "a file whose only new directory cannot be made leaves nothing lost",
          free3 == 1 && st == FileAddStatus::ImageFull && !card_has(img, "/P/A") &&
          fsinfo_free_count(img) == free3 && fat_scan_free(img) == free3 &&
          fats_agree(img, why),
          "free=" + std::to_string(free3) + " after: FSInfo " +
          std::to_string(fsinfo_free_count(img)) + " FAT scan " +
          std::to_string(fat_scan_free(img)) + "; " + err + why);
}

// GH #292 review round 2 — EVERY directory an add makes, at any depth, for a
// file and for a tree alike, is counted up front and removed on failure.
//
// Each scenario puts a 2-cluster file under N new directories below /P (one
// full cluster of entries, so /P must grow to take the first new one — the
// cluster no pre-check counts). The pre-check needs N + 2:
//   * with N + 1 free it refuses, and the card is BYTE-identical;
//   * with N + 2 free it passes, every directory is made, and the very LAST
//     step — the file's data — runs out. All N directories go again: the
//     card's logical content is identical and only /P's growth cluster stays.
// `levels` is 1..3. `tree` copies a directory holding the file to the N-deep
// destination instead of the file itself.
void multi_level(const char* refuse_id, const char* fail_id, bool tree, int levels) {
    static const char* const kFile[] = {"/P/A/x.bin", "/P/A/B/x.bin", "/P/A/B/C/x.bin"};
    static const char* const kTree[] = {"/P/A", "/P/A/B", "/P/A/B/C"};
    std::string err, why;
    std::error_code ec;
    const fs::path src = g_scratch / "lvl";
    fs::remove_all(src, ec);
    fs::create_directories(src, ec);
    write_host_file(src / "x.bin", payload(2 * kClusterBytes, 150));
    auto add = [&](const fs::path& img) {
        return tree ? sdcard::add_to_image(img.string(), src.string(),
                                           kTree[levels - 1], false, err)
                    : sdcard::add_to_image(img.string(), (src / "x.bin").string(),
                                           kFile[levels - 1], false, err);
    };
    const uint32_t need = static_cast<uint32_t>(levels) + 2;
    const std::string tag = std::string(tree ? "tree" : "file") + std::to_string(levels);

    uint32_t f0 = 0;
    fs::path img = full_parent_fixture(("lvl-ref-" + tag + ".img").c_str(), need - 1, f0);
    const uint64_t bytes_before = file_digest(img);
    FileAddStatus st = add(img);
    check(refuse_id, "a copy whose new directories do not fit is refused, card byte-identical",
          f0 == need - 1 && st == FileAddStatus::ImageFull &&
          file_digest(img) == bytes_before, tag + " free=" + std::to_string(f0) + "; " + err);

    uint32_t f1 = 0;
    img = full_parent_fixture(("lvl-fail-" + tag + ".img").c_str(), need, f1);
    const uint64_t tree_before = tree_digest(img);
    st = add(img);
    check(fail_id, "a copy failing at its last step leaves none of its new directories",
          f1 == need && st == FileAddStatus::ImageFull && !card_has(img, "/P/A") &&
          err.find("ran out of space") != std::string::npos &&    // the data: last
          err.find(tree ? (levels == 1 ? "removing the 0 files and 1 directory it had made"
                                       : "removing the 0 files and " +
                                         std::to_string(levels) + " directories it had made")
                        : (levels == 1 ? std::string("the 1 new directory made for it was removed")
                                       : "the " + std::to_string(levels) +
                                         " new directories made for it were removed")) !=
              std::string::npos &&
          tree_digest(img) == tree_before && fsinfo_free_count(img) == f1 - 1 &&
          fat_scan_free(img) == f1 - 1 &&
          err.find("could not be removed") == std::string::npos &&
          fats_agree(img, why),
          tag + " free " + std::to_string(f1) + " -> " +
          std::to_string(fsinfo_free_count(img)) + "; " + err + why);
}

// The second of two new directories cannot be made: /P's growth took the
// room. The first one, already made, must go again — for a file and a tree.
void second_mkdir_runs_out(const char* id, bool tree) {
    std::string err, why;
    std::error_code ec;
    uint32_t f = 0;
    const fs::path img = full_parent_fixture(tree ? "mk2-tree.img" : "mk2-file.img", 2, f);
    const fs::path src = g_scratch / "mk2";
    fs::remove_all(src, ec);
    fs::create_directories(src, ec);
    write_host_file(src / "z.bin", {});
    const uint64_t tree_before = tree_digest(img);
    const FileAddStatus st = tree
        ? sdcard::add_to_image(img.string(), (src).string(), "/P/A/B", false, err)
        : sdcard::add_to_image(img.string(), (src / "z.bin").string(),
                               "/P/A/B/z.bin", false, err);
    check(id, "when the second new directory cannot be made, the first goes too",
          f == 2 && st == FileAddStatus::ImageFull && !card_has(img, "/P/A") &&
          tree_digest(img) == tree_before && fsinfo_free_count(img) == f - 1 &&
          fat_scan_free(img) == f - 1 &&
          err.find("could not be removed") == std::string::npos &&
          fats_agree(img, why),
          "free " + std::to_string(f) + " -> " + std::to_string(fsinfo_free_count(img)) +
          "; " + err + why);
}

// FSInfo's free count set to 0xFFFFFFFF, "unknown" — which FAT32 allows. A
// mount then has to COUNT the free clusters, and f_getfree() marks FSInfo to
// be rewritten: a flush after a mere read would change the card.
bool set_fsinfo_unknown(const fs::path& image) {
    std::fstream f(image, std::ios::in | std::ios::out | std::ios::binary);
    if (!f) return false;
    uint8_t bpb[kSectorSize];
    f.seekg(static_cast<std::streamoff>(static_cast<uint64_t>(kPartLba) * kSectorSize));
    f.read(reinterpret_cast<char*>(bpb), kSectorSize);
    if (!f.good()) return false;
    const uint16_t fsinfo_sec = static_cast<uint16_t>(bpb[48] | (bpb[49] << 8));
    f.seekp(static_cast<std::streamoff>(
        (static_cast<uint64_t>(kPartLba) + fsinfo_sec) * kSectorSize + 488));
    const char ff[4] = {'\xFF', '\xFF', '\xFF', '\xFF'};
    f.write(ff, 4);
    return f.good();
}

// GH #292 review round 4 — a REFUSED copy writes nothing, even where the
// free-space check had to count clusters itself; a copy that MODIFIES the card
// still has FSInfo written to match the FAT.
void test_unknown_fsinfo() {
    std::string why, err;
    std::error_code ec;
    const fs::path img = g_scratch / "fsinfo-unknown.img";
    if (!make_fixture(img, why) || !set_fsinfo_unknown(img)) {
        std::printf("FATAL: cannot build the unknown-FSInfo fixture (%s)\n", why.c_str());
        std::exit(2);
    }
    const bool unknown = fsinfo_free_count(img) == 0xFFFFFFFFu;
    const fs::path f = g_scratch / "u.bin";
    write_host_file(f, payload(100, 160));

    // A clash in a directory that already exists: neither the directory nor
    // the file is touched, so nothing is flushed.
    uint64_t before = file_digest(img);
    FileAddStatus st = sdcard::add_to_image(img.string(), f.string(),
                                            "/NEXTZXOS/KEEPME.BIN", false, err);
    check("SDFA-W68", "a clash refusal on a card with FSInfo unknown is byte-identical",
          unknown && st == FileAddStatus::DestExists && file_digest(img) == before, err);

    const fs::path big = g_scratch / "u-big.bin";
    { std::ofstream c(big, std::ios::binary); }
    fs::resize_file(big, 64ull * 1024 * 1024, ec);
    // Each refusal starts from "unknown" again: a refusal that wrongly
    // flushed would otherwise make FSInfo known for the next one.
    bool reset = set_fsinfo_unknown(img);
    before = file_digest(img);
    st = sdcard::add_to_image(img.string(), big.string(), "/NEW/BIG.BIN", false, err);
    check("SDFA-W69", "a space refusal of a file on a card with FSInfo unknown is byte-identical",
          reset && st == FileAddStatus::ImageFull && file_digest(img) == before, err);

    const fs::path t = g_scratch / "u-tree";
    fs::remove_all(t, ec);
    fs::create_directories(t, ec);
    fs::resize_file(big, 64ull * 1024 * 1024, ec);
    fs::rename(big, t / "big.bin", ec);
    reset = set_fsinfo_unknown(img);
    before = file_digest(img);
    st = sdcard::add_to_image(img.string(), t.string(), "/UT", false, err);
    check("SDFA-T53", "a space refusal of a tree on a card with FSInfo unknown is byte-identical",
          reset && st == FileAddStatus::ImageFull && file_digest(img) == before, err);

    // ...and a copy that does modify the card starts from "unknown" too.
    reset = set_fsinfo_unknown(img);

    // A copy that does modify the card leaves FSInfo KNOWN and right.
    st = sdcard::add_to_image(img.string(), f.string(), "/UOK.BIN", false, err);
    check("SDFA-W70", "a copy on a card with FSInfo unknown leaves it matching the FAT",
          reset && st == FileAddStatus::Ok && free_counts_agree(img) && fats_agree(img, why),
          err + why + " FSInfo " + std::to_string(fsinfo_free_count(img)) +
          " scan " + std::to_string(fat_scan_free(img)));
}

// A create whose name needs more directory entries than one new cluster of
// its (full) directory holds: the directory grows once, then cannot grow
// again, and f_open fails having allocated a cluster that only a flush
// accounts for in FSInfo. Nothing else in the run modifies the card.
void test_create_grows_then_fails() {
    std::string err, why;
    uint32_t f = 0;
    const fs::path img = full_parent_fixture("grow-fail.img", 1, f);
    const fs::path z = g_scratch / "z-grow.bin";
    write_host_file(z, {});
    // 204 characters: 16 LFN entries + 1 short entry = 17 > the 16 a 512-byte
    // cluster holds.
    const std::string dest = "/P/" + std::string(200, 'n') + ".txt";
    const FileAddStatus st = sdcard::add_to_image(img.string(), z.string(), dest, false, err);
    check("SDFA-W71", "a create that grows its directory and then fails keeps FSInfo true",
          f == 1 && st == FileAddStatus::ImageFull && !card_has(img, dest) &&
          free_counts_agree(img) && fats_agree(img, why),
          "free " + std::to_string(f) + " -> FSInfo " + std::to_string(fsinfo_free_count(img)) +
          " scan " + std::to_string(fat_scan_free(img)) + "; " + err + why);
}

void test_multi_level() {
    multi_level("SDFA-W60", "SDFA-W63", false, 1);
    multi_level("SDFA-W61", "SDFA-W64", false, 2);
    multi_level("SDFA-W62", "SDFA-W65", false, 3);
    multi_level("SDFA-T46", "SDFA-T49", true, 1);
    multi_level("SDFA-T47", "SDFA-T50", true, 2);
    multi_level("SDFA-T48", "SDFA-T51", true, 3);
    second_mkdir_runs_out("SDFA-W66", false);
    second_mkdir_runs_out("SDFA-T52", true);
}

// The card fills while a file is being REPLACED: that file is gone (it was
// truncated to be rewritten), and the message has to say so rather than
// claim the card is as it was. A directory of many long names, sorted ahead
// of the replaced file, eats the clusters the pre-check set aside for it.
// Unlike SDFA-T33, where the replacement had already SUCCEEDED, here the
// failing file is the replaced one.
void test_tree_replace_lost() {
    const fs::path img = g_scratch / "lost.img";
    std::string why, err;
    if (!make_fixture(img, why)) {
        std::printf("FATAL: cannot build fixture image (%s)\n", why.c_str());
        std::exit(2);
    }
    std::error_code ec;
    const fs::path small = g_scratch / "small.bin";
    write_host_file(small, payload(100, 130));              // one cluster
    sdcard::add_file_to_image(img.string(), small.string(), "/RL/ZZZ.BIN", false, err);

    // Leave exactly what the pre-check will ask for: 1 (new dir) + 20 (data).
    const uint32_t leave = 21;
    const fs::path filler = g_scratch / "filler2.bin";
    { std::ofstream c(filler, std::ios::binary); }
    fs::resize_file(filler,
                    static_cast<std::uintmax_t>(fsinfo_free_count(img) - leave) *
                    kClusterBytes, ec);
    sdcard::add_file_to_image(img.string(), filler.string(), "/FILLER.BIN", false, err);
    fs::remove(filler, ec);

    const fs::path t = g_scratch / "lost";
    fs::remove_all(t, ec);
    fs::create_directories(t / "lots", ec);
    for (int i = 0; i < 40; ++i) {
        char name[64];
        std::snprintf(name, sizeof name, "a rather long file name %02d.txt", i);
        write_host_file(t / "lots" / name, {});
    }
    // Lowercase on the host so it sorts AFTER "lots" (byte order puts
    // uppercase first); FAT matches it to ZZZ.BIN regardless of case.
    write_host_file(t / "zzz.bin", payload(20 * kClusterBytes, 131));
    const uint32_t free_before = fsinfo_free_count(img);
    const FileAddStatus st =
        sdcard::add_to_image(img.string(), t.string(), "/RL", true, err);
    check("SDFA-T40", "a file lost while being replaced is reported as lost",
          free_before == leave && st == FileAddStatus::ImageFull &&
          err.find("1 existing file(s) had already been replaced") != std::string::npos &&
          free_counts_agree(img) && fats_agree(img, why),
          "fixture free=" + std::to_string(free_before) + "; " + err + why);
}

// ---------------------------------------------------------------------------
// --sdcard-file-add with an SD-writes file bound to the image (SDFA-J??,
// GH #507): the copy goes into the writes file and the image is never written.
//
// Oracles: (O1) FatFs is deterministic (get_fattime() is the fixed 2025-06-01 outside a FatTimeScope, and the copy stamps from host times only: same reads, same writes),
// so an image-mode add to a pristine copy is the reference for what the
// journal must hold; (O2) the journal format table of the developer guide,
// read by the test-local reader in the helpers (not by Journal::lookup);
// (O3) extract_sd_rom, the independent short-name reader.
// ---------------------------------------------------------------------------
void test_journal() {
    std::string why, err;
    std::error_code ec;
    const fs::path pristine = g_scratch / "j-pristine.img";
    if (!make_fixture(pristine, why)) {
        std::printf("FATAL: cannot build fixture image (%s)\n", why.c_str());
        std::exit(2);
    }
    auto copy = [&](const char* name) {
        const fs::path p = g_scratch / name;
        fs::copy_file(pristine, p, fs::copy_options::overwrite_existing, ec);
        return p;
    };
    const fs::path src = g_scratch / "j-DOTEST";
    const std::vector<uint8_t> data = payload(3000, 201);
    write_host_file(src, data);
    const uint64_t pristine_digest = file_digest(pristine);

    // The image-mode reference (O1): the same add on a pristine copy, no journal.
    const fs::path ref = copy("j-ref.img");
    sdcard::add_file_to_image(ref.string(), src.string(), "/DOT/DOTEST", false, err);
    const uint64_t ref_digest = file_digest(ref);

    // J01..J04: one journal-mode add, then the refusal of a second one.
    {
        const fs::path img = copy("j1.img"), jf = g_scratch / "j1.jsdw";
        sd_write_journal::forget_all_for_test();
        bind_journal(img, jf);
        const FileAddStatus st =
            sdcard::add_file_to_image(img.string(), src.string(), "/DOT/DOTEST", false, err);
        check("SDFA-J01", "a journal-mode add returns Ok and leaves the image byte-identical",
              st == FileAddStatus::Ok && file_digest(img) == pristine_digest, err);

        const fs::path app = copy("j1-app.img");
        const bool applied = apply_journal(jf, app);
        check("SDFA-J02", "the journal laid over the pristine card equals the image-mode result",
              applied && file_digest(app) == ref_digest);

        std::vector<uint8_t> got;
        check("SDFA-J03", "on the applied card the file reads back, the old tree is intact and the FATs agree",
              extract_sd_rom(app.string(), "/DOT/DOTEST", got) && got == data &&
              fixture_tree_intact(app) && fats_agree(app, why), why);

        const uint64_t jd = file_digest(jf);
        const FileAddStatus st2 =
            sdcard::add_file_to_image(img.string(), src.string(), "/DOT/DOTEST", false, err);
        check("SDFA-J04", "a second add to the same dest is refused with DestExists and the journal is untouched",
              st2 == FileAddStatus::DestExists && file_digest(jf) == jd, err);

        // J05: replaced with force and different bytes.
        const std::vector<uint8_t> data2 = payload(3000, 202);
        const fs::path src2 = g_scratch / "j-DOTEST2";
        write_host_file(src2, data2);
        const FileAddStatus st3 =
            sdcard::add_file_to_image(img.string(), src2.string(), "/DOT/DOTEST", true, err);
        const fs::path app2 = copy("j5-app.img");
        const bool applied2 = apply_journal(jf, app2);
        check("SDFA-J05", "a forced replace in journal mode reads back the new bytes and leaves the image alone",
              st3 == FileAddStatus::Ok && applied2 &&
              extract_sd_rom(app2.string(), "/DOT/DOTEST", got) && got == data2 &&
              file_digest(img) == pristine_digest, err);
        sd_write_journal::forget_all_for_test();
    }

    // J06: two different files in two calls into one journal.
    {
        const fs::path img = copy("j6.img"), jf = g_scratch / "j6.jsdw";
        const fs::path srcb = g_scratch / "j-OTHER";
        const std::vector<uint8_t> datab = payload(1500, 204);
        write_host_file(srcb, datab);
        const fs::path ref2 = copy("j6-ref.img");
        sdcard::add_file_to_image(ref2.string(), src.string(), "/DOT/A.BIN", false, err);
        sdcard::add_file_to_image(ref2.string(), srcb.string(), "/DOT/B.BIN", false, err);
        sd_write_journal::forget_all_for_test();
        bind_journal(img, jf);
        const FileAddStatus a =
            sdcard::add_file_to_image(img.string(), src.string(), "/DOT/A.BIN", false, err);
        const FileAddStatus b =
            sdcard::add_file_to_image(img.string(), srcb.string(), "/DOT/B.BIN", false, err);
        const fs::path app = copy("j6-app.img");
        const bool applied = apply_journal(jf, app);
        std::vector<uint8_t> ga, gb;
        check("SDFA-J06", "two adds into one journal both read back, the FATs agree and the card equals the image-mode result",
              a == FileAddStatus::Ok && b == FileAddStatus::Ok && applied &&
              extract_sd_rom(app.string(), "/DOT/A.BIN", ga) && ga == data &&
              extract_sd_rom(app.string(), "/DOT/B.BIN", gb) && gb == datab &&
              fats_agree(app, why) && file_digest(app) == file_digest(ref2), why);
        sd_write_journal::forget_all_for_test();
    }

    // J07: an add refused before writing leaves no journal file.
    {
        const fs::path img = copy("j7.img"), jf = g_scratch / "j7.jsdw";
        sd_write_journal::forget_all_for_test();
        bind_journal(img, jf);
        const FileAddStatus st =
            sdcard::add_file_to_image(img.string(), src.string(), "/README.TXT", false, err);
        check("SDFA-J07", "an add refused before writing (DestExists) creates no writes file",
              st == FileAddStatus::DestExists && !fs::exists(jf, ec), err);
        sd_write_journal::forget_all_for_test();
    }

    // J08: a directory tree.
    {
        const fs::path tree = g_scratch / "j-tree";
        fs::remove_all(tree, ec);
        fs::create_directories(tree / "sub", ec);
        write_host_file(tree / "one.bin", payload(700, 205));
        write_host_file(tree / "two.bin", payload(1300, 206));
        write_host_file(tree / "sub" / "three.bin", payload(90, 207));
        const fs::path ref3 = copy("j8-ref.img");
        sdcard::add_to_image(ref3.string(), tree.string(), "/TREE", false, err);
        const fs::path img = copy("j8.img"), jf = g_scratch / "j8.jsdw";
        sd_write_journal::forget_all_for_test();
        bind_journal(img, jf);
        const FileAddStatus st = sdcard::add_to_image(img.string(), tree.string(), "/TREE", false, err);
        const fs::path app = copy("j8-app.img");
        const bool applied = apply_journal(jf, app);
        check("SDFA-J08", "a directory add in journal mode equals the image-mode result and leaves the image alone",
              st == FileAddStatus::Ok && applied && file_digest(app) == file_digest(ref3) &&
              file_digest(img) == pristine_digest &&
              card_file_is(app, "/TREE/sub/three.bin", payload(90, 207)), err);
        sd_write_journal::forget_all_for_test();
    }

    // J09, J10: a journal that rewrote the MBR or the BPB is refused up front.
    {
        const std::vector<uint8_t> junk(512, 0xE5);
        const fs::path img = copy("j9.img"), jf = g_scratch / "j9.jsdw";
        sd_write_journal::forget_all_for_test();
        bind_journal(img, jf);
        sd_write_journal::for_image(img.string())->commit(0, junk.data());
        const uint64_t jd = file_digest(jf);
        const FileAddStatus st =
            sdcard::add_file_to_image(img.string(), src.string(), "/DOT/DOTEST", false, err);
        check("SDFA-J09", "a journal holding sector 0 is refused with ImageUnusable, naming the writes file, nothing written",
              st == FileAddStatus::ImageUnusable && err.find(jf.string()) != std::string::npos &&
              err.find("--sdcard-writes-reset") != std::string::npos &&
              file_digest(jf) == jd && file_digest(img) == pristine_digest, err);
        sd_write_journal::forget_all_for_test();

        const fs::path img2 = copy("j10.img"), jf2 = g_scratch / "j10.jsdw";
        bind_journal(img2, jf2);
        sd_write_journal::for_image(img2.string())->commit(kPartLba, junk.data());
        const uint64_t jd2 = file_digest(jf2);
        const FileAddStatus st2 =
            sdcard::add_file_to_image(img2.string(), src.string(), "/DOT/DOTEST", false, err);
        check("SDFA-J10", "a journal holding the partition boot sector is refused with ImageUnusable, nothing written",
              st2 == FileAddStatus::ImageUnusable && err.find(jf2.string()) != std::string::npos &&
              file_digest(jf2) == jd2 && file_digest(img2) == pristine_digest, err);
        sd_write_journal::forget_all_for_test();
    }

    // J11: the esxDOS stand-in's kept file survives an add.
    {
        const fs::path img = copy("j11.img"), jf = g_scratch / "j11.jsdw";
        sd_write_journal::forget_all_for_test();
        bind_journal(img, jf);
        const std::vector<uint8_t> kept = payload(40, 208);
        sd_write_journal::for_image(img.string())->commit_file("SAVE.DAT", kept);
        const FileAddStatus st =
            sdcard::add_file_to_image(img.string(), src.string(), "/DOT/DOTEST", false, err);
        sd_write_journal::forget_all_for_test();
        const bool rebound = bind_journal(img, jf, true);
        const auto kf = rebound ? sd_write_journal::for_image(img.string())->kept_file()
                                : std::nullopt;
        check("SDFA-J11", "the kept esxDOS file is still the journal's kept file after an add and a rebind",
              st == FileAddStatus::Ok && kf && kf->name == "SAVE.DAT" && kf->data == kept, err);
        sd_write_journal::forget_all_for_test();
    }

    // J12, J13: the glue itself, in journal mode.
    {
        const fs::path img = copy("j12.img"), jf = g_scratch / "j12.jsdw";
        sd_write_journal::forget_all_for_test();
        bind_journal(img, jf);
        auto j = sd_write_journal::for_image(img.string());
        const std::vector<uint8_t> mark(512, 0xA5);
        j->commit(kPartLba + 11, mark.data());
        bool attached = fatfs_glue::attach(0, img.string(), kPartLba, kPartSectors, err, j);
        std::vector<uint8_t> buf(3 * 512);
        const DRESULT rr = disk_read(0, buf.data(), 10, 3);
        const std::vector<uint8_t> s0(buf.begin(), buf.begin() + 512);
        const std::vector<uint8_t> s1(buf.begin() + 512, buf.begin() + 1024);
        const std::vector<uint8_t> s2(buf.begin() + 1024, buf.end());
        check("SDFA-J12", "a three-sector read returns image, journal, image for sectors 10, 11, 12",
              attached && rr == RES_OK && s0 == image_sector(img, kPartLba + 10) && s1 == mark &&
              s2 == image_sector(img, kPartLba + 12), err);
        fatfs_glue::detach(0);

        // J13: a two-sector write lands in the journal at ABSOLUTE sectors.
        std::vector<uint8_t> w(2 * 512);
        for (std::size_t i = 0; i < w.size(); ++i) w[i] = static_cast<uint8_t>(i * 7 + 3);
        const fs::path jf13 = g_scratch / "j13.jsdw";
        sd_write_journal::forget_all_for_test();
        bind_journal(img, jf13);
        j = sd_write_journal::for_image(img.string());
        attached = fatfs_glue::attach(0, img.string(), kPartLba, kPartSectors, err, j);
        const DRESULT wr = disk_write(0, w.data(), 20, 2);
        fatfs_glue::detach(0);
        std::map<uint32_t, std::vector<uint8_t>> recs;
        const bool read_ok = read_journal_file(jf13, recs);
        check("SDFA-J13", "a two-sector write adds records for absolute sectors part+20 and part+21 and the image is unchanged",
              attached && wr == RES_OK && read_ok && recs.size() == 2 &&
              recs.count(kPartLba + 20) && recs.count(kPartLba + 21) &&
              recs[kPartLba + 20] == std::vector<uint8_t>(w.begin(), w.begin() + 512) &&
              recs[kPartLba + 21] == std::vector<uint8_t>(w.begin() + 512, w.end()) &&
              file_digest(img) == pristine_digest, err);
        sd_write_journal::forget_all_for_test();
    }

    // J14: a forced same-size replace does not grow the writes file.
    {
        const fs::path img = copy("j14.img"), jf = g_scratch / "j14.jsdw";
        sd_write_journal::forget_all_for_test();
        bind_journal(img, jf);
        const FileAddStatus a =
            sdcard::add_file_to_image(img.string(), src.string(), "/DOT/DOTEST", false, err);
        sd_write_journal::forget_all_for_test();
        bind_journal(img, jf, true);                       // bind compacts
        const uint64_t len1 = fs::exists(jf, ec) ? fs::file_size(jf, ec) : 0;
        const fs::path src3 = g_scratch / "j-DOTEST3";
        write_host_file(src3, payload(3000, 209));
        const FileAddStatus b =
            sdcard::add_file_to_image(img.string(), src3.string(), "/DOT/DOTEST", true, err);
        sd_write_journal::forget_all_for_test();
        bind_journal(img, jf, true);
        const uint64_t len2 = fs::exists(jf, ec) ? fs::file_size(jf, ec) : 0;
        check("SDFA-J14", "a forced same-size replace leaves the writes file the same length after a rebind",
              a == FileAddStatus::Ok && b == FileAddStatus::Ok && len1 > 64 && len1 == len2,
              std::to_string(len1) + " vs " + std::to_string(len2) + " " + err);
        sd_write_journal::forget_all_for_test();
    }

    // J15 (GH #647): the host time reaches the card the writes file describes.
    {
        const fs::path img = copy("j15.img"), jf = g_scratch / "j15.jsdw";
        const fs::path srct = g_scratch / "j-TIMED";
        write_host_file(srct, payload(500, 310));
        set_host_mtime(srct, 2026, 12, 20, 21, 0, 4);
        sd_write_journal::forget_all_for_test();
        bind_journal(img, jf);
        const FileAddStatus st =
            sdcard::add_file_to_image(img.string(), srct.string(), "/TIMED.BIN", false, err);
        const fs::path app = copy("j15-app.img");
        const bool applied = apply_journal(jf, app);
        const RawDirent e = raw_dirent(app, "/TIMED.BIN");
        check("SDFA-J15", "journal mode: the card the writes file describes carries the host time and the image is untouched",
              st == FileAddStatus::Ok && applied && file_digest(img) == pristine_digest &&
              stamped(e, dent_date(2026, 12, 20), dent_time(21, 0, 4)),
              err + stamp_detail(e));
        sd_write_journal::forget_all_for_test();
    }
}

// ---------------------------------------------------------------------------
// Timestamps (SDFA-T54..T62, SDFA-J15; GH #647): a copied entry carries its
// HOST modification time, not FatFs's fixed no-RTC 2025-06-01.
//
// Oracle: the FAT32 specification's directory-entry layout, read RAW by the
// test-local reader in sdcard_dirent_oracle.h (neither fat32_read_tree nor
// FatFs); expectations are packed here with the bit layout spelled out, from
// the LOCAL instant the host file was set to (FAT stores local time).
// ---------------------------------------------------------------------------
void test_timestamps() {
    std::string why, err;
    std::error_code ec;
    const fs::path img = g_scratch / "ts.img";
    if (!make_fixture(img, why)) {
        std::printf("FATAL: cannot build fixture image (%s)\n", why.c_str());
        std::exit(2);
    }

    // T54: a single file keeps its host time, in the modification AND creation fields.
    const fs::path hello = g_scratch / "ts-hello.txt";
    write_host_file(hello, payload(100, 301));
    set_host_mtime(hello, 2026, 12, 20, 21, 0, 4);
    FileAddStatus st = sdcard::add_to_image(img.string(), hello.string(), "/HELLO.TXT", false, err);
    {
        const RawDirent e = raw_dirent(img, "/HELLO.TXT");
        check("SDFA-T54", "a copied file keeps its host date and time, in the modified and created fields",
              st == FileAddStatus::Ok && stamped(e, dent_date(2026, 12, 20), dent_time(21, 0, 4)),
              err + stamp_detail(e));
    }

    // T55: a forced replace takes the replacement's time.
    const fs::path hello2 = g_scratch / "ts-hello2.txt";
    write_host_file(hello2, payload(120, 302));
    set_host_mtime(hello2, 2026, 2, 2, 10, 20, 30);
    st = sdcard::add_to_image(img.string(), hello2.string(), "/HELLO.TXT", true, err);
    {
        const RawDirent e = raw_dirent(img, "/HELLO.TXT");
        check("SDFA-T55", "a forced replace takes the replacement's host time",
              st == FileAddStatus::Ok && stamped(e, dent_date(2026, 2, 2), dent_time(10, 20, 30)),
              err + stamp_detail(e));
    }

    // T56: a tree; every file and folder its OWN host time. Set after the
    // contents exist (creating a file changes its folder's mtime), deepest first.
    const fs::path tree = g_scratch / "ts-tree";
    fs::remove_all(tree, ec);
    fs::create_directories(tree / "sub" / "empty");
    write_host_file(tree / "a.bin", payload(40, 303));
    write_host_file(tree / "sub" / "b.bin", payload(40, 304));
    write_host_file(tree / "z.bin", {});
    set_host_mtime(tree / "z.bin", 2020, 2, 3, 4, 5, 6);
    set_host_mtime(tree / "a.bin", 2024, 3, 4, 5, 6, 8);
    set_host_mtime(tree / "sub" / "b.bin", 2025, 7, 8, 9, 10, 12);
    set_host_mtime(tree / "sub" / "empty", 2023, 1, 2, 3, 4, 6);
    set_host_mtime(tree / "sub", 2022, 11, 12, 13, 14, 16);
    set_host_mtime(tree, 2021, 9, 10, 11, 12, 14);
    st = sdcard::add_to_image(img.string(), tree.string(), "/TT", false, err);
    {
        // The "." entry inside a made folder carries the folder's date too (a listing shows it).
        const RawDirent dot = raw_dirent(img, "/TT/sub/.");
        check("SDFA-T63", "a copied folder's own \".\" entry carries the folder's host time, not FatFs's default",
              st == FileAddStatus::Ok && dot.found && dot.wrt_date == dent_date(2022, 11, 12) &&
              dot.wrt_time == dent_time(13, 14, 16),
              err + stamp_detail(dot));
    }
    {
        const RawDirent d0 = raw_dirent(img, "/TT"), d1 = raw_dirent(img, "/TT/sub"),
                        d2 = raw_dirent(img, "/TT/sub/empty"), f0 = raw_dirent(img, "/TT/a.bin"),
                        f1 = raw_dirent(img, "/TT/sub/b.bin"), z = raw_dirent(img, "/TT/z.bin");
        check("SDFA-T56", "a copied tree gives every file and folder its own host time",
              st == FileAddStatus::Ok &&
              stamped(d0, dent_date(2021, 9, 10), dent_time(11, 12, 14)) &&
              stamped(d1, dent_date(2022, 11, 12), dent_time(13, 14, 16)) &&
              stamped(d2, dent_date(2023, 1, 2), dent_time(3, 4, 6)) &&
              stamped(f0, dent_date(2024, 3, 4), dent_time(5, 6, 8)) &&
              stamped(f1, dent_date(2025, 7, 8), dent_time(9, 10, 12)) &&
              stamped(z, dent_date(2020, 2, 3), dent_time(4, 5, 6)),
              err + stamp_detail(d0) + " | " + stamp_detail(d1) + " | " + stamp_detail(d2) + " | " +
              stamp_detail(f0) + " | " + stamp_detail(f1));
    }

    // T57: merging into an existing folder leaves its own entry alone.
    {
        const RawDirent before = raw_dirent(img, "/TT");
        const fs::path more = g_scratch / "ts-more";
        fs::remove_all(more, ec);
        fs::create_directories(more);
        write_host_file(more / "c.bin", payload(40, 305));
        set_host_mtime(more / "c.bin", 2020, 5, 6, 7, 8, 10);
        set_host_mtime(more, 2019, 4, 5, 6, 7, 8);
        st = sdcard::add_to_image(img.string(), more.string(), "/TT", false, err);
        const RawDirent after = raw_dirent(img, "/TT");
        const RawDirent c = raw_dirent(img, "/TT/c.bin");
        check("SDFA-T57", "a copy merged into an existing folder leaves that folder's entry byte-identical",
              st == FileAddStatus::Ok && before.found && after.found && before.raw == after.raw &&
              stamped(c, dent_date(2020, 5, 6), dent_time(7, 8, 10)),
              err + stamp_detail(before) + " -> " + stamp_detail(after));
    }

    // T58: folders made along the destination path take the copied item's time.
    {
        st = sdcard::add_to_image(img.string(), hello.string(), "/NEWA/NEWB/F.BIN", false, err);
        const RawDirent a = raw_dirent(img, "/NEWA"), b = raw_dirent(img, "/NEWA/NEWB"),
                        f = raw_dirent(img, "/NEWA/NEWB/F.BIN");
        const FileAddStatus st2 = sdcard::add_to_image(img.string(), tree.string(), "/NEWC/TREE", false, err);
        const RawDirent c = raw_dirent(img, "/NEWC"), t = raw_dirent(img, "/NEWC/TREE");
        const uint16_t fd = dent_date(2026, 12, 20), ft = dent_time(21, 0, 4);
        const uint16_t td = dent_date(2021, 9, 10), tt = dent_time(11, 12, 14);
        check("SDFA-T58", "folders made on the way to the destination take the copied item's time",
              st == FileAddStatus::Ok && st2 == FileAddStatus::Ok && stamped(a, fd, ft) &&
              stamped(b, fd, ft) && stamped(f, fd, ft) && stamped(c, td, tt) && stamped(t, td, tt),
              err + stamp_detail(a) + " | " + stamp_detail(b) + " | " + stamp_detail(c));
    }

    // T59: destination "/" (the root has no entry): Ok, files stamped.
    {
        const fs::path rt = g_scratch / "ts-root";
        fs::remove_all(rt, ec);
        fs::create_directories(rt);
        write_host_file(rt / "r.bin", payload(40, 306));
        set_host_mtime(rt / "r.bin", 2018, 8, 9, 10, 11, 12);
        set_host_mtime(rt, 2017, 7, 8, 9, 10, 12);
        st = sdcard::add_to_image(img.string(), rt.string(), "/", false, err);
        const RawDirent r = raw_dirent(img, "/r.bin");
        check("SDFA-T59", "a folder copied to the card root succeeds and its files are stamped",
              st == FileAddStatus::Ok && stamped(r, dent_date(2018, 8, 9), dent_time(10, 11, 12)),
              err + stamp_detail(r));
    }

    // T60: exact values, including the two boundaries and the 2-second field.
    {
        uint16_t d = 0, t = 0;
        fat_timestamp(ft_local(1980, 1, 1, 0, 0, 0), d, t);
        const bool lo = d == 0x0021 && t == 0x0000;
        fat_timestamp(ft_local(2107, 12, 31, 23, 59, 58), d, t);
        const bool hi = d == 0xFF9F && t == 0xBF7D;
        fat_timestamp(ft_local(2026, 12, 20, 21, 0, 5), d, t);
        const bool odd = d == dent_date(2026, 12, 20) && t == dent_time(21, 0, 4) && (t & 31) == 2;
        // In-range times INSIDE the two edge years: not the clamp constants, so an off-by-one year test fails them.
        fat_timestamp(ft_local(1980, 6, 15, 12, 0, 0), d, t);
        const bool lo_in = d == dent_date(1980, 6, 15) && t == dent_time(12, 0, 0);
        fat_timestamp(ft_local(2107, 6, 15, 12, 0, 0), d, t);
        const bool hi_in = d == dent_date(2107, 6, 15) && t == dent_time(12, 0, 0);
        check("SDFA-T60", "fat_timestamp packs the 1980 and 2107 boundaries exactly, keeps mid-1980 and mid-2107 times unclamped, and halves the seconds",
              lo && hi && odd && lo_in && hi_in);
    }

    // T61: out-of-range times clamp as a WHOLE stamp (the vfat driver's rule).
    {
        uint16_t d = 0, t = 0;
        auto is_low = [&](int y, int mo, int dd, int h, int mi, int s) {
            fat_timestamp(ft_local(y, mo, dd, h, mi, s), d, t);
            return d == 0x0021 && t == 0x0000;
        };
        auto is_high = [&](int y, int mo, int dd, int h, int mi, int s) {
            fat_timestamp(ft_local(y, mo, dd, h, mi, s), d, t);
            return d == 0xFF9F && t == 0xBF7D;
        };
        check("SDFA-T61", "times before 1980 and from 2108 on clamp to the whole first and last stamp",
              is_low(1979, 12, 31, 23, 59, 59) && is_low(1975, 7, 4, 12, 0, 0) &&
              is_high(2108, 1, 1, 0, 0, 0) && is_high(2150, 6, 15, 12, 0, 0));
    }

    // T62: end to end through a copy (the 2150 half is SDFA-P20, which needs a host that stores such a time).
    {
        const fs::path old_f = g_scratch / "ts-old.bin";
        write_host_file(old_f, payload(30, 307));
        const bool set1 = set_host_mtime(old_f, 1975, 7, 4, 12, 0, 0);
        const FileAddStatus s1 = sdcard::add_to_image(img.string(), old_f.string(), "/OLD.BIN", false, err);
        const RawDirent o = raw_dirent(img, "/OLD.BIN");
        check("SDFA-T62", "a file dated 1975 is copied with the clamped stamp",
              set1 && s1 == FileAddStatus::Ok && stamped(o, 0x0021, 0x0000), stamp_detail(o));
    }

    // T64: get_fattime() is the default outside a scope, the innermost stamp inside nested scopes, and
    // restores on each close. The default is the FF_NORTC_* date and, literally, 2025-06-01.
    {
        const uint32_t dflt = (static_cast<uint32_t>(FF_NORTC_YEAR - 1980) << 25) |
                              (static_cast<uint32_t>(FF_NORTC_MON) << 21) |
                              (static_cast<uint32_t>(FF_NORTC_MDAY) << 16);
        const uint32_t literal = (45u << 25) | (6u << 21) | (1u << 16);
        const bool d0 = get_fattime() == dflt && dflt == literal;
        bool inner = false, outer = false, back = false, after = false;
        {
            FatTimeScope a(dent_date(2020, 2, 3), dent_time(4, 5, 6));
            outer = get_fattime() == ((static_cast<uint32_t>(dent_date(2020, 2, 3)) << 16) | dent_time(4, 5, 6));
            {
                FatTimeScope b(dent_date(2021, 7, 8), dent_time(9, 10, 12));
                inner = get_fattime() == ((static_cast<uint32_t>(dent_date(2021, 7, 8)) << 16) | dent_time(9, 10, 12));
            }
            back = get_fattime() == ((static_cast<uint32_t>(dent_date(2020, 2, 3)) << 16) | dent_time(4, 5, 6));
        }
        after = get_fattime() == dflt;
        check("SDFA-T64", "get_fattime() is the 2025-06-01 default outside a scope, the innermost stamp inside nested scopes, and each close restores the one before",
              d0 && outer && inner && back && after);
    }
}

}  // namespace

int main() {
    std::error_code ec;
    const char* env_tmp = std::getenv("TMPDIR");
    const fs::path base = env_tmp && *env_tmp ? fs::path(env_tmp)
                                              : fs::temp_directory_path();
    // Unique per run so two concurrent invocations (or a leftover directory
    // from a killed one) never share fixtures.
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    g_scratch = base / ("jnext-sdfa-" + std::to_string(static_cast<unsigned long long>(stamp)));
    fs::create_directories(g_scratch, ec);
    if (ec) {
        std::printf("FATAL: cannot create scratch directory %s (%s)\n",
                    g_scratch.string().c_str(), ec.message().c_str());
        return 2;
    }

    test_paths();
    test_writes();
    test_usage();
    test_defaults();
    test_tree();
    test_tree_refusals();
    test_tree_rollback();
    test_tree_replace_lost();
    test_file_new_dirs();
    test_multi_level();
    test_unknown_fsinfo();
    test_create_grows_then_fails();
    test_journal();
    test_timestamps();

    fs::remove_all(g_scratch, ec);

    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n",
                g_total, g_pass, g_fail, g_skip);
    return g_fail == 0 ? 0 : 1;
}
