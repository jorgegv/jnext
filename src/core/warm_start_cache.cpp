#include "core/warm_start_cache.h"

#include "core/log.h"
#include "core/sdcard_provisioner.h"
#include "core/sha256.h"

#include <zlib.h>

#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace warm_start {
namespace {

// ---------------------------------------------------------------------------
// File layout — a PLAIN header followed by a DEFLATED payload
// ---------------------------------------------------------------------------
//
// The payload is zlib-compressed and the 144-byte header is not, deliberately.
//
// The header carries the four identity fields the loader validates BEFORE it
// is willing to trust a byte of the payload. Compressing it would mean
// inflating ~2.3 MB of a file that has not yet been shown to be this build's,
// this machine's or this SD image's — i.e. doing the expensive work on
// unvalidated input, and sizing the output buffer from a length read out of
// that same input. Every refusal below (wrong magic, wrong machine, wrong
// SD image key, wrong plain length, truncation) is answerable from 144 plain bytes,
// and that ordering — establish identity, then decompress — is what keeps the
// length guard meaningful. A guard that runs after the thing it guards is not
// one.
//
// There is a mechanical reason pulling the same way: zlib's `uncompress()`
// wants the exact uncompressed size up front. That number IS `plain_bytes`,
// and it lives in the plain header. Compressing the header would leave the
// reader with no way to learn its own output size except by trusting the
// stream to tell it.
//
// The cost of keeping it plain is 144 bytes out of ~130 KB.
//
// Measured on the real recording (2026-09-23): 2 293 061 plain bytes, of
// which RAM is 91.5 % and 89.5 % of the whole file is zero. deflate level 9
// takes it to ~129 KB — 5.6 % of the original. zlib rather than zstd because
// zlib is ALREADY a required dependency (`find_package(ZLIB REQUIRED)`,
// CMakeLists.txt:151; rzx.h, szx_loader.cpp and sdcard_provisioner.cpp all
// use it), and a new dependency for the last 30 KB of a local cache file is
// not a trade this project makes.
//
//   offset  size  field
//   ------  ----  ---------------------------------------------------------
//        0     8  magic "JNEXTWS4"
//        8     4  state-stream format version (u32 LE)
//       12     4  machine type                (u32 LE)
//       16     8  PLAIN payload length        (u64 LE)  <- identity
//       24     8  SD image size in bytes      (u64 LE)  <- identity
//       32     8  SD image mtime, file_clock ticks (i64 LE) <- identity
//       40    32  SD image SHA-256 (zero = none)   <- identity
//       72     4  recording-procedure version (u32 LE) <- identity
//       76     4  boot recording only: number N of 8-byte read-set runs that follow the
//                     header (u32 LE); 0 in every NEX recording (it was reserved, zero)
//       80     8  reserved, zero
//       88     8  STORED payload length       (u64 LE)  <- bytes on disk
//       96     8  second SD image size        (u64 LE)  <- identity (0 = none)
//      104     8  second SD image mtime       (i64 LE)  <- identity
//      112    32  second SD card's write-journal digest (zero = none) <- identity
//      144  8*N  boot recording only: N runs of (u32 LE first sector, u32 LE count)
//    144+8N  ...  zlib stream, exactly `stored` bytes
//
// "JNEXTWS4" — 8 bytes, no terminator. The trailing digit is a FILE-layout
// generation, distinct from Identity::format_version (which versions the
// state stream inside). It went 1 -> 2 when the payload stopped being the raw
// stream, and 2 -> 3 (GH #396) when the 64-byte SD digest field became the
// image's size and mtime; the stream itself did not change either time, so
// kFormatVersion did not. It went 3 -> 4 (GH #505) when the second SD card's
// size, mtime and write-journal digest joined the identity and the header
// grew to 144 bytes. An older
// file therefore fails at the magic - the first and cheapest check - rather
// than being read with the wrong layout.
constexpr char kMagic[8] = {'J', 'N', 'E', 'X', 'T', 'W', 'S', '4'};

// Header field offsets. Written and read from the same constants so the two
// sides cannot drift.
constexpr size_t kOffMagic        = 0;    // 8
constexpr size_t kOffFormatVer    = 8;    // u32
constexpr size_t kOffMachineType  = 12;   // u32
constexpr size_t kOffPlainBytes   = 16;   // u64 — uncompressed stream length
constexpr size_t kOffSdBytes      = 24;   // u64 — SD image size
constexpr size_t kOffSdMtime      = 32;   // i64 — SD image mtime, raw file_clock ticks
constexpr size_t kOffSdSha256     = 40;   // 32 bytes — SD image SHA-256, zero = none
constexpr size_t kOffRecordingVer = 72;   // u32 - recording procedure version
constexpr size_t kOffRunCount     = 76;   // u32 - boot recording: read-set runs after the header
constexpr size_t kOffStoredBytes  = 88;   // u64 — compressed payload length
constexpr size_t kOffSd2Bytes     = 96;   // u64 - second SD image size (0 = none)
constexpr size_t kOffSd2Mtime     = 104;  // i64 - second SD image mtime
constexpr size_t kOffSd2Journal   = 112;  // 32 bytes - second card's journal digest, zero = none

void put_u32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
    p[2] = static_cast<uint8_t>(v >> 16);
    p[3] = static_cast<uint8_t>(v >> 24);
}
void put_u64(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}
uint32_t get_u32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
uint64_t get_u64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | p[static_cast<size_t>(i)];
    return v;
}

/// Deflate `src` at maximum level. Empty on failure.
///
/// Level 9 rather than the default 6: this is written once per SD image and
/// read on every load, so the asymmetry is entirely in favour of spending the
/// compressor's time. The input is ~90 % zeros, which deflate handles well at
/// any level; 9 costs a fraction of a second on top of a 3.5 s boot.
std::vector<uint8_t> deflate_buffer(const uint8_t* src, size_t src_len)
{
    const uLong bound = compressBound(static_cast<uLong>(src_len));
    std::vector<uint8_t> out(static_cast<size_t>(bound));
    uLongf out_len = static_cast<uLongf>(bound);
    if (compress2(out.data(), &out_len, src, static_cast<uLong>(src_len),
                  Z_BEST_COMPRESSION) != Z_OK)
        return {};
    out.resize(static_cast<size_t>(out_len));
    return out;
}

/// Inflate `src` and require EXACTLY `expect_plain` bytes out.
///
/// The expected size is a parameter rather than something learned from the
/// stream, and the equality is checked rather than the buffer merely being
/// large enough. zlib's `uncompress()` already refuses a stream that wants
/// MORE room than it was given (Z_BUF_ERROR); the explicit comparison
/// afterwards catches the other direction — a stream that inflates to FEWER
/// bytes than the header promised, which would otherwise hand the caller a
/// buffer with a tail of whatever it was resized with. Downstream,
/// `Emulator::load_state` reads that buffer as a sequence of sized fields, so
/// a short stream is precisely the shape that deserialises into the wrong
/// fields instead of failing.
bool inflate_exact(const uint8_t* src, size_t src_len, uint64_t expect_plain,
                   std::vector<uint8_t>& out, std::string& why)
{
    out.assign(static_cast<size_t>(expect_plain), 0);
    uLongf dest_len = static_cast<uLongf>(expect_plain);
    const int rc = uncompress(out.data(), &dest_len, src, static_cast<uLong>(src_len));
    if (rc != Z_OK) {
        out.clear();
        why = "the compressed state stream does not inflate (zlib error " +
              std::to_string(rc) + ")";
        return false;
    }
    if (static_cast<uint64_t>(dest_len) != expect_plain) {
        out.clear();
        why = "the state stream inflates to " + std::to_string(dest_len) +
              " bytes, but its header declares " + std::to_string(expect_plain);
        return false;
    }
    return true;
}

std::string sha256_to_hex(const std::array<uint8_t, 32>& d)
{
    static const char* kHex = "0123456789abcdef";
    std::string s;
    for (uint8_t b : d) {
        s += kHex[b >> 4];
        s += kHex[b & 15];
    }
    return s;
}

}  // namespace

bool parse_sha256_hex(const std::string& hex, std::array<uint8_t, 32>& out)
{
    if (hex.size() != 64) return false;
    std::array<uint8_t, 32> tmp{};
    for (size_t i = 0; i < 64; ++i) {
        const char c = hex[i];
        uint8_t v;
        if (c >= '0' && c <= '9') v = static_cast<uint8_t>(c - '0');
        else if (c >= 'a' && c <= 'f') v = static_cast<uint8_t>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v = static_cast<uint8_t>(c - 'A' + 10);
        else return false;
        tmp[i / 2] = static_cast<uint8_t>((tmp[i / 2] << 4) | v);
    }
    out = tmp;
    return true;
}

std::string cache_dir()
{
    // Derived from the SD directory rather than re-resolving $JNEXT_CONFIG_DIR
    // /$HOME: the cache belongs beside the image it was recorded from, and one
    // resolution means the two cannot end up in different trees when the
    // regression suite points the variable at a per-run directory (GH #65).
    std::filesystem::path sd(sdcard::default_sdcard_dir());
    return (sd.parent_path() / "warm-start").string();
}

std::string cache_path(uint8_t machine_type)
{
    return cache_dir() + "/warm-start-m" + std::to_string(static_cast<int>(machine_type)) +
           ".jwss";
}

std::string cache_path(const Identity& id)
{
    // The suffixes come from the enum and the flag, never from text.
    std::string suffix;
    if (id.board != Board::Issue2) suffix += std::string("-") + board_key(id.board);
    if (id.experimental_core_30303) suffix += "-x30303";
    const std::string m = std::to_string(static_cast<int>(id.machine_type));
    if (id.boot) return cache_dir() + "/boot-m" + m + suffix + ".jwss";
    if (suffix.empty()) return cache_path(id.machine_type);
    return cache_dir() + "/warm-start-m" + m + suffix + ".jwss";
}

namespace {

bool load_impl(const Identity& want, const BootDigestFn* digest, std::vector<uint8_t>& out,
               std::string& why)
{
    const std::string path = cache_path(want);

    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) {
        why = "no cached state at " + path;
        return false;
    }
    if (size < kHeaderBytes) {
        why = "cached state at " + path + " is shorter than its own header";
        return false;
    }

    std::ifstream f(path, std::ios::binary);
    if (!f) {
        why = "cannot open " + path;
        return false;
    }

    uint8_t hdr[kHeaderBytes]{};
    f.read(reinterpret_cast<char*>(hdr), kHeaderBytes);
    if (!f) {
        why = "cannot read the header of " + path;
        return false;
    }

    if (std::memcmp(hdr + kOffMagic, kMagic, sizeof(kMagic)) != 0) {
        why = path + " is not a jnext warm-start file";
        return false;
    }

    const uint32_t ver    = get_u32(hdr + kOffFormatVer);
    const uint32_t mtype  = get_u32(hdr + kOffMachineType);
    const uint64_t plain  = get_u64(hdr + kOffPlainBytes);
    const uint64_t stored = get_u64(hdr + kOffStoredBytes);
    const uint32_t nruns  = get_u32(hdr + kOffRunCount);

    const uint32_t rec_ver = get_u32(hdr + kOffRecordingVer);
    const uint64_t sd_bytes = get_u64(hdr + kOffSdBytes);
    const int64_t  sd_mtime = static_cast<int64_t>(get_u64(hdr + kOffSdMtime));
    std::array<uint8_t, 32> sd_sha{};
    std::memcpy(sd_sha.data(), hdr + kOffSdSha256, sd_sha.size());
    const uint64_t sd2_bytes = get_u64(hdr + kOffSd2Bytes);
    const int64_t  sd2_mtime = static_cast<int64_t>(get_u64(hdr + kOffSd2Mtime));
    std::array<uint8_t, 32> sd2_jsha{};
    std::memcpy(sd2_jsha.data(), hdr + kOffSd2Journal, sd2_jsha.size());

    // Each mismatch names BOTH values: a stale cache that silently served the
    // wrong machine is the worst failure this mechanism can have, so when it
    // is refused the log has to say precisely which of the four keys moved.
    if (ver != want.format_version) {
        why = "state-format version " + std::to_string(ver) + " != " +
              std::to_string(want.format_version);
        return false;
    }
    if (rec_ver != want.recording_version) {
        why = "recorded by a different recording procedure (version " +
              std::to_string(rec_ver) + " != " + std::to_string(want.recording_version) + ")";
        return false;
    }
    if (mtype != want.machine_type) {
        why = "recorded for machine type " + std::to_string(mtype) + ", not " +
              std::to_string(static_cast<int>(want.machine_type));
        return false;
    }
    // A recording and the file name it was looked up under agree on what kind it is: a NEX
    // recording has no run block, a boot recording has one (its key is checked below).
    if ((nruns != 0) != want.boot) {
        why = want.boot ? path + " is not a boot recording (it has no read set)"
                        : path + " is a boot recording, not a warm-start one";
        return false;
    }
    if (sd_bytes != want.sd_image_bytes || sd_mtime != want.sd_image_mtime ||
        (!want.boot && sd_sha != want.sd_image_sha256)) {
        why = "recorded from a different SD image state (size " +
              std::to_string(sd_bytes) + ", mtime " + std::to_string(sd_mtime) +
              " != size " + std::to_string(want.sd_image_bytes) + ", mtime " +
              std::to_string(want.sd_image_mtime) + ")";
        if (want.has_sha256() || sd_sha != std::array<uint8_t, 32>{}) {
            why += " (sha256 " + sha256_to_hex(sd_sha) + " != " +
                   sha256_to_hex(want.sd_image_sha256) + ")";
        }
        return false;
    }
    if (sd2_bytes != want.sd2_image_bytes || sd2_mtime != want.sd2_image_mtime ||
        sd2_jsha != want.sd2_journal_sha256) {
        why = "recorded with a different second SD card (size " +
              std::to_string(sd2_bytes) + ", mtime " + std::to_string(sd2_mtime) +
              " != size " + std::to_string(want.sd2_image_bytes) + ", mtime " +
              std::to_string(want.sd2_image_mtime) + ")";
        if (sd2_jsha != want.sd2_journal_sha256) {
            why += " or its write journal (digest " + sha256_to_hex(sd2_jsha) + " != " +
                   sha256_to_hex(want.sd2_journal_sha256) + ")";
        }
        return false;
    }
    // The PLAIN length is the identity check — what this build's save_state
    // produces — and it is the one compared against `want`. The STORED length
    // below is a property of the file, never of the machine, so it is checked
    // against the file's own size and against nothing else. Keeping the two
    // comparisons apart is what stops a compressed length ever being mistaken
    // for the guard that keeps Ram::load_state inside its buffer.
    if (plain != want.plain_bytes) {
        why = "state stream is " + std::to_string(plain) + " bytes, this build writes " +
              std::to_string(want.plain_bytes);
        return false;
    }
    // The run count SIZES the run block, so it is bounded before it is used in any arithmetic.
    if (nruns > kMaxBootRuns) {
        why = path + " declares " + std::to_string(nruns) + " read-set runs, more than " +
              std::to_string(kMaxBootRuns);
        return false;
    }
    const uint64_t runs_bytes = static_cast<uint64_t>(nruns) * 8u;
    if (size < kHeaderBytes + runs_bytes || size - kHeaderBytes - runs_bytes != stored) {
        why = path + " is truncated or oversized (" + std::to_string(size) +
              " bytes on disk, header declares " +
              std::to_string(kHeaderBytes + runs_bytes) + " + " + std::to_string(stored) + ")";
        return false;
    }
    if (stored == 0) {
        why = path + " declares an empty compressed payload";
        return false;
    }
    // The stored length SIZES AN ALLOCATION, and unlike the plain length it is
    // not compared against anything this build computed — only against the
    // file's own size, so a 4 GB file in the cache directory would be a 4 GB
    // read. Bound it by what deflate can actually produce from `plain` bytes:
    // compressBound() is zlib's own worst case (the input plus a few parts per
    // thousand), so no legitimate stream can exceed it and the check needs no
    // invented margin. Placed AFTER the plain-length check, because that is
    // what makes `plain` trustworthy enough to derive a bound from.
    if (stored > static_cast<uint64_t>(compressBound(static_cast<uLong>(plain)))) {
        why = path + " declares a " + std::to_string(stored) +
              "-byte compressed payload, more than deflate can produce from " +
              std::to_string(plain) + " bytes";
        return false;
    }

    if (want.boot) {
        std::vector<uint8_t> raw(static_cast<size_t>(runs_bytes));
        f.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(raw.size()));
        if (!f) {
            why = "cannot read the read set of " + path;
            return false;
        }
        std::vector<Run> runs;
        for (uint32_t i = 0; i < nruns; ++i)
            runs.emplace_back(get_u32(raw.data() + 8u * i), get_u32(raw.data() + 8u * i + 4u));
        if (!valid_runs(runs, sd_bytes, why)) {
            why = path + ": " + why;
            return false;
        }
        std::array<uint8_t, 32> now{};
        if (!(*digest)(runs, now, why)) return false;
        if (now != sd_sha) {
            why = "the firmware's files or the card changed since the boot was recorded "
                  "(boot key " + sha256_to_hex(sd_sha) + " != " + sha256_to_hex(now) + ")";
            return false;
        }
    }

    std::vector<uint8_t> packed(static_cast<size_t>(stored));
    f.read(reinterpret_cast<char*>(packed.data()), static_cast<std::streamsize>(stored));
    if (!f) {
        why = "cannot read the state stream of " + path;
        return false;
    }

    if (!inflate_exact(packed.data(), packed.size(), plain, out, why)) return false;

    why.clear();
    return true;
}

PersistHook g_persist_hook = nullptr;
}  // namespace

bool valid_runs(const std::vector<Run>& runs, uint64_t card_bytes, std::string& why)
{
    if (runs.size() > kMaxBootRuns) {
        why = "more than " + std::to_string(kMaxBootRuns) + " read-set runs";
        return false;
    }
    uint64_t total = 0, next = 0;
    for (const Run& r : runs) {
        if (r.second == 0) { why = "a read-set run of zero sectors"; return false; }
        if (r.first < next) { why = "the read-set runs are not ascending and disjoint"; return false; }
        const uint64_t end = static_cast<uint64_t>(r.first) + r.second;
        if (end > card_bytes / 512u) { why = "a read-set run lies past the end of the card"; return false; }
        total += r.second;
        if (total > kMaxBootSectors) {
            why = "more than " + std::to_string(kMaxBootSectors) + " sectors in the read set";
            return false;
        }
        next = end;
    }
    return true;
}

bool boot_digest(const std::array<uint8_t, 32>& power_on, const std::vector<Run>& runs,
                 const SectorReader& read, std::array<uint8_t, 32>& out, std::string& why)
{
    std::vector<uint8_t> all(power_on.begin(), power_on.end());
    for (const Run& r : runs) {
        uint8_t w[8];
        put_u32(w, r.first);
        put_u32(w + 4, r.second);
        all.insert(all.end(), w, w + 8);
    }
    for (const Run& r : runs) {
        for (uint32_t i = 0; i < r.second; ++i) {
            const size_t at = all.size();
            all.resize(at + 512);
            if (!read(r.first + i, all.data() + at)) {
                why = "cannot read sector " + std::to_string(static_cast<uint64_t>(r.first) + i) +
                      " of the card";
                return false;
            }
        }
    }
    std::array<uint8_t, 32> d{};
    if (!parse_sha256_hex(sdcard::sha256_hex(all), d)) {
        why = "cannot hash the boot read set";
        return false;
    }
    out = d;
    return true;
}

bool load(const Identity& want, std::vector<uint8_t>& out, std::string& why)
{
    return load_impl(want, nullptr, out, why);
}

bool load_boot(const Identity& want, const BootDigestFn& digest, std::vector<uint8_t>& out,
               std::string& why)
{
    if (!want.boot || !digest) {
        why = "not a boot identity";
        return false;
    }
    return load_impl(want, &digest, out, why);
}

void set_persist_hook(PersistHook hook) { g_persist_hook = hook; }

namespace {

bool store_impl(const Identity& id, const std::vector<Run>& runs,
                const std::vector<uint8_t>& state, std::string& why)
{
    if (state.size() != id.plain_bytes) {
        why = "refusing to write a header that disagrees with its own payload";
        return false;
    }

    const std::string dir = cache_dir();
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (!std::filesystem::is_directory(dir)) {
        why = "cannot create " + dir;
        return false;
    }

    const std::vector<uint8_t> packed = deflate_buffer(state.data(), state.size());
    if (packed.empty()) {
        why = "the state stream did not compress";
        return false;
    }

    uint8_t hdr[kHeaderBytes]{};
    std::memcpy(hdr + kOffMagic, kMagic, sizeof(kMagic));
    put_u32(hdr + kOffFormatVer, id.format_version);
    put_u32(hdr + kOffMachineType, id.machine_type);
    put_u32(hdr + kOffRecordingVer, id.recording_version);
    put_u64(hdr + kOffPlainBytes, id.plain_bytes);
    put_u64(hdr + kOffSdBytes, id.sd_image_bytes);
    put_u64(hdr + kOffSdMtime, static_cast<uint64_t>(id.sd_image_mtime));
    std::memcpy(hdr + kOffSdSha256, id.sd_image_sha256.data(), id.sd_image_sha256.size());
    put_u64(hdr + kOffSd2Bytes, id.sd2_image_bytes);
    put_u64(hdr + kOffSd2Mtime, static_cast<uint64_t>(id.sd2_image_mtime));
    std::memcpy(hdr + kOffSd2Journal, id.sd2_journal_sha256.data(), id.sd2_journal_sha256.size());
    put_u64(hdr + kOffStoredBytes, static_cast<uint64_t>(packed.size()));
    put_u32(hdr + kOffRunCount, static_cast<uint32_t>(runs.size()));
    std::vector<uint8_t> run_block(runs.size() * 8u);
    for (size_t i = 0; i < runs.size(); ++i) {
        put_u32(run_block.data() + 8 * i, runs[i].first);
        put_u32(run_block.data() + 8 * i + 4, runs[i].second);
    }

    // Write to a sibling temporary and rename: a jnext killed mid-write must
    // not leave a half-recording that the length check would reject on every
    // later run without ever replacing it.
    //
    // The temp NAME is shared, deliberately, and so concurrent writers are not
    // serialised. Since GH #234 became the default this happens routinely —
    // the regression suite's first wave of `.nex` rows records four times at
    // once (measured) — and two writers finishing together can rename a
    // blended file into place. That file is REFUSED on the next load by the
    // chain above: the magic, the plain length against this build's own, the
    // size against stored_bytes, the compressBound ceiling, and finally
    // deflate's own adler32. The cost of a tear is one extra recording, never
    // a wrong machine. A per-process temp name would remove the tear and
    // replace it with litter, because a fixed path is SELF-HEALING (the next
    // writer truncates and reuses it) and a unique one is not; a lock file
    // would save ~3.4 s of CPU once per suite run and add a hang mode.
    const std::string final_path = cache_path(id);
    const std::string tmp_path   = final_path + ".tmp";
    {
        std::ofstream f(tmp_path, std::ios::binary | std::ios::trunc);
        if (!f) {
            why = "cannot open " + tmp_path + " for writing";
            return false;
        }
        f.write(reinterpret_cast<const char*>(hdr), kHeaderBytes);
        f.write(reinterpret_cast<const char*>(run_block.data()),
                static_cast<std::streamsize>(run_block.size()));
        f.write(reinterpret_cast<const char*>(packed.data()),
                static_cast<std::streamsize>(packed.size()));
        f.flush();
        if (!f) {
            why = "cannot write " + tmp_path;
            f.close();
            std::filesystem::remove(tmp_path, ec);
            return false;
        }
    }
    std::filesystem::rename(tmp_path, final_path, ec);
    if (ec) {
        why = "cannot rename " + tmp_path + " to " + final_path + ": " + ec.message();
        std::filesystem::remove(tmp_path, ec);
        return false;
    }

    if (g_persist_hook) g_persist_hook();
    why.clear();
    return true;
}

}  // namespace

bool store(const Identity& id, const std::vector<uint8_t>& state, std::string& why)
{
    if (id.boot) {
        why = "a boot identity is stored with store_boot()";
        return false;
    }
    return store_impl(id, {}, state, why);
}

bool store_boot(const Identity& id, const std::vector<Run>& runs,
                const std::vector<uint8_t>& state, std::string& why)
{
    if (!id.boot) {
        why = "not a boot identity";
        return false;
    }
    if (!valid_runs(runs, id.sd_image_bytes, why)) return false;
    return store_impl(id, runs, state, why);
}

}  // namespace warm_start
