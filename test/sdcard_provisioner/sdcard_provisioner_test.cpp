// SD-card provisioner tests (Task 27).
//
// Exercises the offline-testable pieces of the download/provision flow. The
// network fetch and the user confirmation are behind std::function seams, so
// NO test here ever touches the network.
//
//   PROV-PATH-01   default_sdcard_dir / (fixed + raw) image_path derive from
//                  $HOME; the default (used) image is the -fixed.img one.
//   PROV-PATH-02   $JNEXT_CONFIG_DIR overrides the state directory (matching
//                  AppConfig / DebuggerWindow); empty or unset falls back to
//                  $HOME/.jnext.
//   PROV-PATH-03   provision_sd_card RESOLVES through the override: with a
//                  fixed image at BOTH $HOME/.jnext and the override, it
//                  returns the override one and never falls back.
//   PROV-PATH-04   with $HOME unset (a native Windows session) the home directory
//                  is $USERPROFILE; $HOME wins when both are set; with neither
//                  the state directory is ./.jnext (GH #316).
//   PROV-PREC-01   Explicit --sdcard wins; download seam is never invoked.
//   PROV-PREC-02   Default-location FIXED image is used when present; no download.
//   PROV-PREC-03   --sdcard-download-force ignores an explicit path and an
//                  existing default image (routes to the download branch).
//   PROV-PREC-04   GH #358 — a 5 GiB SPARSE default FIXED image is found (Windows
//                  ::stat failed at 4 GiB and read it as absent, which offered
//                  a download over the user's image). Sparse: ~0 blocks on disk.
//   PROV-RESUME-01..12  GH #358 — resumable downloads through the REAL backend
//                  (libcurl; WinHTTP under wine) against a loopback server
//                  (range_server.h): a cut transfer keeps <dest>.part + record;
//                  the next call sends Range/If-Range and appends only a 206 for
//                  exactly that range; 200, 416, a wrong Content-Range, a changed
//                  ETag, a stale or foreign partial all start again from 0;
//                  cancel keeps; no validator keeps nothing; a 302 hop; the SD
//                  path and --sdcard-download-force.
//   PROV-RESUME-13..20  review round 1: a complete .part is finished with zero
//                  requests and kept when its rename fails; an oversize .part is
//                  discarded; a 206 with a wrong total is distrusted; a kept
//                  partial survives a failed resumed attempt; an empty 200 body;
//                  the SD prompt's continuation note; header-name case.
//   PROV-STALL-01..15  GH #358 point 2 - a dropped network, through the REAL backend
//                  (libcurl; WinHTTP under wine) against a loopback server that goes
//                  silent mid-transfer (range_server.h: stall_after, silent, stall_ms).
//                  Oracle: the tick / stall / cancel contract in sdcard_provisioner.h
//                  (owner, #358 comment of 2026-10-17: "make the hung connection more
//                  responsive than 1-2 minutes, or at least give some feedback to the
//                  user"). The ProgressFn keeps being called through a stall (01); a
//                  stall ends the attempt with its own message, keeps the partial, and
//                  the next call resumes it (02); Cancel works DURING a stall (03); a
//                  server that never answers is a stall too (04); a slow transfer that
//                  is alive is never cut (05); the pure rule and the production numbers
//                  (06, 08); the SD-card path says it (07). Review round 1: a transport
//                  failure (a server that closes the connection unanswered; a port nothing
//                  listens on) ends the attempt at once with the transport's own reason,
//                  never as a stall (09: pins the WinHTTP asynchronous REQUEST_ERROR path
//                  at its headers and connect stages, and WHICH reason each failure gives:
//                  the CURLcode libcurl documents for it, the WinHTTP code of the failing
//                  completion); a WinHTTP read never asks for more
//                  than DownloadTimings::read_bytes (10: wine reports at most 8 KiB
//                  available, so the row lowers the cap to make it bind).
//                  GH #415: Cancel works while the server has not answered yet (11; wine >= 11.7
//                  completes WinHttpReceiveResponse in its caller, so the call must not be made
//                  on the thread that ticks).
//                  GH #577: the rows time the backend's DECISION (its last ProgressFn call), never its return:
//                  settling the partial on disk and closing handles after it are host work no contract
//                  bounds (on a host whose file close can block for seconds under I/O load they took up to a
//                  minute). That nothing waited on the network is checked at the server: its hold had not run
//                  out (rs::Server::holds_run_out()). Tick gaps are net of the process's own stalls, measured
//                  by a sentinel thread (host_stalls.h). 12 pins the sentinel's arithmetic, 13 the server's
//                  hold counter and release(). The backends close the transfer BEFORE they settle the
//                  partial on disk, so the server sees the client's close within 1 s of the decision
//                  (01..04/08/11 above; 14 pins that observation, 15 that download_step only decides).
//                  The NextPi twin is PIT-43, the GUI side SDD-01..04
//                  (test/gui/sdcard_dialog_test.cpp).
//   PROV-CONF-01   No image + declined confirm → Declined; no download.
//   PROV-CONF-02   Confirm accepted + download seam fails → Failed; seam ran.
//   PROV-PROG-01   The ProvisionOptions.progress seam is forwarded into the
//                  download seam and invoked.
//   PROV-PROG-02   A progress fn returning false (cancel) → download aborts →
//                  Failed.
//   PROV-URL-01..03  $JNEXT_SDCARD_DISTRO_URL test seam (GH #108 Phase B):
//                  set+non-empty replaces kDistroUrl at the download seam;
//                  unset or empty falls back to the canonical URL.
//   PROV-FIXED-01  Skip-redownload: with a valid raw cspect-next-1gb.img
//                  (+ matching .sha256) present, provision produces
//                  jnext-sdcard.img WITHOUT a download; both files
//                  exist afterwards AND the raw is byte-identical (pristine).
//   PROV-COPY-FAIL-01  A CopyFn that fails → Failed AND the fixed image is
//                  removed (no truncated fixed left behind).
//   PROV-PATCH-FAIL-01 A raw that is not a valid FAT32 image → the copy
//                  succeeds but patch_image_fat32(fixed) fails → Failed AND
//                  the fixed image is removed.
//   SHA256-01      sha256_hex / sha256_file match known NIST digests.
//   PROV-SHA-MATCH-01    raw + correct .sha256 → skip-redownload taken
//                  (download seam NOT invoked), fixed produced.
//   PROV-SHA-MISMATCH-01 raw tampered so it no longer matches .sha256 → skip
//                  REJECTED, the download seam IS invoked (full cycle).
//   PROV-SHA-WRITE-01    after a successful (stubbed) download, the .sha256
//                  sidecar exists and matches the raw's actual hash.
//   PROV-PREFIX-01..02  GH #271 — the backends report a BARE reason and the
//                  user-visible error says "download failed" exactly once
//                  (the bug report pasted it twice). Drives the REAL
//                  default_http_download; no network (bad URL scheme).
//   PROV-SANDBOX-01..03  GH #271 — a download failure inside a Flatpak sandbox
//                  carries a note naming the sandbox as the likely cause;
//                  outside one it does not; and a NON-download failure never
//                  carries it even inside a sandbox. (GH #385 moved -02's expected
//                  text: the message now also names the address and what happens
//                  next; the invariant, nothing after those lines outside a sandbox,
//                  is still pinned by exact equality.)
//   PROV-REASON-01..05  GH #385 - a failure reads in plain words: the HTTP status
//                  classes (RFC 9110 section 15) (01), the nine wordings of
//                  net_reason (02), the platform backend's own codes sorted into
//                  them (03: libcurl-errors(3) / winhttp.h), the same words from
//                  libcurl and WinHTTP for an error status through the REAL backend
//                  (04: the twin-agreement row), and an unusable address (05).
//   PROV-MSG-01..06  GH #385 - the message provision_sd_card builds: what failed,
//                  why, "URL: <the address asked for>", what happens next, for each
//                  state of the partial (01-03), a download that is no zip (04),
//                  the shape itself (05) and the sandbox note coming last (06).
//   PROV-RETRY-01..20  GH #497 - a failed attempt (transport error, or a body that
//                  does not unzip) is retried up to 3 more times, waiting 2 s, 4 s, 8 s:
//                  success on the 2nd / 3rd attempt (02, 03), giving up after the limit
//                  with the error of the last attempt (04, 05, 11), a kept partial
//                  surviving into the next attempt (06), the cancel not retried (07),
//                  retries=0 (08), the first-wait env seam (09), the DEFAULT options
//                  retrying 3 times (10), the retry note on stderr (12); an HTTP 4xx answer is a
//                  permanent refusal and is not retried (13), except 429 (15) and 408 (16); 503 and 500 are (14, 19);
//                  400 and 499, the edges of 4xx, are not (18, 20); the 206 without a range is (17).
//   PROV-UNZIP-01  Extract a STORED entry from a crafted zip.
//   PROV-UNZIP-02  Extract a DEFLATED entry from a crafted zip.
//   PROV-UNZIP-03  Missing entry → false.
//   PROV-ZX81-01..09  GH #284 — double_known_zx81_rom doubles
//                  MACHINES/NEXT/zx81.rom only when it is the known 16 KB
//                  file (full SHA-256); a different 16 KB file, a 32 KB file,
//                  another size, a file elsewhere, or no file are left alone
//                  and nothing is created; a re-run changes nothing; the path
//                  matches case-insensitively; and patch_image_fat32 writes
//                  the doubled file to disk. The ROM itself cannot be shipped,
//                  so every row uses a 16 KB stand-in and passes its hash.
//   PROV-DIST-00..11  the offer of a newer distribution: one offer naming both versions
//                  and the loss, Keep / "do not ask again" / a later distribution asks
//                  again, Replace is atomic (a failed download or patch leaves the old
//                  card byte-identical, also for --sdcard-download-force), an explicit
//                  path is never offered, no UI means no offer, a raw of another
//                  distribution is not reused, --sdcard-upgrade ask|never|no|yes
//   PROV-SER-01..03  recipe 3: the volume serial (boot sector and backup) is the first 4
//                  bytes of the raw's SHA-256, deterministic, and --sdcard-download-force
//                  re-derives it
//   PROV-RECIPE-01..04  GH #284 — a derive records kFixedImageRecipe in the
//                  "<fixed>.recipe" sidecar (replacing a stale one); a failed
//                  derive leaves no sidecar; an EXISTING fixed image with no
//                  sidecar or an old one is used as-is and never rebuilt (it
//                  holds the user's files); the serial recipe is number 3.

#include "core/fat32_image.h"
#include "core/sdcard_provisioner.h"
#include "core/sdcard_backup.h"
#include "peripheral/sd_write_journal.h"
#include "core/sdcard_upgrade.h"
#include "range_server.h"
#include "host_stalls.h"

#include <zlib.h>
#ifndef _WIN32
#include <curl/curl.h>   // curl_easy_strerror: PROV-STALL-09 names the CURLcode each failure must report
#endif

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <memory>
#include <string>
#include <vector>

#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include "../row_id.h"
#include "../test_portable.h"

namespace {

int g_pass = 0, g_fail = 0, g_total = 0, g_skip = 0;

void check(const char* id, const char* desc, bool cond,
           const std::string& detail = {}) {
    report_row_id(id);
    ++g_total;
    if (cond) { ++g_pass; }
    else {
        ++g_fail;
        std::printf("  FAIL %s: %s", id, desc);
        if (!detail.empty()) std::printf(" [%s]", detail.c_str());
        std::printf("\n");
    }
}

std::string g_tmpdir;

// Row checks whose work ran on a thread (PROV-STALL-08): run once every other row is done.
std::vector<std::function<void()>> g_deferred;

std::string tp(const char* name) { return g_tmpdir + "/" + name; }

void write_file(const std::string& path, const std::vector<uint8_t>& data) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(data.data()),
            static_cast<std::streamsize>(data.size()));
}
std::vector<uint8_t> read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)),
                                std::istreambuf_iterator<char>());
}
bool file_exists(const std::string& path) {
    struct stat st{};
    return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

void put16(std::vector<uint8_t>& v, uint16_t x) { v.push_back(x & 0xFF); v.push_back(x >> 8); }
void put32(std::vector<uint8_t>& v, uint32_t x) {
    v.push_back(x & 0xFF); v.push_back((x >> 8) & 0xFF);
    v.push_back((x >> 16) & 0xFF); v.push_back((x >> 24) & 0xFF);
}

uint32_t crc_of(const std::vector<uint8_t>& d) {
    return static_cast<uint32_t>(crc32(0L, d.data(), static_cast<uInt>(d.size())));
}

// Build a minimal single-entry zip. method 0 = stored, 8 = deflate.
std::vector<uint8_t> make_zip(const std::string& name,
                              const std::vector<uint8_t>& data, int method) {
    std::vector<uint8_t> comp;
    if (method == 0) {
        comp = data;
    } else {
        comp.resize(data.size() + 128 + data.size() / 2);
        z_stream s{};
        deflateInit2(&s, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY);
        s.next_in = const_cast<Bytef*>(data.data());
        s.avail_in = static_cast<uInt>(data.size());
        s.next_out = comp.data();
        s.avail_out = static_cast<uInt>(comp.size());
        deflate(&s, Z_FINISH);
        comp.resize(comp.size() - s.avail_out);
        deflateEnd(&s);
    }
    const uint32_t crc = crc_of(data);
    std::vector<uint8_t> z;

    const uint32_t local_off = 0;
    // Local file header.
    put32(z, 0x04034b50);
    put16(z, 20); put16(z, 0); put16(z, static_cast<uint16_t>(method));
    put16(z, 0); put16(z, 0);                 // time/date
    put32(z, crc);
    put32(z, static_cast<uint32_t>(comp.size()));
    put32(z, static_cast<uint32_t>(data.size()));
    put16(z, static_cast<uint16_t>(name.size()));
    put16(z, 0);
    z.insert(z.end(), name.begin(), name.end());
    z.insert(z.end(), comp.begin(), comp.end());

    const uint32_t cd_off = static_cast<uint32_t>(z.size());
    // Central directory header.
    put32(z, 0x02014b50);
    put16(z, 20); put16(z, 20); put16(z, 0); put16(z, static_cast<uint16_t>(method));
    put16(z, 0); put16(z, 0);
    put32(z, crc);
    put32(z, static_cast<uint32_t>(comp.size()));
    put32(z, static_cast<uint32_t>(data.size()));
    put16(z, static_cast<uint16_t>(name.size()));
    put16(z, 0); put16(z, 0); put16(z, 0); put16(z, 0);
    put32(z, 0);
    put32(z, local_off);
    z.insert(z.end(), name.begin(), name.end());

    const uint32_t cd_size = static_cast<uint32_t>(z.size()) - cd_off;
    // EOCD.
    put32(z, 0x06054b50);
    put16(z, 0); put16(z, 0);
    put16(z, 1); put16(z, 1);
    put32(z, cd_size);
    put32(z, cd_off);
    put16(z, 0);
    return z;
}

void wr32(uint8_t* p, uint32_t v) { p[0]=v; p[1]=v>>8; p[2]=v>>16; p[3]=v>>24; }

Fat32Node fnode(const std::string& n, const std::string& content) {
    Fat32Node x; x.name = n; x.is_dir = false;
    x.data.assign(content.begin(), content.end());
    return x;
}

// Build a small-but-spec-valid FAT32 source image (MBR + one FAT32-LBA
// partition) at `path`, sparse on disk. ~600 MB partition so f_mkfs with
// 8 KB clusters clears the 65525-cluster FAT32 minimum — same geometry the
// real distribution image uses. Mirrors fat32_image_test's builder.
bool make_fat32_source(const std::string& path, uint32_t part_lba,
                       uint32_t total_sectors, std::string& err) {
    const uint64_t bytes = static_cast<uint64_t>(part_lba + total_sectors) * 512;
    {
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        if (!f) { err = "cannot create " + path; return false; }
        std::vector<uint8_t> mbr(512, 0);
        uint8_t* pe = mbr.data() + 0x1BE;
        pe[4] = 0x0C;                 // type FAT32 LBA
        wr32(pe + 8, part_lba);       // start LBA
        wr32(pe + 12, total_sectors); // sectors
        mbr[510] = 0x55; mbr[511] = 0xAA;
        f.write(reinterpret_cast<char*>(mbr.data()), 512);
        f.seekp(static_cast<std::streamoff>(bytes - 1)); char z = 0; f.write(&z, 1);
        if (!f.good()) { err = "write error on " + path; return false; }
    }
    Fat32Tree tree;
    tree.root.push_back(fnode("HELLO.TXT", "hi"));
    return fat32_format_and_populate(path, part_lba, total_sectors, tree, err);
}

// Write a sha256sum-style sidecar "<hex>  cspect-next-1gb.img\n" next to `raw`.
void write_sha256_sidecar(const std::string& raw, const std::string& hex) {
    std::ofstream f(raw + ".sha256", std::ios::trunc);
    f << hex << "  cspect-next-1gb.img\n";
}

// A raw image the rows below treat as "the default distribution's" (their downloads and trusted raws
// predate distributions): its .distro names kDistroUrl's, so a changed default needs no new row.
void write_default_raw_distro(const std::string& raw) {
    std::ofstream f(raw + sdcard::kDistroSuffix, std::ios::trunc);
    f << sdcard::distribution_of_url(sdcard::kDistroUrl) << "\n";
}

// Read the first whitespace-delimited token of a text file (the hex digest).
std::string read_first_token(const std::string& path) {
    std::ifstream f(path);
    std::string tok;
    f >> tok;
    return tok;
}

// GH #284. A 16 KB stand-in for the real zx81.rom, which cannot be shipped:
// the rows hand its hash to double_known_zx81_rom / patch_image_fat32 in
// place of kZx81Rom16kSha256. Not periodic, so a half copied wrongly shows.
std::vector<uint8_t> zx81_standin() {
    std::vector<uint8_t> v(16384);
    for (size_t i = 0; i < v.size(); ++i)
        v[i] = static_cast<uint8_t>((i * 2654435761u) >> 13);
    return v;
}
std::vector<uint8_t> twice(const std::vector<uint8_t>& v) {
    std::vector<uint8_t> t = v;
    t.insert(t.end(), v.begin(), v.end());
    return t;
}
Fat32Node bnode(const std::string& n, const std::vector<uint8_t>& data) {
    Fat32Node x; x.name = n; x.is_dir = false; x.data = data;
    return x;
}
Fat32Node dnode(const std::string& n, std::vector<Fat32Node> children) {
    Fat32Node x; x.name = n; x.is_dir = true; x.children = std::move(children);
    return x;
}
// <machines>/<next>/ holding 48.rom and, when `rom` is given, a zx81.rom
// named `rom_name` — the layout of the distribution image.
Fat32Tree zx81_tree(const std::vector<uint8_t>* rom,
                    const std::string& rom_name = "zx81.rom",
                    const std::string& machines = "MACHINES",
                    const std::string& next = "NEXT") {
    std::vector<Fat32Node> files;
    files.push_back(bnode("48.rom", std::vector<uint8_t>(16384, 0x48)));
    if (rom) files.push_back(bnode(rom_name, *rom));
    Fat32Tree t;
    t.root.push_back(dnode(machines, {dnode(next, std::move(files))}));
    return t;
}
// Exact-name child lookup (the rows control every name).
const Fat32Node* child(const std::vector<Fat32Node>& level, const std::string& n) {
    for (const auto& x : level) if (x.name == n) return &x;
    return nullptr;
}
const Fat32Node* at(const Fat32Tree& t, const std::string& a,
                    const std::string& b, const std::string& c) {
    const Fat32Node* x = child(t.root, a);
    x = x ? child(x->children, b) : nullptr;
    return x ? child(x->children, c) : nullptr;
}
std::string slurp_text(const std::string& path) {
    std::ifstream f(path);
    return std::string((std::istreambuf_iterator<char>(f)),
                       std::istreambuf_iterator<char>());
}


// GH #358 — resumable downloads, through the REAL backend (libcurl; WinHTTP under
// wine) against a loopback server on an ephemeral 127.0.0.1 port. Oracle: RFC 9110
// (Range, If-Range, 206/416, Content-Range) and the partial-file contract in
// sdcard_provisioner.h.
void test_resume_rows() {
    namespace fs = std::filesystem;
    jtp::set_env("no_proxy", "127.0.0.1,localhost");   // curl reads it; keeps a proxy out of loopback
    jtp::set_env("NO_PROXY", "127.0.0.1,localhost");
    const std::string body = rs::pattern(300000);
    const std::string body2 = rs::pattern(300000, 2);
    auto slurp = [](const std::string& p) {
        std::ifstream f(p, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    };
    auto dest_in = [&](const char* name) {
        const std::string d = g_tmpdir + "/resume-" + name;
        std::error_code ec;
        fs::remove_all(d, ec);
        fs::create_directories(d, ec);
        return d + "/dest.bin";
    };
    auto exists = [](const std::string& p) { std::error_code ec; return fs::exists(p, ec); };
    auto opts = [&](const char* etag = "\"v1\"") {
        rs::Opts o;
        o.body = body;
        o.etag = etag;
        return o;
    };
    const std::string kEtag = "\"v1\"";

    rs::Server srv;
    if (!srv.ok()) {
        check("PROV-RESUME-01", "loopback server fixture started", false, "cannot listen on 127.0.0.1");
        return;
    }
    const std::string url = srv.url();

    // 01 + 02: a transfer cut at 100000 keeps its partial; the next call continues it.
    {
        const std::string dest = dest_in("a");
        rs::Opts o = opts();
        o.drop_after = 100000;
        srv.set(o);
        std::string err;
        const bool ok = sdcard::default_http_download(url, dest, {}, err);
        sdcard::ResumeInfo ri;
        const bool have_rec = sdcard::read_resume_info(dest, ri);
        check("PROV-RESUME-01",
              "a transfer cut short fails naming the bytes (100000 of 300000), writes nothing to dest, and "
              "keeps <dest>.part (the first 100000 bytes) and a resume record (url, strong ETag, size)",
              !ok && err.find("100000 of 300000") != std::string::npos && !exists(dest) &&
                  slurp(sdcard::partial_path(dest)) == body.substr(0, 100000) && have_rec && ri.url == url &&
                  ri.validator_kind == "etag" && ri.validator == kEtag && ri.total == 300000,
              "ok=" + std::to_string(ok) + " err='" + err + "' rec=" + std::to_string(have_rec));

        srv.set(opts());
        srv.clear_requests();
        uint64_t first = UINT64_MAX, last_d = 0, last_t = 0;
        sdcard::ProgressFn pf = [&](uint64_t d, uint64_t t) {
            if (first == UINT64_MAX) first = d;
            last_d = d;
            last_t = t;
            return true;
        };
        err.clear();
        const bool ok2 = sdcard::default_http_download(url, dest, pf, err);
        const auto reqs = srv.requests();
        check("PROV-RESUME-02",
              "the next call asks for the rest (Range bytes=100000-, If-Range with the ETag), appends the 206, "
              "leaves exactly the body, removes the partial and the record, and reports progress from the "
              "resumed offset to (300000, 300000)",
              ok2 && reqs.size() == 1 && reqs[0].range == "bytes=100000-" && reqs[0].if_range == kEtag &&
                  slurp(dest) == body && !exists(sdcard::partial_path(dest)) &&
                  !sdcard::read_resume_info(dest, ri) && first != UINT64_MAX && first >= 100000 &&
                  last_d == 300000 && last_t == 300000,
              "ok=" + std::to_string(ok2) + " err='" + err + "' reqs=" + std::to_string(reqs.size()) +
                  " first=" + std::to_string(first) + " last=" + std::to_string(last_d) + "/" +
                  std::to_string(last_t));
    }

    // Leaves a 100000-byte partial of `body` (ETag "v1") at `dest`.
    auto make_partial = [&](const std::string& dest) {
        rs::Opts o = opts();
        o.drop_after = 100000;
        srv.set(o);
        std::string e;
        (void)sdcard::default_http_download(url, dest, {}, e);
    };

    // 03: the server ignores Range and sends 200.
    {
        const std::string dest = dest_in("b");
        make_partial(dest);
        rs::Opts o = opts();
        o.honour_range = false;
        srv.set(o);
        std::string err;
        const bool ok = sdcard::default_http_download(url, dest, {}, err);
        check("PROV-RESUME-03",
              "a server that ignores Range and answers 200 gives exactly the body (the partial is replaced, "
              "never prefixed to it)",
              ok && slurp(dest) == body, "ok=" + std::to_string(ok) + " err='" + err + "' size=" +
                  std::to_string(slurp(dest).size()));
    }

    // 04: the representation changed (new ETag): If-Range makes the server send the new whole file.
    {
        const std::string dest = dest_in("c");
        make_partial(dest);
        rs::Opts o = opts("\"v2\"");
        o.body = body2;
        srv.set(o);
        std::string err;
        const bool ok = sdcard::default_http_download(url, dest, {}, err);
        check("PROV-RESUME-04", "a changed representation (ETag v2) replaces the partial: dest is exactly the new body",
              ok && slurp(dest) == body2, "ok=" + std::to_string(ok) + " err='" + err + "'");
    }

    // 05: 416 to the range: one plain retry.
    {
        const std::string dest = dest_in("d");
        make_partial(dest);
        rs::Opts o = opts();
        o.answer_416 = true;
        srv.set(o);
        srv.clear_requests();
        std::string err;
        const bool ok = sdcard::default_http_download(url, dest, {}, err);
        const auto reqs = srv.requests();
        check("PROV-RESUME-05",
              "a 416 to the range makes exactly one more request, without Range, and gives the whole body",
              ok && reqs.size() == 2 && !reqs[0].range.empty() && reqs[1].range.empty() && slurp(dest) == body,
              "ok=" + std::to_string(ok) + " err='" + err + "' reqs=" + std::to_string(reqs.size()));
    }

    // 06: a 206 for the wrong range is never appended.
    {
        const std::string dest = dest_in("e");
        make_partial(dest);
        rs::Opts o = opts();
        o.bad_range_start = true;
        srv.set(o);
        srv.clear_requests();
        std::string err;
        const bool ok = sdcard::default_http_download(url, dest, {}, err);
        const auto reqs = srv.requests();
        check("PROV-RESUME-06",
              "a 206 whose Content-Range starts at 0 instead of 100000 is distrusted: one retry without "
              "Range, and dest is exactly the body (never prefix + body)",
              ok && reqs.size() == 2 && reqs[1].range.empty() && slurp(dest) == body,
              "ok=" + std::to_string(ok) + " err='" + err + "' reqs=" + std::to_string(reqs.size()) + " size=" +
                  std::to_string(slurp(dest).size()));
    }

    // 07: cancel keeps the partial, and it is continued.
    {
        const std::string dest = dest_in("f");
        rs::Opts o = opts();
        o.chunk_delay_ms = 25;   // a slow link, so the cancel lands mid-transfer
        srv.set(o);
        std::string err;
        sdcard::ProgressFn cancel_at = [](uint64_t d, uint64_t) { return d < 50000; };
        const bool ok = sdcard::default_http_download(url, dest, cancel_at, err);
        const std::string part = slurp(sdcard::partial_path(dest));
        sdcard::ResumeInfo ri;
        const bool kept = !ok && err == "cancelled by user" && !exists(dest) && part.size() >= 50000 &&
                          part.size() < 300000 && part == body.substr(0, part.size()) &&
                          sdcard::read_resume_info(dest, ri);
        srv.set(opts());
        srv.clear_requests();
        std::string err2;
        const bool ok2 = sdcard::default_http_download(url, dest, {}, err2);
        const auto reqs = srv.requests();
        check("PROV-RESUME-07",
              "a cancelled download keeps its partial and record, and the next call resumes it (Range sent) "
              "to exactly the body",
              kept && ok2 && reqs.size() == 1 && !reqs[0].range.empty() && slurp(dest) == body,
              "kept=" + std::to_string(kept) + " err='" + err + "' part=" + std::to_string(part.size()) +
                  " ok2=" + std::to_string(ok2) + " err2='" + err2 + "'");
    }

    // 08: partials that must not be trusted: no record; a record for another URL.
    {
        const std::string dest = dest_in("g");
        write_file(sdcard::partial_path(dest), std::vector<uint8_t>(1000, 'X'));
        srv.set(opts());
        srv.clear_requests();
        std::string err;
        const bool ok = sdcard::default_http_download(url, dest, {}, err);
        const auto r1 = srv.requests();
        const bool a_ok = ok && r1.size() == 1 && r1[0].range.empty() && slurp(dest) == body;

        const std::string dest2 = dest_in("h");
        write_file(sdcard::partial_path(dest2), std::vector<uint8_t>(1000, 'X'));
        sdcard::ResumeInfo other;
        other.url = "http://127.0.0.1:1/other";
        other.validator_kind = "etag";
        other.validator = kEtag;
        other.total = 300000;
        sdcard::write_resume_info(dest2, other);
        srv.clear_requests();
        const bool ok2 = sdcard::default_http_download(url, dest2, {}, err);
        const auto r2 = srv.requests();
        const bool b_ok = ok2 && r2.size() == 1 && r2[0].range.empty() && slurp(dest2) == body;
        check("PROV-RESUME-08",
              "a partial with no record, and one whose record names another URL, are never resumed: no Range "
              "is sent and dest is exactly the body (no stale byte survives)",
              a_ok && b_ok, "no_record=" + std::to_string(a_ok) + " other_url=" + std::to_string(b_ok));
    }

    // 09: the Range reaches the redirect target.
    {
        const std::string dest = dest_in("i");
        rs::Opts o = opts();
        o.redirect_first = true;
        o.drop_after = 100000;
        srv.set(o);
        std::string e;
        (void)sdcard::default_http_download(url, dest, {}, e);
        o.drop_after = rs::kNoDrop;
        srv.set(o);
        srv.clear_requests();
        std::string err;
        const bool ok = sdcard::default_http_download(url, dest, {}, err);
        const auto reqs = srv.requests();
        const bool hop = reqs.size() == 2 && reqs[1].path == "/real" && reqs[1].range == "bytes=100000-" &&
                         reqs[1].if_range == kEtag;
        check("PROV-RESUME-09",
              "a resumed request that is redirected (302) sends Range and If-Range to the target too, and "
              "the result is exactly the body",
              ok && hop && slurp(dest) == body,
              "ok=" + std::to_string(ok) + " err='" + err + "' reqs=" + std::to_string(reqs.size()) +
                  (reqs.size() > 1 ? " second='" + reqs[1].path + "' range='" + reqs[1].range + "'" : ""));
    }

    // 10: Last-Modified only; a weak ETag is not a validator.
    {
        const std::string lm = "Wed, 21 Oct 2015 07:28:00 GMT";
        const std::string dest = dest_in("j");
        rs::Opts o = opts("");
        o.last_modified = lm;
        o.drop_after = 100000;
        srv.set(o);
        std::string e;
        (void)sdcard::default_http_download(url, dest, {}, e);
        o.drop_after = rs::kNoDrop;
        srv.set(o);
        srv.clear_requests();
        const bool ok = sdcard::default_http_download(url, dest, {}, e);
        const auto r1 = srv.requests();
        const bool date_ok = ok && r1.size() == 1 && r1[0].if_range == lm && slurp(dest) == body;

        const std::string dest2 = dest_in("k");
        rs::Opts w = opts("W/\"weak\"");
        w.last_modified = lm;
        w.drop_after = 100000;
        srv.set(w);
        (void)sdcard::default_http_download(url, dest2, {}, e);
        sdcard::ResumeInfo ri;
        const bool kind_date = sdcard::read_resume_info(dest2, ri) && ri.validator_kind == "date" && ri.validator == lm;
        w.drop_after = rs::kNoDrop;
        srv.set(w);
        srv.clear_requests();
        const bool ok2 = sdcard::default_http_download(url, dest2, {}, e);
        const auto r2 = srv.requests();
        check("PROV-RESUME-10",
              "If-Range carries the Last-Modified date verbatim when there is no ETag, and a weak ETag is "
              "never used: the date is",
              date_ok && kind_date && ok2 && r2.size() == 1 && r2[0].if_range == lm && slurp(dest2) == body,
              "date_ok=" + std::to_string(date_ok) + " kind_date=" + std::to_string(kind_date));
    }

    // 11: no validator: nothing is left behind (the old contract).
    {
        const std::string dest = dest_in("l");
        rs::Opts o = opts("");
        o.drop_after = 100000;
        srv.set(o);
        std::string err;
        const bool ok = sdcard::default_http_download(url, dest, {}, err);
        check("PROV-RESUME-11",
              "a transfer cut short from a server with no ETag and no Last-Modified fails and leaves neither "
              "dest, the partial nor a record",
              !ok && !exists(dest) && !exists(sdcard::partial_path(dest)) &&
                  !exists(sdcard::partial_path(dest) + ".resume"),
              "ok=" + std::to_string(ok) + " err='" + err + "'");
    }

    // 12: the SD-card download is resumable through provision_sd_card, and
    // --sdcard-download-force starts over.
    {
        const std::string sddir = sdcard::default_sdcard_dir();
        for (const std::string& f : {sdcard::default_sdcard_image_path(), sdcard::default_sdcard_raw_image_path(),
                                     sdcard::default_sdcard_raw_image_path() + ".sha256"})
            std::remove(f.c_str());
        std::vector<uint8_t> payload;
        for (int i = 0; i < 20000; ++i) payload.push_back(static_cast<uint8_t>(i * 7));
        const std::vector<uint8_t> zip = make_zip("cspect-next-1gb.img", payload, 0);
        rs::Opts o;
        o.body.assign(reinterpret_cast<const char*>(zip.data()), zip.size());
        o.etag = "\"zip1\"";
        o.drop_after = 8000;
        srv.set(o);
        jtp::set_env("JNEXT_SDCARD_DISTRO_URL", srv.url("/sn.zip").c_str());
        sdcard::ProvisionOptions po;
        po.auto_confirm = true;
        po.retries = 0;   // GH #497: this row pins ONE attempt per start; the retries have their own rows
        const auto r1 = sdcard::provision_sd_card(po);
        const std::string part = sddir + "/sn-emulator.zip.part";
        const bool first_ok = r1.status == sdcard::ProvisionStatus::Failed &&
                              r1.error.find("continues it") != std::string::npos && exists(part);

        o.drop_after = rs::kNoDrop;
        srv.set(o);
        srv.clear_requests();
        (void)sdcard::provision_sd_card(po);   // Failed at the patch step (the payload is not FAT32)
        const auto q2 = srv.requests();
        const bool second_ok = q2.size() == 1 && q2[0].range == "bytes=8000-" &&
                               exists(sdcard::default_sdcard_raw_image_path()) &&
                               read_file(sdcard::default_sdcard_raw_image_path()) == payload && !exists(part);

        // force: a partial is discarded, so no Range
        for (const std::string& f : {sdcard::default_sdcard_image_path(), sdcard::default_sdcard_raw_image_path(),
                                     sdcard::default_sdcard_raw_image_path() + ".sha256"})
            std::remove(f.c_str());
        o.drop_after = 8000;
        srv.set(o);
        sdcard::ProvisionOptions pf = po;
        pf.force_download = true;
        (void)sdcard::provision_sd_card(po);   // leaves the partial
        const bool partial_there = exists(part);
        o.drop_after = rs::kNoDrop;
        srv.set(o);
        srv.clear_requests();
        (void)sdcard::provision_sd_card(pf);
        const auto q3 = srv.requests();
        const bool third_ok = partial_there && q3.size() == 1 && q3[0].range.empty();
        jtp::unset_env("JNEXT_SDCARD_DISTRO_URL");
        for (const std::string& f : {sdcard::default_sdcard_image_path(), sdcard::default_sdcard_raw_image_path(),
                                     sdcard::default_sdcard_raw_image_path() + ".sha256"})
            std::remove(f.c_str());
        check("PROV-RESUME-12",
              "the SD-card download continues a stopped transfer on the next start (error says so, "
              "sn-emulator.zip.part kept, Range sent, the image extracted) and --sdcard-download-force "
              "starts over (no Range)",
              first_ok && second_ok && third_ok,
              "first=" + std::to_string(first_ok) + " (" + r1.error.substr(0, 80) + ") second=" +
                  std::to_string(second_ok) + " third=" + std::to_string(third_ok));
    }

    // ---- Review round 1 (GH #358): a complete partial is finished, never refetched --------

    // 13: a complete .part + its record becomes dest with no request at all.
    {
        const std::string dest = dest_in("m");
        write_file(sdcard::partial_path(dest), std::vector<uint8_t>(body.begin(), body.end()));
        sdcard::ResumeInfo ri;
        ri.url = url; ri.validator_kind = "etag"; ri.validator = kEtag; ri.total = 300000;
        sdcard::write_resume_info(dest, ri);
        srv.set(opts());
        srv.clear_requests();
        std::string err;
        const bool ok = sdcard::default_http_download(url, dest, {}, err);
        check("PROV-RESUME-13",
              "a complete <dest>.part with its record (only the final rename was missing) is turned into dest "
              "with ZERO requests; the partial and the record are gone",
              ok && srv.requests().empty() && slurp(dest) == body && !exists(sdcard::partial_path(dest)) &&
                  !exists(sdcard::resume_record_path(dest)),
              "ok=" + std::to_string(ok) + " err='" + err + "' reqs=" + std::to_string(srv.requests().size()));
    }

    // 14: the rename fails (dest is a non-empty directory): the whole download is kept and used next time.
    {
        const std::string dest = dest_in("n");
        std::error_code ec;
        fs::create_directories(dest + "/obstacle", ec);
        srv.set(opts());
        std::string err;
        const bool ok1 = sdcard::default_http_download(url, dest, {}, err);
        const bool kept = !ok1 && err.find("cannot move") != std::string::npos &&
                          slurp(sdcard::partial_path(dest)) == body && exists(sdcard::resume_record_path(dest));
        fs::remove_all(dest, ec);
        srv.clear_requests();
        std::string err2;
        const bool ok2 = sdcard::default_http_download(url, dest, {}, err2);
        check("PROV-RESUME-14",
              "a download whose final rename failed keeps the COMPLETE partial and its record, and the next "
              "call finishes it with zero requests (never refetches)",
              kept && ok2 && srv.requests().empty() && slurp(dest) == body,
              "kept=" + std::to_string(kept) + " err='" + err + "' ok2=" + std::to_string(ok2) + " err2='" +
                  err2 + "' reqs=" + std::to_string(srv.requests().size()));
    }

    // 15: a .part larger than its record says is foreign or damaged: discarded, plain GET.
    {
        const std::string dest = dest_in("o");
        const std::string big = body + "Z";
        write_file(sdcard::partial_path(dest), std::vector<uint8_t>(big.begin(), big.end()));
        sdcard::ResumeInfo ri;
        ri.url = url; ri.validator_kind = "etag"; ri.validator = kEtag; ri.total = 300000;
        sdcard::write_resume_info(dest, ri);
        srv.set(opts());
        srv.clear_requests();
        std::string err;
        const bool ok = sdcard::default_http_download(url, dest, {}, err);
        const auto reqs = srv.requests();
        check("PROV-RESUME-15",
              "a .part larger than the size its record names is discarded: the next request has no Range and "
              "dest is exactly the body",
              ok && reqs.size() == 1 && reqs[0].range.empty() && slurp(dest) == body &&
                  !exists(sdcard::partial_path(dest)),
              "ok=" + std::to_string(ok) + " err='" + err + "'");
    }

    // 16: a 206 for a different total than the record's is distrusted.
    {
        const std::string dest = dest_in("p");
        make_partial(dest);
        rs::Opts o = opts();
        o.bad_range_total = true;
        srv.set(o);
        srv.clear_requests();
        std::string err;
        const bool ok = sdcard::default_http_download(url, dest, {}, err);
        const auto reqs = srv.requests();
        check("PROV-RESUME-16",
              "a 206 whose Content-Range total differs from the record's is distrusted: one retry without "
              "Range, and dest is exactly the body",
              ok && reqs.size() == 2 && reqs[1].range.empty() && slurp(dest) == body,
              "ok=" + std::to_string(ok) + " err='" + err + "' reqs=" + std::to_string(reqs.size()));
    }

    // 17: a kept partial survives a FAILED resumed attempt (5xx, dead server), then resumes.
    {
        const std::string dest = dest_in("q");
        make_partial(dest);
        const std::string head = body.substr(0, 100000);
        rs::Opts o = opts();
        o.fail_ranged_status = 503;
        srv.set(o);
        std::string e1;
        const bool ok1 = sdcard::default_http_download(url, dest, {}, e1);
        sdcard::ResumeInfo ri;
        const bool kept1 = !ok1 && slurp(sdcard::partial_path(dest)) == head && sdcard::read_resume_info(dest, ri) &&
                           ri.total == 300000;
        o.fail_ranged_status = 0;
        o.close_immediately = true;
        srv.set(o);
        std::string e2;
        const bool ok2 = sdcard::default_http_download(url, dest, {}, e2);
        const bool kept2 = !ok2 && slurp(sdcard::partial_path(dest)) == head && sdcard::read_resume_info(dest, ri) &&
                           ri.total == 300000;
        srv.set(opts());
        srv.clear_requests();
        std::string e3;
        const bool ok3 = sdcard::default_http_download(url, dest, {}, e3);
        const auto reqs = srv.requests();
        check("PROV-RESUME-17",
              "a failed resumed attempt (HTTP 503; then a server that answers nothing) leaves the partial and "
              "its record untouched, and a later healthy call resumes it (Range bytes=100000-) to the body",
              kept1 && kept2 && ok3 && reqs.size() == 1 && reqs[0].range == "bytes=100000-" && slurp(dest) == body,
              "503: ok=" + std::to_string(ok1) + " kept=" + std::to_string(kept1) + " '" + e1 + "'; dead: ok=" +
                  std::to_string(ok2) + " kept=" + std::to_string(kept2) + " '" + e2 + "'; healthy ok=" +
                  std::to_string(ok3) + " '" + e3 + "'");
    }

    // 18: an empty 200 body is a success with an empty file.
    {
        const std::string dest = dest_in("r");
        rs::Opts o;
        o.body = "";
        srv.set(o);
        std::string err;
        const bool ok = sdcard::default_http_download(url, dest, {}, err);
        std::error_code ec;
        check("PROV-RESUME-18",
              "an empty 200 body (Content-Length: 0) succeeds and leaves an empty dest and no partial",
              ok && exists(dest) && fs::file_size(dest, ec) == 0 && !exists(sdcard::partial_path(dest)),
              "ok=" + std::to_string(ok) + " err='" + err + "'");
    }

    // 19: the SD prompt names a resumable partial, and only a resumable one.
    {
        const std::string sddir = sdcard::default_sdcard_dir();
        const std::string zip = sddir + "/sn-emulator.zip";
        for (const std::string& f : {sdcard::default_sdcard_image_path(), sdcard::default_sdcard_raw_image_path(),
                                     sdcard::default_sdcard_raw_image_path() + ".sha256"})
            std::remove(f.c_str());
        const std::string zurl = srv.url("/sn.zip");
        jtp::set_env("JNEXT_SDCARD_DISTRO_URL", zurl.c_str());
        auto asked = [&](uint64_t part_bytes) {
            sdcard::discard_partial(zip);
            if (part_bytes) {
                write_file(sdcard::partial_path(zip), std::vector<uint8_t>(part_bytes, 'z'));
                sdcard::ResumeInfo ri;
                ri.url = zurl; ri.validator_kind = "etag"; ri.validator = "\"zip1\""; ri.total = 20000;
                sdcard::write_resume_info(zip, ri);
            }
            std::string msg;
            sdcard::ProvisionOptions po;
            po.confirm = [&](const std::string& m) { msg = m; return false; };
            (void)sdcard::provision_sd_card(po);
            sdcard::discard_partial(zip);
            return msg;
        };
        const std::string with = asked(8000), none = asked(0), complete = asked(20000);
        const char* note = "continuing a download that stopped at";
        check("PROV-RESUME-19",
              "the SD-card question says it is continuing a download that stopped when (and only when) a "
              "resumable partial exists: not with none, not with a complete one",
              with.find(note) != std::string::npos && none.find(note) == std::string::npos &&
                  complete.find(note) == std::string::npos && !none.empty() && !complete.empty(),
              "with='" + with.substr(0, 90) + "' none=" + std::to_string(none.size()) + " complete=" +
                  std::to_string(complete.size()));
        jtp::unset_env("JNEXT_SDCARD_DISTRO_URL");
    }

    // 20: header names are matched without regard to case (HTTP/2 sends them lowercase).
    {
        sdcard::HttpResponseInfo r;
        sdcard::parse_response_line("HTTP/2 206", r);
        const bool st = r.status == 206;
        sdcard::parse_response_line("content-range: bytes 5-9/10", r);
        sdcard::parse_response_line("etag: \"x\"", r);
        sdcard::parse_response_line("last-modified: Wed, 21 Oct 2015 07:28:00 GMT", r);
        sdcard::parse_response_line("content-length: 10", r);
        const bool lower = r.content_range == "bytes 5-9/10" && r.etag == "\"x\"" &&
                           r.last_modified == "Wed, 21 Oct 2015 07:28:00 GMT" && r.has_content_length &&
                           r.content_length == 10;
        sdcard::HttpResponseInfo m;
        sdcard::parse_response_line("HTTP/1.1 200 OK", m);
        sdcard::parse_response_line("CONTENT-RANGE: bytes 1-2/3", m);
        sdcard::parse_response_line("ETag: \"y\"", m);
        sdcard::parse_response_line("Last-Modified: d", m);
        sdcard::parse_response_line("Content-Length: 3", m);
        const bool mixed = m.content_range == "bytes 1-2/3" && m.etag == "\"y\"" && m.last_modified == "d" &&
                           m.content_length == 3;
        sdcard::HttpResponseInfo x;
        sdcard::parse_response_line("HTTP/1.1 200 OK", x);
        sdcard::parse_response_line("content-rangex: bytes 1-2/3", x);
        sdcard::parse_response_line("etagx: \"y\"", x);
        const bool exact = x.content_range.empty() && x.etag.empty();
        check("PROV-RESUME-20",
              "response header names are matched case-insensitively (lowercase as HTTP/2 sends them, upper, "
              "mixed) and exactly (a longer name does not match)",
              st && lower && mixed && exact,
              "status=" + std::to_string(st) + " lower=" + std::to_string(lower) + " mixed=" +
                  std::to_string(mixed) + " exact=" + std::to_string(exact));
    }

    // 21: a failed SD download that left a COMPLETE partial says it is kept.
    {
        const std::string sddir = sdcard::default_sdcard_dir();
        for (const std::string& f : {sdcard::default_sdcard_image_path(), sdcard::default_sdcard_raw_image_path(),
                                     sdcard::default_sdcard_raw_image_path() + ".sha256"})
            std::remove(f.c_str());
        jtp::set_env("JNEXT_SDCARD_DISTRO_URL", "http://127.0.0.1:1/sn.zip");
        sdcard::ProvisionOptions po;
        po.auto_confirm = true;
        po.download = [](const std::string& u, const std::string& dest, const sdcard::ProgressFn&, std::string& e) {
            write_file(sdcard::partial_path(dest), std::vector<uint8_t>(5000, 'z'));
            sdcard::ResumeInfo ri;
            ri.url = u; ri.validator_kind = "etag"; ri.validator = "\"zip1\""; ri.total = 5000;
            sdcard::write_resume_info(dest, ri);
            e = "cannot move the partial: Permission denied";
            return false;
        };
        const auto r = sdcard::provision_sd_card(po);
        sdcard::discard_partial(sddir + "/sn-emulator.zip");
        jtp::unset_env("JNEXT_SDCARD_DISTRO_URL");
        check("PROV-RESUME-21",
              "a failed SD-card download that left a COMPLETE partial says the complete download is kept "
              "and the next start uses it",
              r.status == sdcard::ProvisionStatus::Failed &&
                  r.error.find("the complete download is kept and the next start uses it") != std::string::npos,
              "status=" + std::to_string(static_cast<int>(r.status)) + " error='" + r.error.substr(0, 160) + "'");
    }
}

// GH #358 point 2 - a dropped network. The contract (tick / stall / cancel, in
// sdcard_provisioner.h) through the REAL backend: libcurl, WinHTTP under wine. A
// stalled connection is one that stays open and carries nothing, which is what a
// receiver sees until TCP gives up after a pulled cable. Every row that waits
// builds its OWN rs::Server: its destructor lets go of a connection the client
// abandoned (WinHTTP under wine only closes it when the server does).
using Clk = std::chrono::steady_clock;

// What a ProgressFn saw: when (seconds since this was made) and the two numbers.
struct Seen {
    struct Call { double at; uint64_t d, t; };
    std::vector<Call> calls;
    Clk::time_point t0 = Clk::now();
    double now() const { return std::chrono::duration<double>(Clk::now() - t0).count(); }
    sdcard::ProgressFn fn() {
        return [this](uint64_t d, uint64_t t) { calls.push_back({now(), d, t}); return true; };
    }
    int count_at(uint64_t d, uint64_t t) const {
        int n = 0;
        for (const Call& c : calls) n += (c.d == d && c.t == t);
        return n;
    }
    // When the backend DECIDED to stop: its last ProgressFn call. A stall is decided in the step that reports
    // and then tests the clock, a cancel in the step whose call returned false. What comes after (settling the
    // partial on disk, closing handles) is host work no contract bounds; -1 when there was no call.
    double decided_at() const { return calls.empty() ? -1.0 : calls.back().at; }
    // The longest silence between consecutive calls from the first call at (d, t) to the last one (the
    // decision), net of the host's own stalls over each gap (host_stalls.h; `stalls` was made with this t0).
    // 1e9 when no call was made at (d, t).
    double max_net_gap_from(uint64_t d, uint64_t t, const hs::HostStalls& stalls) const {
        double prev = -1, gap = 0;
        for (const Call& c : calls) {
            if (prev < 0 && !(c.d == d && c.t == t)) continue;
            if (prev >= 0) gap = std::max(gap, stalls.net_gap(prev, c.at));
            prev = c.at;
        }
        return prev < 0 ? 1e9 : gap;
    }
};

// Seconds from the backend's decision (its last ProgressFn call) to the loopback server seeing the CLIENT close the
// held connection, net of the process's own stalls (the server thread's observation is delayed by them too); -1 when
// the server never saw the client close within 10 s. The backend closes the transfer BEFORE it settles the partial on
// disk, so this is what a host that blocks in the file work cannot stretch. Under WinHTTP (wine) an abandoned request
// keeps its socket until the server closes it, so there the close is not observable: 0 (the hold-not-run-out check at
// each row still stands).
static double close_after_decision(const rs::Server& srv, const Seen& seen, const hs::HostStalls& stalls) {
#ifdef _WIN32
    (void)srv; (void)seen; (void)stalls;
    return 0.0;
#else
    Clk::time_point at;
    if (!srv.wait_client_close(at, 10000)) return -1.0;
    const double closed = std::chrono::duration<double>(at - seen.t0).count();
    return std::max(0.0, stalls.net_gap(seen.decided_at(), closed));
#endif
}

void test_stall_rows() {
    namespace fs = std::filesystem;
    jtp::set_env("no_proxy", "127.0.0.1,localhost");
    jtp::set_env("NO_PROXY", "127.0.0.1,localhost");
    const std::string body = rs::pattern(300000);
    auto slurp = [](const std::string& p) {
        std::ifstream f(p, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    };
    auto dest_in = [&](const char* name) {
        const std::string d = g_tmpdir + "/stall-" + name;
        std::error_code ec;
        fs::remove_all(d, ec);
        fs::create_directories(d, ec);
        return d + "/dest.bin";
    };
    auto exists = [](const std::string& p) { std::error_code ec; return fs::exists(p, ec); };
    auto num = [](double v) { char b[32]; std::snprintf(b, sizeof b, "%.2f", v); return std::string(b); };
    // 100000 of 300000 bytes, then silence for `stall_ms`: 60 s, so a row that waits for the server (a hold that
    // runs out, srv.holds_run_out()) is told apart from one that does not, whatever the host does in between.
    auto stalling = [&](int stall_ms = 60000) {
        rs::Opts o;
        o.body = body;
        o.etag = "\"v1\"";
        o.stall_after = 100000;
        o.stall_ms = stall_ms;
        return o;
    };
    const sdcard::DownloadTimings fast{200, 2000};   // tick 200 ms, stall after 2 s
    const std::string kEtag = "\"v1\"";

    // PROV-STALL-08 (see its row below): launched first so its 30 s of waiting overlaps the rest of the suite.
    {
        const rs::Opts o8 = stalling(120000);
        const std::string dest8 = dest_in("h");
        auto fut = std::make_shared<std::future<std::pair<bool, std::string>>>(std::async(
            std::launch::async, [o8, dest8, slurp, num]() -> std::pair<bool, std::string> {
                rs::Server srv;
                if (!srv.ok()) return {false, "NOSRV:cannot listen on 127.0.0.1"};
                srv.set(o8);
                Seen seen;
                hs::HostStalls stalls(seen.t0);
                std::string err;
                const bool ok = sdcard::default_http_download(srv.url(), dest8, seen.fn(), err);
                const double secs = seen.decided_at();
                const int run_out = srv.holds_run_out();
                const double closed = close_after_decision(srv, seen, stalls);
                const double gap = seen.max_net_gap_from(100000, 300000, stalls);
                sdcard::ResumeInfo ri;
                const bool cond = !ok && secs >= 29.5 && secs <= 34.0 && closed >= 0 && closed <= 1.0 &&
                                  err.rfind("stalled: no data received for 30 s", 0) == 0 &&
                                  seen.count_at(100000, 300000) >= 100 && gap <= 1.2 && run_out == 0 &&
                                  slurp(sdcard::partial_path(dest8)).size() == 100000 &&
                                  sdcard::read_resume_info(dest8, ri);
                return {cond, "ok=" + std::to_string(ok) + " decided_at=" + num(secs) + "s err='" + err +
                                  "' calls_at_stall=" + std::to_string(seen.count_at(100000, 300000)) +
                                  " max_net_gap=" + num(gap) + "s host_stalls=" +
                                  num(hs::stall_overlap(stalls.spans(), 0, 1e9)) + "s holds_run_out=" +
                                  std::to_string(run_out) + " close_after_decision=" + num(closed) + "s part=" +
                                  std::to_string(slurp(sdcard::partial_path(dest8)).size())};
            }));
        g_deferred.push_back([fut] {
            const auto r = fut->get();
            if (!r.first && r.second.rfind("NOSRV:", 0) == 0) {
                check("PROV-STALL-08", "loopback server fixture started", false, r.second.substr(6));
                return;
            }
            check("PROV-STALL-08",
                  "default_http_download (the production numbers) gives up on a silent connection at 30 s, not "
                  "120: it decides (its last ProgressFn call) at 29.5-34 s and returns 'stalled: no data received "
                  "for 30 s', called the ProgressFn at least 100 times at (100000, 300000) with no gap over 1200 ms "
                  "net of the process's own stalls (sentinel thread; the 30 s row allows more than the 2 s rows' 800 ms), the server's 120 s hold had not run out when "
                  "it returned (it did not wait for the network), the server saw the client close the "
                  "connection within 1.0 s of the decision (net of the process's stalls; not observable under "
                  "WinHTTP), and kept the 100000-byte .part and its record",
                  r.first, r.second);
        });
    }

    // 01: the ProgressFn is called through the stall, every tick.
    {
        rs::Server srv;
        if (!srv.ok()) {
            check("PROV-STALL-01", "loopback server fixture started", false, "cannot listen on 127.0.0.1");
        } else {
            srv.set(stalling());
            Seen seen;
            hs::HostStalls stalls(seen.t0);
            std::string err;
            const bool ok = sdcard::http_download(srv.url(), dest_in("a"), seen.fn(), err, fast);
            const int run_out = srv.holds_run_out();
            const int n = seen.count_at(100000, 300000);
            const double gap = seen.max_net_gap_from(100000, 300000, stalls);
            check("PROV-STALL-01",
                  "a transfer that goes silent after 100000 of 300000 bytes keeps calling the ProgressFn: at least "
                  "6 calls at (100000, 300000) and no gap over 800 ms between consecutive calls from the first of "
                  "them to the decision, net of the process's own stalls (tick 200 ms; a window stays alive "
                  "through a dropped network), and the server's 60 s hold had not run out at the return",
                  !ok && n >= 6 && gap <= 0.8 && run_out == 0,
                  "ok=" + std::to_string(ok) + " calls_at_stall=" + std::to_string(n) + " max_net_gap=" + num(gap) +
                      "s host_stalls=" + num(hs::stall_overlap(stalls.spans(), 0, 1e9)) + "s holds_run_out=" +
                      std::to_string(run_out) + " err='" + err + "'");
        }
    }

    // 02: the stall ends the attempt with its own message, keeps the partial, and the next call resumes it.
    {
        rs::Server srv;
        if (!srv.ok()) {
            check("PROV-STALL-02", "loopback server fixture started", false, "cannot listen on 127.0.0.1");
        } else {
            const std::string dest = dest_in("b");
            const std::string url = srv.url();
            srv.set(stalling());
            std::string err;
            Seen seen;
            hs::HostStalls stalls(seen.t0);
            const bool ok = sdcard::http_download(url, dest, seen.fn(), err, fast);
            const double secs = seen.decided_at();
            const int run_out = srv.holds_run_out();
            const double closed = close_after_decision(srv, seen, stalls);
            sdcard::ResumeInfo ri;
            const bool rec = sdcard::read_resume_info(dest, ri);
            const bool stopped = !ok && secs >= 1.9 && secs <= 5.0 && run_out == 0 && closed >= 0 && closed <= 1.0 &&
                                 err.rfind("stalled: no data received for 2 s", 0) == 0 &&
                                 err.find("(after 100000 of 300000 bytes)") != std::string::npos && !exists(dest) &&
                                 slurp(sdcard::partial_path(dest)) == body.substr(0, 100000) && rec && ri.url == url &&
                                 ri.validator_kind == "etag" && ri.validator == kEtag && ri.total == 300000;

            // The network is back (the same server, healthy): the next call asks for the rest.
            rs::Opts healthy;
            healthy.body = body;
            healthy.etag = kEtag;
            srv.set(healthy);
            srv.clear_requests();
            srv.release();   // the dead connection is gone (WinHTTP under wine keeps its socket until the server closes it)
            std::string err2;
            const Clk::time_point t2_0 = Clk::now();
            const bool ok2 = sdcard::default_http_download(url, dest, {}, err2);
            const double t2 = std::chrono::duration<double>(Clk::now() - t2_0).count();
            const auto reqs = srv.requests();
            const bool resumed = ok2 && reqs.size() == 1 && reqs[0].range == "bytes=100000-" &&
                                 reqs[0].if_range == kEtag && slurp(dest) == body &&
                                 !exists(sdcard::partial_path(dest)) && !exists(sdcard::resume_record_path(dest));
            check("PROV-STALL-02",
                  "no byte for the stall timeout ends the attempt, decided (its last ProgressFn call) at 1.9-5.0 s, "
                  "with 'stalled: no data received for 2 s (after 100000 of 300000 bytes)', the server's 60 s "
                  "hold not run out at the return and the close seen within 1.0 s of the decision (not observable under "
                  "WinHTTP), dest absent, the .part exactly the 100000 bytes that "
                  "arrived and its record kept; the next call sends Range bytes=100000- with If-Range and ends "
                  "with exactly the body and no partial",
                  stopped && resumed,
                  "stopped=" + std::to_string(stopped) + " ok=" + std::to_string(ok) + " decided_at=" + num(secs) +
                      "s holds_run_out=" + std::to_string(run_out) + " close_after_decision=" + num(closed) + "s t2=" + num(t2) + "s err='" +
                      err + "' part=" + std::to_string(slurp(sdcard::partial_path(dest)).size()) +
                      " resumed=" + std::to_string(resumed) + " ok2=" + std::to_string(ok2) + " err2='" + err2 +
                      "' reqs=" + std::to_string(reqs.size()));
        }
    }

    // 03: Cancel works DURING a stall, within a tick, and keeps the partial.
    {
        rs::Server srv;
        if (!srv.ok()) {
            check("PROV-STALL-03", "loopback server fixture started", false, "cannot listen on 127.0.0.1");
        } else {
            const std::string dest = dest_in("c");
            srv.set(stalling());
            Seen seen;
            hs::HostStalls stalls(seen.t0);
            double seen_at = -1, cancelled_at = -1;
            size_t calls_at_false = 0;
            sdcard::ProgressFn pf = [&](uint64_t d, uint64_t t) {
                const double at = seen.now();
                seen.calls.push_back({at, d, t});
                if (cancelled_at >= 0) return false;   // once said, always said: a backend that goes on shows it
                if (d != 100000) return true;
                if (seen_at < 0) { seen_at = at; return true; }
                if (at - seen_at >= 0.5) { cancelled_at = at; calls_at_false = seen.calls.size(); return false; }   // 100000, unchanged for 0.5 s
                return true;
            };
            std::string err;
            const bool ok = sdcard::http_download(srv.url(), dest, pf, err, {200, 5000});
            const int run_out = srv.holds_run_out();
            const double closed = close_after_decision(srv, seen, stalls);
            const bool last = calls_at_false > 0 && calls_at_false == seen.calls.size();
            sdcard::ResumeInfo ri;
            check("PROV-STALL-03",
                  "a ProgressFn that says false once 100000 has stood still for 0.5 s ends the stalled transfer "
                  "(the stall timeout is 5 s) with 'cancelled by user': that false is the LAST call it got (the "
                  "backend stopped on it) and the server's 60 s hold had not run out at the return (it did not "
                  "wait for the network), and the server saw the client close the connection within 1.0 s of that call (net "
                  "of the process's own stalls; not observable under WinHTTP); the .part exactly the 100000 bytes "
                  "that arrived and its record kept",
                  !ok && cancelled_at >= 0 && last && run_out == 0 && closed >= 0 && closed <= 1.0 &&
                      err == "cancelled by user" && !exists(dest) &&
                      slurp(sdcard::partial_path(dest)) == body.substr(0, 100000) &&
                      sdcard::read_resume_info(dest, ri) && ri.total == 300000,
                  "ok=" + std::to_string(ok) + " cancelled_at=" + num(cancelled_at) + " calls=" +
                      std::to_string(seen.calls.size()) + " calls_at_false=" + std::to_string(calls_at_false) +
                      " holds_run_out=" + std::to_string(run_out) + " close_after_decision=" + num(closed) +
                      "s err='" + err + "' part=" +
                      std::to_string(slurp(sdcard::partial_path(dest)).size()));
        }
    }

    // 04: a server that never answers is a stall too, with nothing begun and nothing left behind.
    {
        rs::Server srv;
        if (!srv.ok()) {
            check("PROV-STALL-04", "loopback server fixture started", false, "cannot listen on 127.0.0.1");
        } else {
            const std::string dest = dest_in("d");
            rs::Opts o;
            o.body = body;
            o.etag = kEtag;
            o.silent = true;
            o.stall_ms = 60000;
            srv.set(o);
            Seen seen;
            hs::HostStalls stalls(seen.t0);
            std::string err;
            const bool ok = sdcard::http_download(srv.url(), dest, seen.fn(), err, fast);
            const double secs = seen.decided_at();
            const int run_out = srv.holds_run_out();
            const double closed = close_after_decision(srv, seen, stalls);
            check("PROV-STALL-04",
                  "a server that reads the request and never answers ends the attempt, decided (its last "
                  "ProgressFn call) at 1.9-5.0 s, with exactly 'stalled: no data received for 2 s' (nothing "
                  "begun, so no 'after'), the server's 60 s hold not run out at the return and its close seen within "
                  "1.0 s of the decision (not observable under WinHTTP), leaves no dest, .part "
                  "or record, and the ProgressFn was called at least 6 times, always (0, 0)",
                  !ok && secs >= 1.9 && secs <= 5.0 && run_out == 0 && closed >= 0 && closed <= 1.0 &&
                      err == "stalled: no data received for 2 s" && !exists(dest) &&
                      !exists(sdcard::partial_path(dest)) && !exists(sdcard::resume_record_path(dest)) &&
                      seen.calls.size() >= 6 && seen.count_at(0, 0) == static_cast<int>(seen.calls.size()),
                  "ok=" + std::to_string(ok) + " decided_at=" + num(secs) + "s holds_run_out=" +
                      std::to_string(run_out) + " close_after_decision=" + num(closed) + "s err='" + err +
                      "' calls=" + std::to_string(seen.calls.size()) + " at_0_0=" + std::to_string(seen.count_at(0, 0)));
        }
    }

    // 05: a slow transfer that is ALIVE is never cut: the timeout counts from the last byte.
    {
        rs::Server srv;
        if (!srv.ok()) {
            check("PROV-STALL-05", "loopback server fixture started", false, "cannot listen on 127.0.0.1");
        } else {
            const std::string dest = dest_in("e");
            const std::string slow = rs::pattern(100000, 5);
            rs::Opts o;
            o.body = slow;
            o.etag = kEtag;
            o.chunk_delay_ms = 400;   // 16 KiB every 400 ms: 7 chunks, about 2.8 s
            srv.set(o);
            std::string err;
            const Clk::time_point t0 = Clk::now();
            const bool ok = sdcard::http_download(srv.url(), dest, {}, err, fast);
            const double secs = std::chrono::duration<double>(Clk::now() - t0).count();
            check("PROV-STALL-05",
                  "a transfer that takes longer than the stall timeout (2.8 s against 2 s) but never goes 2 s "
                  "without a byte completes with exactly the body: the timeout counts from the last byte",
                  ok && secs > 2.0 && slurp(dest) == slow,
                  "ok=" + std::to_string(ok) + " t=" + num(secs) + "s err='" + err + "'");
        }
    }

    // 06: the pure rule: StallWatch, the texts and the production numbers. No network.
    {
        using C = sdcard::StallWatch::Clock;
        const C::time_point T0 = C::time_point{} + std::chrono::seconds(1000);
        auto at = [&](int ms) { return T0 + std::chrono::milliseconds(ms); };
        sdcard::StallWatch w(T0);
        const bool watch = w.idle_ms(0, T0) == 0 && w.idle_ms(0, at(1999)) == 1999 && w.idle_ms(7, at(2000)) == 0 &&
                           w.idle_ms(7, at(4500)) == 2500 && w.idle_ms(3, at(4600)) == 0;   // a drop resets too
        const bool reason = sdcard::stall_reason(30000) == "stalled: no data received for 30 s" &&
                            sdcard::stall_reason(2000) == "stalled: no data received for 2 s";
        auto has = [](const std::string& s, const char* sub) { return s.find(sub) != std::string::npos; };
        const std::string n5 = sdcard::stall_note(5000), n12 = sdcard::stall_note(12999);
        const bool note = sdcard::stall_note(4999).empty() && sdcard::stall_note(0).empty() &&
                          has(n5, "Stalled: no data received for 5 s") && has(n5, "gives up after 30 s") &&
                          has(n12, "Stalled: no data received for 12 s") && has(n12, "gives up after 30 s");
        const sdcard::DownloadTimings def;
        const bool nums = def.tick_ms == 200 && def.stall_timeout_ms == 30000 && def.read_bytes == 65536 &&
                          sdcard::kStallNoticeMs == 5000;
        check("PROV-STALL-06",
              "StallWatch counts from the last CHANGE of the byte count (a drop resets it too); the stall reason "
              "reads 'stalled: no data received for N s'; the GUI note is empty under 5 s and from 5 s says how "
              "long and that jnext gives up after 30 s; the production numbers are tick 200 ms, stall 30 s, "
              "read 64 KiB, notice 5 s",
              watch && reason && note && nums,
              "watch=" + std::to_string(watch) + " reason=" + std::to_string(reason) + " note=" + std::to_string(note) +
                  " nums=" + std::to_string(nums));
    }

    // 07: the SD-card path: the same stall, named in the error that provision_sd_card builds.
    {
        rs::Server srv;
        if (!srv.ok()) {
            check("PROV-STALL-07", "loopback server fixture started", false, "cannot listen on 127.0.0.1");
        } else {
            const std::string sddir = sdcard::default_sdcard_dir();
            auto clean = [&] {
                for (const std::string& f : {sdcard::default_sdcard_image_path(), sdcard::default_sdcard_raw_image_path(),
                                             sdcard::default_sdcard_raw_image_path() + ".sha256"})
                    std::remove(f.c_str());
                sdcard::discard_partial(sddir + "/sn-emulator.zip");
            };
            clean();
            std::vector<uint8_t> payload;
            for (int i = 0; i < 20000; ++i) payload.push_back(static_cast<uint8_t>(i * 7));
            const std::vector<uint8_t> zip = make_zip("cspect-next-1gb.img", payload, 0);
            rs::Opts o;
            o.body.assign(reinterpret_cast<const char*>(zip.data()), zip.size());
            o.etag = "\"zip1\"";
            o.stall_after = 8000;
            o.stall_ms = 60000;
            srv.set(o);
            jtp::set_env("JNEXT_SDCARD_DISTRO_URL", srv.url("/sn.zip").c_str());
            sdcard::ProvisionOptions po;
            Seen seen;   // provision_sd_card hands po.progress to the download unchanged: its last call is the decision
            po.progress = seen.fn();
            po.auto_confirm = true;
            po.retries = 0;   // GH #497: this row pins ONE attempt; the retries have their own rows
            po.download = [&](const std::string& u, const std::string& dest, const sdcard::ProgressFn& p, std::string& e) {
                return sdcard::http_download(u, dest, p, e, fast);
            };
            const auto r = sdcard::provision_sd_card(po);
            const double secs = seen.decided_at();
            const int run_out = srv.holds_run_out();
            const std::string part = sddir + "/sn-emulator.zip.part";
            const std::string kept = slurp(part);
            jtp::unset_env("JNEXT_SDCARD_DISTRO_URL");
            clean();
            check("PROV-STALL-07",
                  "an SD-card download that stalls decides (its last ProgressFn call) within 5 s and fails saying "
                  "'download failed: stalled: no data received for 2 s' and that the part fetched so far is kept "
                  "and the next start continues it, the server's 60 s hold not run out at the return; "
                  "sn-emulator.zip.part holds the 8000 bytes that arrived",
                  r.status == sdcard::ProvisionStatus::Failed && secs > 0 && secs <= 5.0 && run_out == 0 &&
                      r.error.find("download failed: stalled: no data received for 2 s") != std::string::npos &&
                      r.error.find("the part fetched so far is kept and the next start continues it") !=
                          std::string::npos &&
                      kept.size() == 8000,
                  "status=" + std::to_string(static_cast<int>(r.status)) + " decided_at=" + num(secs) +
                      "s holds_run_out=" + std::to_string(run_out) + " part=" +
                      std::to_string(kept.size()) + " error='" + r.error.substr(0, 200) + "'");
        }
    }

    // 08: the production numbers, end to end: default_http_download gives up at 30 s, not 120.
    // The row waits 30 s of real time, so it runs on a thread started at the top of this function and
    // overlaps every other row; its check() is made from g_deferred at the end of main(), before the Total line.
    // (GH #503: it was 30 of the suite's 57 s on the dev host, and a wait does not shrink on a slow runner.)

    // 09: a transport failure is not a stall: it ends the attempt at once with the transport's own reason, and the
    // RIGHT one, since that is what the user reads when the network or the server is down. Two ways to fail, one
    // per stage of the asynchronous WinHTTP sequence that reports it as a REQUEST_ERROR completion: (a) a server
    // that accepts, reads the request and closes without answering (the headers wait), (b) nothing listening at all
    // (the connect). The stall rows above only see "nothing arrives". The oracles are the transports' documented
    // codes, not this code's output. libcurl (libcurl-errors(3)): CURLE_GOT_NOTHING, the server returned nothing, for
    // (a) and CURLE_COULDNT_CONNECT for (b), each compared as the plain wording of GH #385 followed by "(curl error
    // N: " libcurl's own text for the code ")". WinHTTP (winhttp.h): ERROR_WINHTTP_CANNOT_CONNECT, 12029, for (b), in
    // the same plain wording followed by "(WinHTTP error 12029)". What WinHTTP calls (a) is the OS's own business
    // (wine says 12152, ERROR_WINHTTP_INVALID_SERVER_RESPONSE), so there any ERROR_WINHTTP_* code passes, with the
    // wording of the kind it belongs to (it closed the connection without answering, or the connection was lost);
    // the small number of WINHTTP_ASYNC_RESULT::dwResult, the id of the API that failed, does not.
    {
        rs::Server srv;
        if (!srv.ok()) {
            check("PROV-STALL-09", "loopback server fixture started", false, "cannot listen on 127.0.0.1");
        } else {
            rs::Opts o;
            o.body = body;
            o.etag = kEtag;
            o.close_immediately = true;   // accept, read the request, close: no answer
            srv.set(o);
            std::string gone_url;
            {
                rs::Server gone;   // its port is free again once it is destroyed: connection refused
                gone_url = gone.url();
            }
            auto fails_at_once = [&](const std::string& url, const char* name, bool refused, std::string& detail) {
                const std::string dest = dest_in(name);
                std::string err;
                const Clk::time_point t0 = Clk::now();
                const bool ok = sdcard::http_download(url, dest, {}, err, {200, 5000});
                const double secs = std::chrono::duration<double>(Clk::now() - t0).count();
#ifdef _WIN32
                // transport_reason(dwError) = "<plain wording> (WinHTTP error <dwError>)": the failing completion's
                // own code, in the wording of its kind
                const std::string tag = " (WinHTTP error ";
                const size_t code_at = err.find(tag);
                const long code = code_at == std::string::npos ? 0 : std::atol(err.c_str() + code_at + tag.size());
                const std::string suffix = " (WinHTTP error " + std::to_string(code) + ")";
                const bool own_reason =
                    refused ? err == "could not connect to the server (WinHTTP error 12029)"
                            : (code > 12000 && code < 12200 &&
                               (err == "the server closed the connection without answering" + suffix ||
                                err == "the connection to the server was lost" + suffix));
#else
                const CURLcode want = refused ? CURLE_COULDNT_CONNECT : CURLE_GOT_NOTHING;
                const bool own_reason =
                    err == std::string(refused ? "could not connect to the server"
                                               : "the server closed the connection without answering") +
                               " (curl error " + std::to_string(static_cast<int>(want)) + ": " +
                               curl_easy_strerror(want) + ")";
#endif
                detail += std::string(name) + ": ok=" + std::to_string(ok) + " t=" + num(secs) + "s err='" + err + "' ";
                return !ok && secs < 2.0 && own_reason && err.rfind("stalled:", 0) != 0 && !exists(dest) &&
                       !exists(sdcard::partial_path(dest)) && !exists(sdcard::resume_record_path(dest));
            };
            std::string detail;
            const bool closed = fails_at_once(srv.url(), "closed", false, detail);
            const bool refused = fails_at_once(gone_url, "refused", true, detail);
            check("PROV-STALL-09",
                  "a server that closes the connection without answering, and a port nothing listens on, each end "
                  "the attempt in under 2 s (the stall timeout is 5 s) with the transport's own reason, never "
                  "'stalled:', and leave no dest, .part or record; the reason is libcurl's code and text for "
                  "CURLE_GOT_NOTHING (the close) and CURLE_COULDNT_CONNECT (the refused port), each in the plain "
                  "wording of GH #385 ('the server closed the connection without answering', 'could not connect to "
                  "the server') followed by '(curl error N: <libcurl's text>)'; on WinHTTP an ERROR_WINHTTP_* code "
                  "(12001-12199) in the wording of its kind for the close and exactly 'could not connect to the "
                  "server (WinHTTP error 12029)' for the refused port",
                  closed && refused, detail);
        }
    }

    // 10: WinHTTP never reads more than DownloadTimings::read_bytes in one go. Wine reports at most 8192 bytes
    // available, so with the production 64 KiB the clamp of a read to the buffer never binds; lowered to 1000 it
    // binds on nearly every read. libcurl sizes its own reads and ignores the knob: there the row is a plain
    // byte-exact download.
    {
        rs::Server srv;
        if (!srv.ok()) {
            check("PROV-STALL-10", "loopback server fixture started", false, "cannot listen on 127.0.0.1");
        } else {
            const std::string dest = dest_in("j");
            rs::Opts o;
            o.body = body;
            o.etag = kEtag;
            srv.set(o);
            Seen seen;
            std::string err;
            sdcard::DownloadTimings t;
            t.read_bytes = 1000;
            const bool ok = sdcard::http_download(srv.url(), dest, seen.fn(), err, t);
            // One ProgressFn step between two different byte counts = one read.
            uint64_t prev = 0, biggest = 0, steps = 0;
            for (const Seen::Call& c : seen.calls) {
                if (c.d == prev) continue;
                biggest = std::max(biggest, c.d > prev ? c.d - prev : prev - c.d);
                prev = c.d;
                ++steps;
            }
#ifdef _WIN32
            const bool capped = biggest == 1000;   // never more, and the 8 KiB wine offers was cut to it
#else
            const bool capped = true;
#endif
            check("PROV-STALL-10",
                  "a download with DownloadTimings::read_bytes lowered to 1000 ends with exactly the body; on WinHTTP "
                  "no single read (ProgressFn step) is larger than 1000 and the largest is exactly 1000 (wine offers "
                  "up to 8192 at a time, so the clamp to the buffer binds); libcurl ignores the knob",
                  ok && slurp(dest) == body && capped,
                  "ok=" + std::to_string(ok) + " err='" + err + "' biggest_step=" + std::to_string(biggest) +
                      " steps=" + std::to_string(steps) + " exact=" + std::to_string(slurp(dest) == body));
        }
    }

    // 11: Cancel works while the server has not answered yet (GH #415). Wine >= 11.7 reads the headers inside
    // WinHttpReceiveResponse, in its caller: a backend that makes that call on the thread that drives the
    // ProgressFn is frozen for the whole header wait (here the server's 8 s hold), with no tick and no cancel.
    {
        rs::Server srv;
        if (!srv.ok()) {
            check("PROV-STALL-11", "loopback server fixture started", false, "cannot listen on 127.0.0.1");
        } else {
            const std::string dest = dest_in("k");
            rs::Opts o;
            o.body = body;
            o.etag = kEtag;
            o.silent = true;
            o.stall_ms = 60000;
            srv.set(o);
            Seen seen;
            hs::HostStalls stalls(seen.t0);
            double seen_at = -1, cancelled_at = -1;
            size_t calls_at_false = 0;
            sdcard::ProgressFn pf = [&](uint64_t d, uint64_t t) {
                const double at = seen.now();
                seen.calls.push_back({at, d, t});
                if (cancelled_at >= 0) return false;   // once said, always said: a backend that goes on shows it
                if (d != 0 || t != 0) return true;
                if (seen_at < 0) { seen_at = at; return true; }
                if (at - seen_at >= 0.5) { cancelled_at = at; calls_at_false = seen.calls.size(); return false; }   // (0, 0) for 0.5 s
                return true;
            };
            std::string err;
            const bool ok = sdcard::http_download(srv.url(), dest, pf, err, {200, 5000});
            const double secs = seen.decided_at();
            const int run_out = srv.holds_run_out();
            const double closed = close_after_decision(srv, seen, stalls);
            const bool last = calls_at_false > 0 && calls_at_false == seen.calls.size();
            check("PROV-STALL-11",
                  "a ProgressFn that says false once (0, 0) has stood for 0.5 s ends an attempt whose server has "
                  "not answered (the stall timeout is 5 s, the server holds 60 s) with 'cancelled by user': that "
                  "false is the LAST call it got, made before 5.0 s, and the server's hold had not run out at "
                  "the return (the backend did not wait for the server) and the server saw the client close the connection "
                  "within 1.0 s of that call (net of the process's own stalls; not observable under WinHTTP); no "
                  "dest, .part or record is left",
                  !ok && cancelled_at >= 0 && last && secs < 5.0 && run_out == 0 && closed >= 0 && closed <= 1.0 &&
                      err == "cancelled by user" &&
                      !exists(dest) && !exists(sdcard::partial_path(dest)) &&
                      !exists(sdcard::resume_record_path(dest)),
                  "ok=" + std::to_string(ok) + " decided_at=" + num(secs) + "s cancelled_at=" + num(cancelled_at) +
                      " calls_at_false=" + std::to_string(calls_at_false) + " holds_run_out=" +
                      std::to_string(run_out) + " close_after_decision=" + num(closed) + "s err='" + err + "' calls=" +
                      std::to_string(seen.calls.size()));
        }
    }

    // 12: the sentinel's arithmetic against a known answer, no threads (host_stalls.h). Oracle: interval
    // arithmetic on the spans given.
    {
        auto close_to = [](double a, double b) { return std::abs(a - b) < 1e-9; };
        using hs::Span;
        const std::vector<Span> none;
        const bool inside = close_to(hs::stall_overlap({{1.0, 2.0}}, 0.0, 5.0), 1.0);                   // a span inside the gap
        const bool left   = close_to(hs::stall_overlap({{0.5, 1.5}}, 1.0, 5.0), 0.5);                   // cut at the gap's start
        const bool right  = close_to(hs::stall_overlap({{4.5, 6.0}}, 1.0, 5.0), 0.5);                   // cut at the gap's end
        const bool two    = close_to(hs::stall_overlap({{1.0, 1.5}, {3.0, 4.0}}, 0.0, 5.0), 1.5);       // two spans sum
        const bool touch  = close_to(hs::stall_overlap({{0.0, 1.0}, {5.0, 6.0}}, 1.0, 5.0), 0.0);       // endpoints only
        const bool empty  = close_to(hs::stall_overlap(none, 0.0, 5.0), 0.0);
        std::vector<Span> rec;
        const bool late15 = !hs::note_wake(rec, 1.0, 1.015) && rec.empty();                         // 15 ms late: not a stall
        const bool late25 = hs::note_wake(rec, 2.0, 2.025) && rec.size() == 1 && close_to(rec[0].from, 2.0) &&
                            close_to(rec[0].to, 2.025);                                                  // 25 ms late: recorded
        const bool net = close_to(hs::stall_overlap({{1.0, 2.0}}, 0.5, 2.5) , 1.0) &&
                         close_to((2.5 - 0.5) - hs::stall_overlap({{1.0, 2.0}}, 0.5, 2.5), 1.0);        // net = gap - overlap
        check("PROV-STALL-12",
              "the host-stall sentinel's arithmetic: the overlap of recorded spans with a gap is the sum of the "
              "parts inside it (a span inside, cut at either end, two summed, touching endpoints and none give "
              "1.0, 0.5, 0.5, 1.5, 0 and 0), a wake 15 ms late is not recorded and one 25 ms late is, and a "
              "gap's net length is its length minus that overlap",
              inside && left && right && two && touch && empty && late15 && late25 && net,
              "inside=" + std::to_string(inside) + " left=" + std::to_string(left) + " right=" + std::to_string(right) +
                  " two=" + std::to_string(two) + " touch=" + std::to_string(touch) + " empty=" +
                  std::to_string(empty) + " late15=" + std::to_string(late15) + " late25=" + std::to_string(late25) +
                  " net=" + std::to_string(net));
    }

    // 13: the loopback server's two verbs against a known answer: holds_run_out() counts a hold that ended
    // because its time ran out, release() ends a hold without counting it.
    {
        rs::Server a, b;
        if (!a.ok() || !b.ok()) {
            check("PROV-STALL-13", "loopback server fixture started", false, "cannot listen on 127.0.0.1");
        } else {
            // (a) the server holds 500 ms against a client that would wait 5 s: the hold runs out, the
            // server closes, the client fails with a transport error, not a stall
            rs::Opts oa;
            oa.body = body;
            oa.silent = true;
            oa.stall_ms = 500;
            a.set(oa);
            std::string err_a;
            const bool ok_a = sdcard::http_download(a.url(), dest_in("m"), {}, err_a, {200, 5000});
            const int run_out_a = a.holds_run_out();
            // (b) the server holds 60 s; the client's ProgressFn releases it from its 3rd call on (every call
            // from then on, so a connection accepted late is released too): the attempt ends in a transport
            // error well before the 5 s stall timeout and no hold ran out
            rs::Opts ob = oa;
            ob.stall_ms = 60000;
            b.set(ob);
            std::string err_b;
            int calls_b = 0;
            sdcard::ProgressFn pf = [&](uint64_t, uint64_t) {
                if (++calls_b >= 3) b.release();
                return true;
            };
            Seen seen_b;
            const bool ok_b = sdcard::http_download(b.url(), dest_in("n"), pf, err_b, {200, 5000});
            const double t_b = seen_b.now();
            const int run_out_b = b.holds_run_out();
            const bool a_ok = !ok_a && run_out_a == 1 && !err_a.empty() && err_a.rfind("stalled:", 0) != 0;
            const bool b_ok = !ok_b && run_out_b == 0 && t_b < 5.0 && !err_b.empty() && err_b.rfind("stalled:", 0) != 0;
            check("PROV-STALL-13",
                  "the loopback server's hold counter and release: a 500 ms hold against a client willing to wait "
                  "5 s runs out (count 1) and the client fails with a transport error, not 'stalled:'; a 60 s "
                  "hold released by the client's own ProgressFn from its 3rd call ends the attempt in under 5 s "
                  "with a transport error and counts no run-out hold",
                  a_ok && b_ok,
                  "a: ok=" + std::to_string(ok_a) + " run_out=" + std::to_string(run_out_a) + " err='" + err_a +
                      "'; b: ok=" + std::to_string(ok_b) + " run_out=" + std::to_string(run_out_b) + " t=" +
                      num(t_b) + "s err='" + err_b + "'");
        }
    }

    // 14: the server's close observation against a known answer: wait_client_close() reports the CLIENT's close of
    // the held connection and nothing else.
    {
        rs::Server a, b;
        if (!a.ok() || !b.ok()) {
            check("PROV-STALL-14", "loopback server fixture started", false, "cannot listen on 127.0.0.1");
        } else {
            // known answer for holds_begun(): it stays 0 while the request is incomplete (the test withholds the final CRLF), 1 once it is read
            bool begun_ok = false;
            std::string begun_detail;
            {
                rs::Server c;
                rs::Opts oc; oc.body = body; oc.silent = true; oc.stall_ms = 60000; c.set(oc);
                const std::string u = c.url();
                const std::uint16_t port = static_cast<std::uint16_t>(std::stoi(u.substr(u.rfind(':') + 1)));
                std::string e;
                esp::net::NativeSocket s = esp::net::open_nonblocking(esp::IpFamily::V4, esp::Protocol::Tcp, 0, e);
                esp::net::ConnectProgress cp = esp::net::begin_connect(s, esp::ipv4(127, 0, 0, 1), port, e);
                const auto cdl = Clk::now() + std::chrono::seconds(5);
                while (cp == esp::net::ConnectProgress::Pending && Clk::now() < cdl) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    cp = esp::net::poll_connect(s, e);
                }
                auto send_str = [&](const std::string& t) { bool f = false; return esp::net::send(s, reinterpret_cast<const std::uint8_t*>(t.data()), t.size(), f, e) == t.size() && !f; };
                const bool sent1 = send_str("GET /file HTTP/1.1\r\nHost: x\r\n");
                std::this_thread::sleep_for(std::chrono::milliseconds(300));
                const int before = c.holds_begun();
                const bool sent2 = send_str("\r\n");
                const auto hdl = Clk::now() + std::chrono::seconds(5);
                while (c.holds_begun() == 0 && Clk::now() < hdl) std::this_thread::sleep_for(std::chrono::milliseconds(2));
                const int after = c.holds_begun();
                esp::net::close(s);
                begun_ok = cp == esp::net::ConnectProgress::Connected && sent1 && sent2 && before == 0 && after == 1;
                begun_detail = "; begun: before=" + std::to_string(before) + " after=" + std::to_string(after);
            }
            // (a) the client gives up (its ProgressFn says false from its first call that finds the hold begun): the server sees it close
            rs::Opts oa;
            oa.body = body;
            oa.silent = true;
            oa.stall_ms = 60000;
            a.set(oa);
            std::string err_a;
            int calls_a = 0;
            sdcard::ProgressFn pf = [&](uint64_t, uint64_t) { ++calls_a; return a.holds_begun() == 0; };
            const Clk::time_point t0 = Clk::now();
            const bool ok_a = sdcard::http_download(a.url(), dest_in("p"), pf, err_a, {200, 5000});
            Clk::time_point seen_at;
#ifdef _WIN32
            const bool closed_a = true;   // wine keeps an abandoned request's socket until the server closes it
#else
            const bool closed_a = a.wait_client_close(seen_at, 10000);
#endif
            const double after_s = std::chrono::duration<double>(Clk::now() - t0).count();
            // (b) the SERVER closes (its hold runs out after 300 ms): that is not a client close
            rs::Opts ob = oa;
            ob.stall_ms = 300;
            b.set(ob);
            std::string err_b;
            const bool ok_b = sdcard::http_download(b.url(), dest_in("q"), {}, err_b, {200, 5000});
            Clk::time_point seen_b;
            const bool closed_b = b.wait_client_close(seen_b, 500);
            check("PROV-STALL-14",
                  "the loopback server reports the client's close of a held connection: a client that gives up "
                  "(ProgressFn false from its first call once the server holds the connection, against a 60 s hold) is seen to close it within 10 s and "
                  "the hold did not run out (holds_begun() stays 0 while a raw client's request is incomplete and is 1 once it is read); a hold that runs out (300 ms, the SERVER closes) is not reported as a "
                  "client close (the close is not observable under WinHTTP: only the second half applies there)",
                  begun_ok && !ok_a && err_a == "cancelled by user" && a.holds_begun() == 1 && closed_a && a.holds_run_out() == 0 && after_s < 10.0 &&
                      !ok_b && b.holds_run_out() == 1 && !closed_b,
                  "a: ok=" + std::to_string(ok_a) + " err='" + err_a + "' closed=" + std::to_string(closed_a) +
                      " calls=" + std::to_string(calls_a) + " holds_begun=" + std::to_string(a.holds_begun()) +
                      " run_out=" + std::to_string(a.holds_run_out()) + " t=" + num(after_s) + "s; b: ok=" +
                      std::to_string(ok_b) + " run_out=" + std::to_string(b.holds_run_out()) + " closed=" +
                      std::to_string(closed_b) + " err='" + err_b + "'" + begun_detail);
        }
    }

    // 15: download_step DECIDES, it does not settle the partial: the backend closes the transfer first and then calls
    // settle_stop(). Oracle: the keep-or-remove rule of PartialDownload (kept only with bytes and a validator), the
    // 'stalled' wording of stall_reason() and fail()'s "(after X of Y bytes)". No network.
    {
        const sdcard::DownloadTimings never{200, 30000};
        const sdcard::DownloadTimings at_once{200, 0};
        const sdcard::ProgressFn say_no  = [](uint64_t, uint64_t) { return false; };
        const sdcard::ProgressFn say_yes = [](uint64_t, uint64_t) { return true; };
        // cancel, no validator: cancelled() would REMOVE the .part, so its presence before settle_stop is the proof
        const std::string dest_c = dest_in("r");
        sdcard::PartialDownload pc("http://x/y", dest_c, false);
        sdcard::HttpResponseInfo rc;
        rc.status = 200;
        rc.has_content_length = true;
        rc.content_length = 1000;
        std::string ec;
        const bool begun_c = pc.begin(rc, ec) == sdcard::PartialDownload::Begin::Ok && pc.write("0123456789", 10);
        sdcard::StallWatch wc;
        const bool go_c = sdcard::download_step(pc, say_no, 10, wc, never, ec);
        const bool before_c = !go_c && ec == "cancelled by user" && exists(sdcard::partial_path(dest_c));
        pc.settle_stop(ec);
        const bool after_c = !exists(sdcard::partial_path(dest_c)) && ec == "cancelled by user";
        // stall, validator: fail() keeps the .part and adds "(after 10 of 1000 bytes)" to err
        const std::string dest_s = dest_in("s");
        sdcard::PartialDownload ps("http://x/y", dest_s, false);
        sdcard::HttpResponseInfo rs_;
        rs_.status = 200;
        rs_.etag = kEtag;
        rs_.has_content_length = true;
        rs_.content_length = 1000;
        std::string es;
        const bool begun_s = ps.begin(rs_, es) == sdcard::PartialDownload::Begin::Ok && ps.write("0123456789", 10);
        sdcard::StallWatch ws;
        const bool go_s = sdcard::download_step(ps, say_yes, 10, ws, at_once, es);
        const bool before_s = !go_s && es == sdcard::stall_reason(0);   // bare: fail() has not run
        ps.settle_stop(es);
        sdcard::ResumeInfo ri;
        const bool after_s = es == sdcard::stall_reason(0) + " (after 10 of 1000 bytes)" &&
                             slurp(sdcard::partial_path(dest_s)) == "0123456789" && sdcard::read_resume_info(dest_s, ri);
        // a second settle_stop is a no-op
        std::string again = "unchanged";
        ps.settle_stop(again);
        // the destructor's safety net: a recorded stop left UNSETTLED is settled when the object goes out of scope
        const std::string dest_dc = dest_in("t"), dest_ds = dest_in("u");
        bool begun_d = true;
        {
            sdcard::PartialDownload pd("http://x/y", dest_dc, false);   // cancel, no validator
            std::string e1;
            begun_d = begun_d && pd.begin(rc, e1) == sdcard::PartialDownload::Begin::Ok && pd.write("0123456789", 10);
            sdcard::StallWatch w1;
            begun_d = begun_d && !sdcard::download_step(pd, say_no, 10, w1, never, e1);
            sdcard::PartialDownload pe("http://x/y", dest_ds, false);   // stall, ETag
            std::string e2;
            begun_d = begun_d && pe.begin(rs_, e2) == sdcard::PartialDownload::Begin::Ok && pe.write("0123456789", 10);
            sdcard::StallWatch w2;
            begun_d = begun_d && !sdcard::download_step(pe, say_yes, 10, w2, at_once, e2);
        }   // no settle_stop: ~PartialDownload does it
        sdcard::ResumeInfo rd;
        const bool net_ok = begun_d && !exists(sdcard::partial_path(dest_dc)) &&
                            slurp(sdcard::partial_path(dest_ds)) == "0123456789" && sdcard::read_resume_info(dest_ds, rd);
        check("PROV-STALL-15",
              "download_step records the verdict without settling the partial: after a cancel with no validator the "
              ".part still exists (cancelled() would have removed it) and err is 'cancelled by user', and "
              "settle_stop() then removes it; after a stall with an ETag err is the bare stall reason (no 'after') "
              "until settle_stop() keeps the 10 byte .part and its record and adds '(after 10 of 1000 bytes)'; a "
              "second settle_stop() does nothing; a recorded stop left unsettled is settled by the destructor (a cancel "
              "with no validator leaves no .part, a stall with an ETag keeps the 10 byte .part and its record)",
              begun_c && before_c && after_c && begun_s && before_s && after_s && again == "unchanged" && net_ok,
              "c: begun=" + std::to_string(begun_c) + " before=" + std::to_string(before_c) + " after=" +
                  std::to_string(after_c) + " s: begun=" + std::to_string(begun_s) + " before=" +
                  std::to_string(before_s) + " after=" + std::to_string(after_s) + " destructor_net=" + std::to_string(net_ok) +
                  " err='" + es + "' again='" + again + "'");
    }
}


// GH #385 - a failed download names the address, says why in plain words and what happens next.
//
// Oracles (jnext policy, no VHDL): the owner's #385 text ("show the URL ... so it can be checked by
// other means", "show a clear reason for the failure"); RFC 9110 section 15 for the HTTP status
// classes; libcurl-errors(3) and winhttp.h for what each transport code means. The wordings are the
// plan's table (gh385-plan.md section 1 and 3), written out below as literals so that no row reads
// its expectation from the code under test.
void test_reason_rows() {
    namespace fs = std::filesystem;
    jtp::set_env("no_proxy", "127.0.0.1,localhost");
    jtp::set_env("NO_PROXY", "127.0.0.1,localhost");
    using NF = sdcard::NetFailure;

    const char* const kNameNotFound   = "the server's name could not be found";
    const char* const kCannotConnect  = "could not connect to the server";
    const char* const kTimedOut       = "the server did not answer in time";
    const char* const kConnectionLost = "the connection to the server was lost";
    const char* const kNoAnswer       = "the server closed the connection without answering";
    const char* const kTls            = "the secure connection to the server failed";
    const char* const kBadAddress     = "the address is not a valid http or https URL";
    const char* const kRedirect       = "the server's redirect could not be followed";
    const char* const kOther          = "the transfer failed";

    // 01: the HTTP status classes. RFC 9110: 401 15.5.2, 403 15.5.4, 404 15.5.5, 410 15.5.11, other 4xx
    // 15.5, 5xx 15.6; 599 is the last 5xx, 600 is no status class at all.
    {
        struct Case { long status; const char* want; };
        const Case cases[] = {
            {404, "the server does not have this file (HTTP 404)"},
            {410, "the server does not have this file (HTTP 410)"},
            {401, "the server refused access (HTTP 401)"},
            {403, "the server refused access (HTTP 403)"},
            {500, "the server reported an error (HTTP 500)"},
            {503, "the server reported an error (HTTP 503)"},
            {599, "the server reported an error (HTTP 599)"},
            {400, "the server refused the request (HTTP 400)"},
            {429, "the server refused the request (HTTP 429)"},
            {600, "the server refused the request (HTTP 600)"},
        };
        std::string bad;
        for (const Case& c : cases) {
            const std::string got = sdcard::http_status_reason(c.status);
            if (got != c.want) bad += " [" + std::to_string(c.status) + " gave '" + got + "']";
        }
        check("PROV-REASON-01",
              "an HTTP error status reads in plain words with the status in parentheses: 404 and 410 'the server "
              "does not have this file', 401 and 403 'the server refused access', 500 503 599 'the server reported "
              "an error', 400 429 600 'the server refused the request' (RFC 9110 section 15)",
              bad.empty(), bad);
    }

    // 02: every failure kind has exactly one wording, followed by the backend's own code in parentheses.
    {
        struct Case { NF kind; const char* words; };
        const Case cases[] = {
            {NF::NameNotFound, kNameNotFound}, {NF::CannotConnect, kCannotConnect}, {NF::TimedOut, kTimedOut},
            {NF::ConnectionLost, kConnectionLost}, {NF::NoAnswer, kNoAnswer}, {NF::Tls, kTls},
            {NF::BadAddress, kBadAddress}, {NF::Redirect, kRedirect}, {NF::Other, kOther},
        };
        std::string bad;
        for (const Case& c : cases) {
            const std::string got = sdcard::net_reason(c.kind, "X 1: raw text");
            if (got != std::string(c.words) + " (X 1: raw text)")
                bad += " [kind " + std::to_string(static_cast<int>(c.kind)) + " gave '" + got + "']";
        }
        check("PROV-REASON-02",
              "net_reason gives each of the nine failure kinds exactly its plain wording followed by the backend's "
              "own text in parentheses (the issue's 'the server did not answer in time' is the TimedOut one)",
              bad.empty(), bad);
    }

    // 03: the platform backend sorts its own codes into those kinds. Every mapped code of this platform, and
    // codes that are not mapped.
    {
        std::string bad;
#ifdef _WIN32
        // winhttp.h: 12007 NAME_NOT_RESOLVED, 12029 CANNOT_CONNECT, 12002 TIMEOUT (wine reports a timeout as
        // WSAETIMEDOUT, 10060), 12030 CONNECTION_ERROR, 12152 INVALID_SERVER_RESPONSE, the ten secure-channel
        // codes, 12005 INVALID_URL, 12006 UNRECOGNIZED_SCHEME, 12156 REDIRECT_FAILED; 12004 INTERNAL_ERROR is none.
        struct Case { long code; const char* words; };
        std::vector<Case> cases = {
            {12007, kNameNotFound}, {12029, kCannotConnect}, {12002, kTimedOut}, {10060, kTimedOut},
            {12030, kConnectionLost}, {12152, kNoAnswer}, {12005, kBadAddress}, {12006, kBadAddress},
            {12156, kRedirect}, {12004, kOther}, {0, kOther},
        };
        for (long tls : {12037L, 12038L, 12044L, 12045L, 12057L, 12157L, 12169L, 12170L, 12175L, 12179L})
            cases.push_back({tls, kTls});
        for (const Case& c : cases) {
            const std::string got = sdcard::transport_reason(c.code);
            if (got != std::string(c.words) + " (WinHTTP error " + std::to_string(c.code) + ")")
                bad += " [" + std::to_string(c.code) + " gave '" + got + "']";
        }
#else
        // libcurl-errors(3): the meanings of the CURLcodes, by their names.
        struct Case { CURLcode code; const char* words; };
        std::vector<Case> cases = {
            {CURLE_UNSUPPORTED_PROTOCOL, kBadAddress}, {CURLE_URL_MALFORMAT, kBadAddress},
            {CURLE_COULDNT_RESOLVE_PROXY, kNameNotFound}, {CURLE_COULDNT_RESOLVE_HOST, kNameNotFound},
            {CURLE_COULDNT_CONNECT, kCannotConnect}, {CURLE_GOT_NOTHING, kNoAnswer},
            {CURLE_HTTP2, kConnectionLost}, {CURLE_PARTIAL_FILE, kConnectionLost}, {CURLE_SEND_ERROR, kConnectionLost},
            {CURLE_RECV_ERROR, kConnectionLost}, {CURLE_HTTP2_STREAM, kConnectionLost},
            {CURLE_OPERATION_TIMEDOUT, kTimedOut}, {CURLE_TOO_MANY_REDIRECTS, kRedirect},
            {CURLE_SSL_CONNECT_ERROR, kTls}, {CURLE_SSL_CERTPROBLEM, kTls}, {CURLE_SSL_CIPHER, kTls},
            {CURLE_PEER_FAILED_VERIFICATION, kTls}, {CURLE_SSL_CACERT_BADFILE, kTls}, {CURLE_SSL_ISSUER_ERROR, kTls},
            {CURLE_SSL_PINNEDPUBKEYNOTMATCH, kTls}, {CURLE_SSL_INVALIDCERTSTATUS, kTls},
            // None of the kinds: a write error is ours, not the network's; a 'weird server reply' is an answer
            // (an unparseable one), so 'closed the connection without answering' would be untrue of it.
            {CURLE_WRITE_ERROR, kOther}, {CURLE_WEIRD_SERVER_REPLY, kOther}, {CURLE_OUT_OF_MEMORY, kOther},
        };
        for (const Case& c : cases) {
            const std::string got = sdcard::transport_reason(c.code);
            const std::string want = std::string(c.words) + " (curl error " + std::to_string(static_cast<int>(c.code)) +
                                     ": " + curl_easy_strerror(c.code) + ")";
            if (got != want) bad += " [" + std::to_string(static_cast<int>(c.code)) + " gave '" + got + "']";
        }
#endif
        check("PROV-REASON-03",
              "the platform backend sorts every transport code it knows into the right plain wording, followed by "
              "its own code and text ('(curl error N: <libcurl's text>)' / '(WinHTTP error N)'), and a code it does "
              "not know reads 'the transfer failed'",
              bad.empty(), bad);
    }

    // 04: THE TWIN-AGREEMENT ROW. A server that answers an error status through the REAL backend: libcurl (which
    // stops at CURLOPT_FAILONERROR and used to say only 'HTTP response code said error') and WinHTTP (which said
    // 'HTTP status 404') now read the same, on both platforms. 400 is the lowest status FAILONERROR fails on, so
    // it is the one that tells the curl twin's 'status of 400 or more' from 'more than 400'.
    {
        std::string bad;
        const struct { int status; const char* want; } cases[] = {
            {404, "the server does not have this file (HTTP 404)"},
            {503, "the server reported an error (HTTP 503)"},
            {400, "the server refused the request (HTTP 400)"},
        };
        for (const auto& c : cases) {
            rs::Server srv;
            if (!srv.ok()) { bad += " [cannot listen on 127.0.0.1]"; continue; }
            rs::Opts o;
            o.status = c.status;
            srv.set(o);
            const std::string dir = g_tmpdir + "/reason-" + std::to_string(c.status);
            std::error_code ec;
            fs::remove_all(dir, ec);
            fs::create_directories(dir, ec);
            const std::string dest = dir + "/dest.bin";
            std::string err;
            const bool ok = sdcard::http_download(srv.url(), dest, {}, err, {200, 5000});
            const bool left = fs::exists(dest, ec) || fs::exists(sdcard::partial_path(dest), ec) ||
                              fs::exists(sdcard::resume_record_path(dest), ec);
            if (ok || err != c.want || left)
                bad += " [" + std::to_string(c.status) + ": ok=" + std::to_string(ok) + " err='" + err +
                       "' leftovers=" + std::to_string(left) + "]";
        }
        check("PROV-REASON-04",
              "through the real backend (libcurl on Linux and macOS, WinHTTP under wine) a loopback server that "
              "answers 404 fails with exactly 'the server does not have this file (HTTP 404)', one that answers "
              "503 with exactly 'the server reported an error (HTTP 503)' and one that answers 400 with exactly "
              "'the server refused the request (HTTP 400)': the same words on both transports; no dest, .part or "
              "record is left",
              bad.empty(), bad);
    }

    // 05: an address no transport can use, through the real backend (no network: it fails before any socket): a
    // scheme it does not know and no address at all. The code that follows the words is the transport's own.
    // libcurl-errors(3): 1 CURLE_UNSUPPORTED_PROTOCOL, 3 CURLE_URL_MALFORMAT. winhttp.h: WinHttpCrackUrl gives
    // 12006 ERROR_WINHTTP_UNRECOGNIZED_SCHEME for a scheme that is not http or https; an address that cannot even
    // be widened is the twin's own 12005 ERROR_WINHTTP_INVALID_URL (the plan: gh385-plan.md section 2).
    {
        const std::string dir = g_tmpdir + "/reason-url";
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        struct Case { const char* url; std::string want; };
#ifdef _WIN32
        const Case cases[] = {
            {"xyzzy://nowhere", std::string(kBadAddress) + " (WinHTTP error 12006)"},
            {"", std::string(kBadAddress) + " (WinHTTP error 12005)"},
        };
#else
        const Case cases[] = {
            {"xyzzy://nowhere", std::string(kBadAddress) + " (curl error 1: " +
                                    curl_easy_strerror(CURLE_UNSUPPORTED_PROTOCOL) + ")"},
            {"", std::string(kBadAddress) + " (curl error 3: " + curl_easy_strerror(CURLE_URL_MALFORMAT) + ")"},
        };
#endif
        std::string bad;
        for (const Case& c : cases) {
            std::string err;
            const bool ok = sdcard::http_download(c.url, dir + "/dest.bin", {}, err, {200, 5000});
            if (ok || err != c.want)
                bad += " ['" + std::string(c.url) + "': ok=" + std::to_string(ok) + " err='" + err + "']";
        }
        check("PROV-REASON-05",
              "the real backend given an address it cannot use, a scheme it does not know ('xyzzy://nowhere') or no "
              "address at all, fails at once with 'the address is not a valid http or https URL' followed by "
              "exactly its own code (libcurl error 1 and 3; WinHTTP error 12006 and 12005) and text, and no 'bad "
              "URL: ' of its own: the caller names the URL",
              bad.empty(), bad);
    }
}

// GH #385 - the message provision_sd_card builds. A stub plays the backend (so the reason is a literal the
// row owns); the shape is the plan's catalogue: "<what>: <reason>\n  URL: <url>\n  <what happens next>".
void test_failure_message_rows() {
    namespace fs = std::filesystem;
    const std::string kUrl = "http://127.0.0.1:1/fixture.zip";
    const std::string sddir = sdcard::default_sdcard_dir();
    const std::string zip = sddir + "/sn-emulator.zip";
    auto clean = [&] {
        for (const std::string& f : {sdcard::default_sdcard_image_path(), sdcard::default_sdcard_raw_image_path(),
                                     sdcard::default_sdcard_raw_image_path() + ".sha256"})
            std::remove(f.c_str());
        sdcard::discard_partial(zip);
        std::remove(zip.c_str());
    };
    const std::string none = tp("no-such-flatpak-info-msg");
    const std::string marker = tp("fake-flatpak-info-msg");
    write_file(marker, {'x'});
    // A stub download: leaves `have` bytes of a `total`-byte partial for its url (0: nothing), then fails
    // with `why`.
    auto failing = [](uint64_t have, uint64_t total, const char* why, std::string& seen_url) {
        return [have, total, why, &seen_url](const std::string& url, const std::string& dest,
                                             const sdcard::ProgressFn&, std::string& err) {
            seen_url = url;
            if (have > 0) {
                write_file(sdcard::partial_path(dest), std::vector<uint8_t>(static_cast<std::size_t>(have), 'p'));
                sdcard::ResumeInfo ri;
                ri.url = url;
                ri.validator_kind = "etag";
                ri.validator = "\"v1\"";
                ri.total = total;
                sdcard::write_resume_info(dest, ri);
            }
            err = why;
            return false;
        };
    };
    const std::string kFirst = "download failed: stub: no route\n  URL: " + kUrl + "\n  ";
    const std::string kNothing = "nothing was kept, so the next start downloads it from the beginning";

    // 01: nothing kept.
    {
        clean();
        jtp::set_env("JNEXT_SDCARD_DISTRO_URL", kUrl.c_str());
        std::string seen;
        sdcard::ProvisionOptions o;
        o.auto_confirm = true;
        o.sandbox_marker = none;
        o.download = failing(0, 0, "stub: no route", seen);
        const auto r = sdcard::provision_sd_card(o);
        jtp::unset_env("JNEXT_SDCARD_DISTRO_URL");
        check("PROV-MSG-01",
              "a failed SD-card download reads 'download failed: <reason>', then 'URL: ' with exactly the address the "
              "download was asked for, then 'nothing was kept, so the next start downloads it from the beginning' "
              "when no partial was left (three lines, nothing else)",
              r.status == sdcard::ProvisionStatus::Failed && seen == kUrl && r.error == kFirst + kNothing, r.error);
    }

    // 02: a resumable partial is left (2000 of 5000 bytes, a record for this address).
    {
        clean();
        jtp::set_env("JNEXT_SDCARD_DISTRO_URL", kUrl.c_str());
        std::string seen;
        sdcard::ProvisionOptions o;
        o.auto_confirm = true;
        o.sandbox_marker = none;
        o.download = failing(2000, 5000, "connection closed after 2000 of 5000 bytes", seen);
        const auto r = sdcard::provision_sd_card(o);
        jtp::unset_env("JNEXT_SDCARD_DISTRO_URL");
        clean();
        check("PROV-MSG-02",
              "when the failed SD-card download left a resumable partial (2000 of 5000 bytes with a record for the "
              "address) the third line says 'the part fetched so far is kept and the next start continues it'",
              r.status == sdcard::ProvisionStatus::Failed &&
                  r.error == "download failed: connection closed after 2000 of 5000 bytes\n  URL: " + kUrl +
                                 "\n  the part fetched so far is kept and the next start continues it",
              r.error);
    }

    // 03: a complete partial is left (5000 of 5000 bytes): only its rename failed.
    {
        clean();
        jtp::set_env("JNEXT_SDCARD_DISTRO_URL", kUrl.c_str());
        std::string seen;
        sdcard::ProvisionOptions o;
        o.auto_confirm = true;
        o.sandbox_marker = none;
        o.download = failing(5000, 5000, "cannot move the partial: Permission denied", seen);
        const auto r = sdcard::provision_sd_card(o);
        jtp::unset_env("JNEXT_SDCARD_DISTRO_URL");
        clean();
        check("PROV-MSG-03",
              "when the failed SD-card download left a COMPLETE partial the third line says 'the complete download is "
              "kept and the next start uses it'",
              r.status == sdcard::ProvisionStatus::Failed &&
                  r.error == "download failed: cannot move the partial: Permission denied\n  URL: " + kUrl +
                                 "\n  the complete download is kept and the next start uses it",
              r.error);
    }

    // 04: the download works but is not a zip (a captive portal's page): the address is named, and the download
    // is removed.
    {
        clean();
        jtp::set_env("JNEXT_SDCARD_DISTRO_URL", kUrl.c_str());
        sdcard::ProvisionOptions o;
        o.auto_confirm = true;
        o.sandbox_marker = marker;   // even inside a sandbox: the network plainly worked
        o.download = [](const std::string&, const std::string& dest, const sdcard::ProgressFn&, std::string&) {
            write_file(dest, std::vector<uint8_t>(64, 'x'));
            return true;
        };
        const auto r = sdcard::provision_sd_card(o);
        jtp::unset_env("JNEXT_SDCARD_DISTRO_URL");
        const bool gone = !file_exists(zip);
        clean();
        check("PROV-MSG-04",
              "a download that is not a zip fails with 'unzip failed: EOCD not found (not a zip?)', the address it "
              "came from and 'the download was removed, so the next start downloads it from the beginning'; the "
              "zip is gone",
              r.status == sdcard::ProvisionStatus::Failed && gone &&
                  r.error == "unzip failed: EOCD not found (not a zip?)\n  URL: " + kUrl +
                                 "\n  the download was removed, so the next start downloads it from the beginning",
              r.error);
    }

    // 05: the shape itself, with no provisioner around it.
    {
        const std::string with_next = sdcard::fetch_failure("w", "u", "r", "n");
        const std::string no_next = sdcard::fetch_failure("w", "u", "r", "");
        check("PROV-MSG-05",
              "fetch_failure joins what, reason, address and next as 'w: r', '  URL: u', '  n' on three lines; with "
              "nothing to say next it is exactly 'w: r' and '  URL: u', with no trailing newline",
              with_next == "w: r\n  URL: u\n  n" && no_next == "w: r\n  URL: u", with_next + " | " + no_next);
    }

    // 06: inside a Flatpak sandbox the note still comes LAST, after the three lines.
    {
        clean();
        jtp::set_env("JNEXT_SDCARD_DISTRO_URL", kUrl.c_str());
        std::string seen;
        sdcard::ProvisionOptions o;
        o.auto_confirm = true;
        o.sandbox_marker = marker;
        o.download = failing(0, 0, "stub: no route", seen);
        const auto r = sdcard::provision_sd_card(o);
        jtp::unset_env("JNEXT_SDCARD_DISTRO_URL");
        const std::string head = kFirst + kNothing + "\n  note: jnext is running inside a Flatpak sandbox";
        check("PROV-MSG-06",
              "inside a Flatpak sandbox the failure keeps its three lines and the sandbox note comes after them, "
              "last",
              r.status == sdcard::ProvisionStatus::Failed && r.error.compare(0, head.size(), head) == 0 &&
                  r.error.find("--share=network") != std::string::npos,
              r.error);
    }
    clean();
}

// ---------------------------------------------------------------------------
// GH #385, the owner's addition: the frontends with no dialog (--headless, the SDL-only build) say on
// the console and in the log what the GUI's dialog says. Oracle: the owner's decision of 2026-10-18 (a
// short fetch that passes 1 s: a line naming what is fetched and from which address; for every fetch,
// the stall notice after 5 s with no data, in the same words as the dialog; nothing for the usual
// sub-second fetch), the dialog's wording (SDD-07: 'Stalled: no data received for 5 s', 'gives up after
// 30 s') and, for the progress display, the format of the cli_progress it replaced (SD-card image
// provisioning, commit 06a78ecfa). Time is a fake the rows move; the output goes to a file read back.
// ---------------------------------------------------------------------------
void test_console_rows() {
    using C = sdcard::StallWatch::Clock;
    const C::time_point T0 = C::time_point{} + std::chrono::seconds(1000);
    C::time_point now = T0;
    auto at = [&](int ms) { now = T0 + std::chrono::milliseconds(ms); };
    const sdcard::ConsoleNowFn clock = [&] { return now; };

    // One console under test: its output file, and what it handed to the log.
    struct Cap {
        std::string path;
        std::FILE* f = nullptr;
        std::vector<std::pair<bool, std::string>> log;
        explicit Cap(const char* name) : path(tp(name)) { f = std::fopen(path.c_str(), "w+b"); }
        ~Cap() { if (f) std::fclose(f); }
        Cap(const Cap&) = delete;
        Cap& operator=(const Cap&) = delete;
        sdcard::ConsoleLogFn log_fn() {
            return [this](bool warning, const std::string& line) { log.emplace_back(warning, line); };
        }
        std::string text() {
            // No fflush here: a line must already be in the file when it is said (the stream is the
            // console's, and the console flushes after each line), or a mutant that drops the flush lives.
            std::ifstream in(path, std::ios::binary);
            return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        }
    };
    auto has = [](const std::string& s, const std::string& sub) { return s.find(sub) != std::string::npos; };
    using LogLines = std::vector<std::pair<bool, std::string>>;
    const std::string kSlow = "Reading the list of NextPi releases... https://mirror.test/NextPi2/";
    const std::string note5 = sdcard::stall_note(5000);   // the dialog's note for 5 s
    const bool note5_ok = has(note5, "Stalled: no data received for 5 s") && has(note5, "gives up after 30 s");

    // 01: the usual sub-second fetch says nothing, in the console or the log.
    {
        Cap cap("con01");
        sdcard::ConsoleWait w(cap.f, cap.log_fn(), kSlow, clock);
        bool said = false;
        for (int ms : {0, 200, 400, 600, 800, 999}) { at(ms); said = w.tick(0) || said; }
        check("PROV-CON-01",
              "a short fetch that is still going at 999 ms, and ends there, says nothing: no line on the console, "
              "none in the log, and tick() reports nothing said",
              !said && cap.text().empty() && cap.log.empty(), cap.text());
    }

    // 02: the line naming what is fetched and from where: once, from 1000 ms.
    {
        Cap cap("con02");
        sdcard::ConsoleWait w(cap.f, cap.log_fn(), kSlow, clock);
        int first_at = -1, said_count = 0;
        for (int ms = 0; ms <= 4800; ms += 200) {
            at(ms);
            if (w.tick(0)) { if (first_at < 0) first_at = ms; ++said_count; }
        }
        check("PROV-CON-02",
              "a short fetch says its line, '<what> <address>', once, at the first tick 1000 ms after the fetch began "
              "(not at 800), as information, on a line of its own and in the log, and nothing again before the stall "
              "note is due",
              first_at == 1000 && said_count == 1 && cap.text() == kSlow + "\n" &&
                  cap.log == LogLines({{false, kSlow}}),
              "first_at=" + std::to_string(first_at) + " said=" + std::to_string(said_count) + " text='" + cap.text() + "'");
    }

    // 03: the stall note: at 5 s with no data, once, the dialog's words, as a warning.
    {
        Cap cap("con03");
        sdcard::ConsoleWait w(cap.f, cap.log_fn(), {}, clock);
        int first_at = -1, said_count = 0;
        for (int ms = 0; ms <= 29800; ms += 200) {
            at(ms);
            if (w.tick(0)) { if (first_at < 0) first_at = ms; ++said_count; }
        }
        check("PROV-CON-03",
              "with no data for 5 s the console says the dialog's stalled note (stall_note: 'Stalled: no data received "
              "for 5 s ... jnext gives up after 30 s') on a line of its own and in the log as a warning, at the tick "
              "5000 ms after the start and not at 4800, and says it only once through the next 25 s of silence; a "
              "transfer with no slow line says nothing else",
              note5_ok && first_at == 5000 && said_count == 1 && cap.text() == note5 + "\n" &&
                  cap.log == LogLines({{true, note5}}),
              "first_at=" + std::to_string(first_at) + " said=" + std::to_string(said_count) + " text='" + cap.text() + "'");
    }

    // 04: bytes arriving end the stall; a later stall speaks again.
    {
        Cap cap("con04");
        sdcard::ConsoleWait w(cap.f, cap.log_fn(), {}, clock);
        int notes = 0;
        std::vector<int> at_ms;
        auto go = [&](int ms, uint64_t bytes) {
            at(ms);
            if (w.tick(bytes)) { ++notes; at_ms.push_back(ms); }
        };
        for (int ms = 0; ms <= 5800; ms += 200) go(ms, 0);       // stalled from 5000: one note
        for (int ms = 6000; ms <= 10800; ms += 200) go(ms, 100);  // bytes at 6000 end it; silent again after
        go(11000, 100);                                          // 5 s after the last change: the second note
        check("PROV-CON-04",
              "a stall is said once; bytes arriving end it and say nothing; 5 s after the last byte a second stall "
              "is said again (ticks 5000 and 11000), each as the same note on a line of its own",
              note5_ok && at_ms == std::vector<int>({5000, 11000}) && cap.text() == note5 + "\n" + note5 + "\n" &&
                  cap.log == LogLines({{true, note5}, {true, note5}}),
              "notes at " + std::to_string(at_ms.size()) + " ticks, text='" + cap.text() + "'");
    }

    // 05: the first tick starts the clocks, not the constructor (a prompt may sit open for minutes first).
    {
        Cap cap("con05");
        at(0);
        sdcard::ConsoleWait w(cap.f, cap.log_fn(), kSlow, clock);
        std::vector<int> at_ms;
        for (int ms : {60000, 60200, 60999, 61000, 61200, 64800, 65000, 65200}) {
            at(ms);
            if (w.tick(0)) at_ms.push_back(ms);
        }
        check("PROV-CON-05",
              "the clocks start at the first tick: with the console built 60 s before it, nothing is said at that "
              "tick; the slow line comes 1000 ms after it and the stall note 5000 ms after it",
              note5_ok && at_ms == std::vector<int>({61000, 65000}) && cap.text() == kSlow + "\n" + note5 + "\n",
              "text='" + cap.text() + "'");
    }

    // 06: one late tick past both limits: the line first, then the note.
    {
        Cap cap("con06");
        sdcard::ConsoleWait w(cap.f, cap.log_fn(), kSlow, clock);
        at(0);
        const bool first = w.tick(0);
        at(6000);
        const bool late = w.tick(0);
        const std::string note6 = sdcard::stall_note(6000);
        check("PROV-CON-06",
              "a tick that arrives 6 s late says both: the slow line, then the stall note with the true idle time "
              "('6 s'); the first tick said nothing",
              !first && late && has(note6, "no data received for 6 s") && cap.text() == kSlow + "\n" + note6 + "\n" &&
                  cap.log == LogLines({{false, kSlow}, {true, note6}}),
              "text='" + cap.text() + "'");
    }

    // 07: a line left unfinished by the caller (a progress line): what is said starts on a new line, once.
    {
        Cap cap("con07");
        sdcard::ConsoleWait w(cap.f, cap.log_fn(), {}, clock);
        at(0);
        w.tick(0, true);
        at(5000);
        const bool said = w.tick(0, true);
        const std::string a = cap.text();
        Cap cap2("con07b");
        sdcard::ConsoleWait w2(cap2.f, cap2.log_fn(), kSlow, clock);
        at(0);
        w2.tick(0, true);
        at(6000);
        w2.tick(0, true);
        const std::string note6 = sdcard::stall_note(6000);
        check("PROV-CON-07",
              "when the caller has an unfinished line on the console what is said starts on a new line: '\\n' + note; "
              "when a late tick says two things only the first gets the '\\n' (the line just said ended with one); "
              "tick() reports it said something",
              said && a == "\n" + note5 + "\n" && cap2.text() == "\n" + kSlow + "\n" + note6 + "\n",
              "a='" + a + "' b='" + cap2.text() + "'");
    }

    // 08: the progress display keeps the format of the cli_progress it replaced.
    {
        Cap cap("con08");
        at(0);
        sdcard::CliProgress p("SD-card image", true, cap.log_fn(), cap.f, clock);
        const bool r1 = p(0, 200), r2 = p(1, 200), r3 = p(100, 200), r4 = p(199, 200), r5 = p(200, 200);
        check("PROV-CON-08",
              "with a length the progress display rewrites one line '\\rDownloading SD-card image: NNN%' only when "
              "the whole percent changes (0, then 100/200 = 50, 199/200 = 99), ends the line with a newline at 100%, "
              "and never cancels",
              r1 && r2 && r3 && r4 && r5 &&
                  cap.text() == "\rDownloading SD-card image:   0%\rDownloading SD-card image:  50%"
                                "\rDownloading SD-card image:  99%\rDownloading SD-card image: 100%\n" &&
                  cap.log.empty(),
              cap.text());
    }

    // 09: no length from the server: MiB for the SD-card image, nothing for NextPi.
    {
        Cap cap("con09a"), cap2("con09b");
        at(0);
        sdcard::CliProgress sd("SD-card image", true, cap.log_fn(), cap.f, clock);
        sd(0, 0);
        sd(5u << 20, 0);
        sd((5u << 20) + 123, 0);
        sd(6u << 20, 0);
        sdcard::CliProgress np("NextPi", false, cap2.log_fn(), cap2.f, clock);
        np(0, 0);
        np(5u << 20, 0);
        np(50, 100);
        check("PROV-CON-09",
              "with no length the SD-card image's display says 'Downloading SD-card image: N MiB' when the MiB count "
              "changes (5, then 6; not at 0 and not within the same MiB), and NextPi's says nothing until a length "
              "is known, then 'Downloading NextPi:  50%'",
              cap.text() == "\rDownloading SD-card image: 5 MiB\rDownloading SD-card image: 6 MiB" &&
                  cap2.text() == "\rDownloading NextPi:  50%",
              "sd='" + cap.text() + "' np='" + cap2.text() + "'");
    }

    // 10: the stall note on a progress display: its own line, and the display carries on at the start of the next.
    {
        const std::string pre = "\rDownloading SD-card image:  50%";
        // (a) a stall mid-line, bytes come back with a new percent, a second stall.
        Cap a("con10a");
        at(0);
        sdcard::CliProgress pa("SD-card image", true, a.log_fn(), a.f, clock);
        pa(50, 100);
        for (int ms = 200; ms <= 4800; ms += 200) { at(ms); pa(50, 100); }
        at(5000);
        pa(50, 100);
        at(5200);
        pa(60, 100);
        at(10200);
        pa(60, 100);
        const std::string want_a = pre + "\n" + note5 + "\n" + "\rDownloading SD-card image:  60%" + "\n" + note5 + "\n";
        // (b) a stall before any line was written (no length yet): no blank line first.
        Cap b("con10b");
        at(0);
        sdcard::CliProgress pb("NextPi", false, b.log_fn(), b.f, clock);
        pb(0, 0);
        at(5000);
        pb(0, 0);
        // (c) a stall after the line was ended at 100%: no blank line first.
        Cap c("con10c");
        at(0);
        sdcard::CliProgress pc("NextPi", false, c.log_fn(), c.f, clock);
        pc(100, 100);
        at(5000);
        pc(100, 100);
        // (d) two notes with no new progress line between them: the second has no '\n' before it, the
        // cursor is already at the start of a line.
        Cap d("con10d");
        at(0);
        sdcard::CliProgress pd("NextPi", false, d.log_fn(), d.f, clock);
        pd(500, 1000);
        at(5000);
        pd(500, 1000);
        at(5200);
        pd(501, 1000);   // a byte: the stall ends; still 50%, so nothing is drawn
        at(10200);
        pd(501, 1000);
        // (e) a stall after the "N MiB" line of a download with no length: that line is unfinished too.
        Cap e("con10e");
        at(0);
        sdcard::CliProgress pe("SD-card image", true, e.log_fn(), e.f, clock);
        pe(5u << 20, 0);
        at(5000);
        pe(5u << 20, 0);
        check("PROV-CON-10",
              "the stall note of a progress display goes on a line of its own after an unfinished progress line, and "
              "the display carries on at the start of the next one; with no progress line unfinished (none drawn yet, "
              "one ended at 100%, or a note already ended the line) there is no blank line before it; the "
              "'N MiB' line of a download with no length is an unfinished line too",
              note5_ok && a.text() == want_a && b.text() == note5 + "\n" &&
                  c.text() == "\rDownloading NextPi: 100%\n" + note5 + "\n" &&
                  d.text() == "\rDownloading NextPi:  50%\n" + note5 + "\n" + note5 + "\n" &&
                  e.text() == "\rDownloading SD-card image: 5 MiB\n" + note5 + "\n" &&
                  a.log == LogLines({{true, note5}, {true, note5}}),
              "a='" + a.text() + "' b='" + b.text() + "' c='" + c.text() + "' d='" + d.text() + "' e='" + e.text() + "'");
    }

    // 11: the SD-card image's own display, as main.cpp builds it (the stream and the clock are the test's).
    {
        Cap cap("con11");
        at(0);
        const sdcard::ProgressFn p = sdcard::make_cli_progress(cap.f, clock);
        const bool r1 = p(50, 100), r2 = p(5u << 20, 0);
        check("PROV-CON-11",
              "make_cli_progress(), the SD-card image's display, heads its line 'Downloading SD-card image:' and, "
              "with no length from the server, counts MiB",
              r1 && r2 && cap.text() == "\rDownloading SD-card image:  50%\rDownloading SD-card image: 5 MiB",
              cap.text());
    }
}

} // namespace


// ---------------------------------------------------------------------------
// The offer of a newer distribution, and the distribution's own volume serial.
// Everything here is offline: the download is a seam, the "zip" is a stand-in the
// rows build, and no row touches the network or a real NextZXOS image.
// ---------------------------------------------------------------------------

// A deflated single-entry zip of the file `src` named `name`, streamed (the FAT32 source is ~600 MB of mostly
// zeros, which make_zip's in-memory vector would copy). Deflated, not stored: the zip is ~1 MB instead of 600 MB,
// so each stubbed "download" of it copies ~1 MB, not 600 MB (GH #503); unzip_entry still inflates the full image.
bool make_zip_file(const std::string& zip, const std::string& name, const std::string& src) {
    std::ifstream in(src, std::ios::binary);
    if (!in) return false;
    uint32_t crc = static_cast<uint32_t>(crc32(0L, Z_NULL, 0));
    uint64_t size = 0;
    std::vector<char> buf(1 << 20);
    std::vector<uint8_t> comp, chunk(1 << 16);
    z_stream zs{};
    if (deflateInit2(&zs, Z_BEST_SPEED, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK) return false;
    auto pump = [&](int flush) {
        do {
            zs.next_out = chunk.data();
            zs.avail_out = static_cast<uInt>(chunk.size());
            deflate(&zs, flush);
            comp.insert(comp.end(), chunk.begin(), chunk.end() - zs.avail_out);
        } while (zs.avail_out == 0);
    };
    while (in) {
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const auto n = in.gcount();
        if (n <= 0) break;
        crc = static_cast<uint32_t>(crc32(crc, reinterpret_cast<const Bytef*>(buf.data()), static_cast<uInt>(n)));
        size += static_cast<uint64_t>(n);
        zs.next_in = reinterpret_cast<Bytef*>(buf.data());
        zs.avail_in = static_cast<uInt>(n);
        pump(Z_NO_FLUSH);
    }
    zs.avail_in = 0;
    pump(Z_FINISH);
    deflateEnd(&zs);
    const uint32_t csize = static_cast<uint32_t>(comp.size());
    std::vector<uint8_t> head;
    put32(head, 0x04034b50); put16(head, 20); put16(head, 0); put16(head, 8); put16(head, 0); put16(head, 0);
    put32(head, crc); put32(head, csize); put32(head, static_cast<uint32_t>(size));
    put16(head, static_cast<uint16_t>(name.size())); put16(head, 0);
    head.insert(head.end(), name.begin(), name.end());
    std::vector<uint8_t> tail;
    put32(tail, 0x02014b50); put16(tail, 20); put16(tail, 20); put16(tail, 0); put16(tail, 8); put16(tail, 0); put16(tail, 0);
    put32(tail, crc); put32(tail, csize); put32(tail, static_cast<uint32_t>(size));
    put16(tail, static_cast<uint16_t>(name.size())); put16(tail, 0); put16(tail, 0); put16(tail, 0); put16(tail, 0);
    put32(tail, 0); put32(tail, 0);
    tail.insert(tail.end(), name.begin(), name.end());
    const uint32_t cd_size = static_cast<uint32_t>(tail.size());
    const uint32_t cd_off  = static_cast<uint32_t>(head.size() + comp.size());
    put32(tail, 0x06054b50); put16(tail, 0); put16(tail, 0); put16(tail, 1); put16(tail, 1);
    put32(tail, cd_size); put32(tail, cd_off); put16(tail, 0);
    std::ofstream out(zip, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(head.data()), static_cast<std::streamsize>(head.size()));
    out.write(reinterpret_cast<const char*>(comp.data()), static_cast<std::streamsize>(comp.size()));
    out.write(reinterpret_cast<const char*>(tail.data()), static_cast<std::streamsize>(tail.size()));
    return static_cast<bool>(out);
}

// BS_VolID32 of the FAT32 volume at LBA `part_lba`, from the boot sector (`sector` 0) or its
// backup copy (`sector` 6).
uint32_t volume_serial(const std::string& img, uint32_t part_lba, uint32_t sector) {
    std::ifstream f(img, std::ios::binary);
    uint8_t b[4] = {0, 0, 0, 0};
    f.seekg(static_cast<std::streamoff>((static_cast<uint64_t>(part_lba) + sector) * 512 + 0x43));
    f.read(reinterpret_cast<char*>(b), 4);
    return static_cast<uint32_t>(b[0]) | static_cast<uint32_t>(b[1]) << 8 |
           static_cast<uint32_t>(b[2]) << 16 | static_cast<uint32_t>(b[3]) << 24;
}

// Copy `from` to `to` keeping its all-zero 1 MiB blocks as holes. The 600 MB FAT32 fixtures are almost all
// zeros: a plain copy (or read_file + write_file) writes every one of them, ~600 MB of disk traffic per row,
// which on a slow runner is most of the suite's time (GH #503).
bool copy_sparse(const std::string& from, const std::string& to) {
    std::ifstream in(from, std::ios::binary);
    std::ofstream out(to, std::ios::binary | std::ios::trunc);
    if (!in || !out) return false;
    std::vector<char> buf(1 << 20), zero(1 << 20, 0);
    uint64_t total = 0;
    while (in) {
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const auto n = in.gcount();
        if (n <= 0) break;
        if (std::memcmp(buf.data(), zero.data(), static_cast<size_t>(n)) != 0) {
            out.seekp(static_cast<std::streamoff>(total));
            out.write(buf.data(), n);
        }
        total += static_cast<uint64_t>(n);
    }
    out.close();
    std::error_code ec;
    std::filesystem::resize_file(to, total, ec);
    return !ec && !out.fail();
}

// The one FAT32 source image (and its zip and SHA-256) every row that needs a 600 MB source starts from: built
// once, on first use, instead of once per row (GH #503). Rows copy it (copy_sparse) and never modify it.
struct SharedSrc { bool ok = false; std::string err, img, zip, sha; };
const SharedSrc& shared_src() {
    static SharedSrc s;
    static bool built = false;
    if (!built) {
        built = true;
        s.img = g_tmpdir + "/shared-src.img";
        s.zip = g_tmpdir + "/shared-src.zip";
        s.ok = make_fat32_source(s.img, 63, 1228800, s.err) && make_zip_file(s.zip, "cspect-next-1gb.img", s.img);
        if (s.ok) s.sha = sdcard::sha256_file(s.img);
    }
    return s;
}

void test_upgrade_rows() {
    const std::string cfg = g_tmpdir + "/upg";
    jtp::set_env("JNEXT_CONFIG_DIR", cfg.c_str());
    jtp::make_dir(cfg.c_str());
    jtp::make_dir((cfg + "/sdcard").c_str());
    const std::string dir = sdcard::default_sdcard_dir();
    const std::string raw = sdcard::default_sdcard_raw_image_path();
    const std::string fixed = sdcard::default_sdcard_image_path();
    const std::string raw_sha = raw + ".sha256";
    const std::string fixed_distro = fixed + sdcard::kDistroSuffix;
    const std::string raw_distro = raw + sdcard::kDistroSuffix;
    const std::string declined = fixed + sdcard::kDeclinedSuffix;
    const std::string recipe = fixed + sdcard::kFixedImageRecipeSuffix;
    const std::string kNew = "sn-emulator-99.99.zip", kNewer = "sn-emulator-99.98.zip";
    const std::string url_new = "http://127.0.0.1:1/" + kNew, url_newer = "http://127.0.0.1:1/" + kNewer;
    const std::vector<uint8_t> user_card = {'m', 'y', 'c', 'a', 'r', 'd'};

    auto clean = [&] {
        for (const std::string& f : {raw, raw_sha, raw_distro, fixed, fixed_distro, declined, recipe,
                                     raw + ".new", fixed + ".new", dir + "/sn-emulator.zip"})
            std::remove(f.c_str());
    };
    auto user_card_only = [&] { clean(); write_file(fixed, user_card); };

    // The FAT32 source every derive row starts from, and the "download" of it.
    const SharedSrc& shared = shared_src();
    const std::string& src = shared.img;
    const std::string& big_zip = shared.zip;
    const std::string& serr = shared.err;
    const bool src_ok = shared.ok;
    check("PROV-DIST-00", "the offline fixtures (a FAT32 source image and its zip) are built", src_ok, serr);
    if (!src_ok) { jtp::unset_env("JNEXT_CONFIG_DIR"); return; }

    int downloads = 0;
    std::string seen_url;
    auto zip_dl = [&](const std::string& url, const std::string& dst, const sdcard::ProgressFn&, std::string&) {
        ++downloads; seen_url = url;
        std::error_code ec;
        std::filesystem::copy_file(big_zip, dst, std::filesystem::copy_options::overwrite_existing, ec);
        return !ec;
    };
    auto junk_zip_dl = [&](const std::string& url, const std::string& dst, const sdcard::ProgressFn&, std::string&) {
        ++downloads; seen_url = url;
        write_file(dst, make_zip("cspect-next-1gb.img", std::vector<uint8_t>(4096, 0xEE), 0));
        return true;
    };
    auto failing_dl = [&](const std::string& url, const std::string&, const sdcard::ProgressFn&, std::string& err) {
        ++downloads; seen_url = url; err = "stub: no network"; return false;
    };
    struct Spy { int calls = 0; std::string from, to, msg; sdcard::UpgradeChoice answer = sdcard::UpgradeChoice::Keep; };
    auto spy_fn = [](Spy& sp) {
        return sdcard::UpgradeFn([&sp](const std::string& f, const std::string& t, const std::string& m, bool) {
            ++sp.calls; sp.from = f; sp.to = t; sp.msg = m; return sp.answer; });
    };

    // -- DIST-01..04: the offer ------------------------------------------------
    jtp::set_env("JNEXT_SDCARD_DISTRO_URL", url_new.c_str());
    {
        user_card_only(); downloads = 0;
        Spy sp; sp.answer = sdcard::UpgradeChoice::Keep;
        sdcard::ProvisionOptions o; o.download = zip_dl; o.upgrade = spy_fn(sp);
        auto r = sdcard::provision_sd_card(o);
        check("PROV-DIST-01", "a default card with no .distro (24.11) and a current distribution 99.99 gets exactly one "
              "offer, naming both versions, saying the old card is kept as a backup and never that anything is deleted",
              sp.calls == 1 && sp.from == sdcard::kLegacyDistribution && sp.to == kNew &&
              sp.msg.find("NextZXOS 24.11") != std::string::npos && sp.msg.find("NextZXOS 99.99") != std::string::npos &&
              sp.msg.find("kept as a backup") != std::string::npos && sp.msg.find("DELETES") == std::string::npos,
              "calls=" + std::to_string(sp.calls) + " from=" + sp.from + " to=" + sp.to);
        check("PROV-DIST-02", "Keep: the card is untouched, the download is not called, nothing is recorded",
              r.status == sdcard::ProvisionStatus::Ok && r.path == fixed && read_file(fixed) == user_card &&
              downloads == 0 && !file_exists(declined) && !file_exists(fixed_distro), r.error);
    }
    {
        user_card_only(); downloads = 0;
        Spy sp; sp.answer = sdcard::UpgradeChoice::KeepDontAskAgain;
        sdcard::ProvisionOptions o; o.download = zip_dl; o.upgrade = spy_fn(sp);
        (void)sdcard::provision_sd_card(o);
        const bool wrote = slurp_text(declined) == kNew + "\n";
        auto r2 = sdcard::provision_sd_card(o);
        check("PROV-DIST-03", "Keep + do not ask again writes <fixed>.distro-declined (99.99) and the next start makes no offer",
              wrote && sp.calls == 1 && r2.status == sdcard::ProvisionStatus::Ok && read_file(fixed) == user_card,
              "declined='" + slurp_text(declined) + "' calls=" + std::to_string(sp.calls));
        jtp::set_env("JNEXT_SDCARD_DISTRO_URL", url_newer.c_str());
        auto r3 = sdcard::provision_sd_card(o);
        check("PROV-DIST-04", "a decline of 99.99 does not suppress the offer of 99.98",
              sp.calls == 2 && sp.to == kNewer && r3.status == sdcard::ProvisionStatus::Ok, std::to_string(sp.calls));
        jtp::set_env("JNEXT_SDCARD_DISTRO_URL", url_new.c_str());
    }

    // -- DIST-05, 06: Replace is atomic -----------------------------------------
    {
        user_card_only(); write_file(raw, {'o', 'l', 'd', 'r', 'a', 'w'});
        downloads = 0; seen_url.clear();
        Spy sp; sp.answer = sdcard::UpgradeChoice::Replace;
        write_file(declined, std::vector<uint8_t>{'x', '\n'});
        sdcard::ProvisionOptions o; o.download = zip_dl; o.upgrade = spy_fn(sp);
        auto r = sdcard::provision_sd_card(o);
        const bool replaced = file_exists(fixed) && read_file(fixed) != user_card;
        check("PROV-DIST-05", "Replace: the download is called with the current URL, the card is replaced (not the user's "
              "bytes), .distro is the current distribution, .recipe is 3, the declined sidecar and the .new files are gone",
              r.status == sdcard::ProvisionStatus::Ok && r.path == fixed && r.warning.empty() && downloads == 1 &&
              seen_url == url_new && replaced && slurp_text(fixed_distro) == kNew + "\n" &&
              slurp_text(recipe) == "3\n" && slurp_text(raw_distro) == kNew + "\n" && !file_exists(declined) &&
              !file_exists(fixed + ".new") && !file_exists(raw + ".new"),
              r.error + r.warning + " url=" + seen_url);
        // the same card, rebuilt from its (now trusted, same distribution) raw: no second download
        clean();
    }
    {
        const std::string older_dist = "sn-emulator-23.01.zip\n";   // a parsable older distribution (owner-approved fixture baseline change, GH #555)
        // 06a: a failing download after "Replace": the old card and its raw are byte-identical, the run goes on
        // with it and says so (Ok + a warning)
        user_card_only(); write_file(raw, {'o', 'l', 'd', 'r', 'a', 'w'}); write_file(fixed_distro, std::vector<uint8_t>(older_dist.begin(), older_dist.end()));
        downloads = 0;
        Spy sp; sp.answer = sdcard::UpgradeChoice::Replace;
        sdcard::ProvisionOptions o; o.download = failing_dl; o.upgrade = spy_fn(sp);
        auto r = sdcard::provision_sd_card(o);
        check("PROV-DIST-06", "Replace with a failing download: the old card is byte-identical, the run goes on with it "
              "(Ok) and reports the failure as a warning; nothing '.new' is left",
              r.status == sdcard::ProvisionStatus::Ok && r.path == fixed && read_file(fixed) == user_card &&
              read_file(raw) == std::vector<uint8_t>{'o', 'l', 'd', 'r', 'a', 'w'} &&
              !r.warning.empty() && r.warning.find("stays in use") != std::string::npos &&
              slurp_text(fixed_distro) == older_dist && !file_exists(fixed + ".new") && !file_exists(raw + ".new"),
              r.warning);
        // 06b: a download that works but a raw the patch cannot read: the same
        user_card_only(); write_file(fixed_distro, std::vector<uint8_t>(older_dist.begin(), older_dist.end()));
        downloads = 0;
        sdcard::ProvisionOptions o2; o2.download = junk_zip_dl; o2.upgrade = spy_fn(sp);
        auto r2 = sdcard::provision_sd_card(o2);
        check("PROV-DIST-06b", "Replace with a failing patch: the old card is byte-identical, Ok + a warning naming the patch",
              r2.status == sdcard::ProvisionStatus::Ok && read_file(fixed) == user_card && downloads == 1 &&
              r2.warning.find("patch failed") != std::string::npos && !file_exists(fixed + ".new") &&
              !file_exists(raw + ".new"), r2.warning);
        // 06c: --sdcard-download-force with a failing patch keeps the old card too (it used to delete it)
        user_card_only(); write_file(raw, {'o', 'l', 'd', 'r', 'a', 'w'});
        downloads = 0;
        sdcard::ProvisionOptions o3; o3.download = junk_zip_dl; o3.force_download = true; o3.auto_confirm = true;
        auto r3 = sdcard::provision_sd_card(o3);
        check("PROV-DIST-06c", "--sdcard-download-force with a failing patch fails but KEEPS the old card and raw (it deleted the card)",
              r3.status == sdcard::ProvisionStatus::Failed && read_file(fixed) == user_card &&
              read_file(raw) == std::vector<uint8_t>{'o', 'l', 'd', 'r', 'a', 'w'} && !file_exists(fixed + ".new"),
              r3.error);
    }

    // -- DIST-07..10 ------------------------------------------------------------------
    {
        user_card_only(); downloads = 0;
        Spy sp; sp.answer = sdcard::UpgradeChoice::Replace;
        sdcard::ProvisionOptions o; o.explicit_path = "/some/explicit/card.img"; o.download = zip_dl; o.upgrade = spy_fn(sp);
        auto r = sdcard::provision_sd_card(o);
        check("PROV-DIST-07", "an explicit path is never offered an upgrade, even with an older default card present",
              r.status == sdcard::ProvisionStatus::Ok && r.path == "/some/explicit/card.img" && sp.calls == 0 && downloads == 0);
    }
    {
        user_card_only(); downloads = 0;
        sdcard::ProvisionOptions o; o.download = zip_dl;   // no UpgradeFn: a terminal or scripted run
        auto r = sdcard::provision_sd_card(o);
        check("PROV-DIST-08", "without an UpgradeFn there is no offer: the card is kept, nothing is downloaded or recorded",
              r.status == sdcard::ProvisionStatus::Ok && r.path == fixed && read_file(fixed) == user_card &&
              downloads == 0 && !file_exists(declined) && r.warning.empty());
    }
    {
        // 09: a trusted raw of ANOTHER distribution is not re-derived into this one's card
        clean();
        write_file(raw, {'r', 'a', 'w'}); write_sha256_sidecar(raw, sdcard::sha256_file(raw));   // no .distro: 24.11
        downloads = 0;
        sdcard::ProvisionOptions o; o.download = failing_dl; o.auto_confirm = true; o.retries = 0;   // GH #497: one attempt
        (void)sdcard::provision_sd_card(o);
        check("PROV-DIST-09", "a trusted 24.11 raw is NOT reused for distribution 99.99: the download is called",
              downloads == 1 && seen_url == url_new, std::to_string(downloads));
        clean();
    }
    {
        user_card_only(); write_file(fixed_distro, std::vector<uint8_t>(kNew.begin(), kNew.end()));
        downloads = 0;
        Spy sp;
        sdcard::ProvisionOptions o; o.download = zip_dl; o.upgrade = spy_fn(sp);
        auto r = sdcard::provision_sd_card(o);
        check("PROV-DIST-10", "a card already of the current distribution gets no offer and no download",
              r.status == sdcard::ProvisionStatus::Ok && sp.calls == 0 && downloads == 0 && read_file(fixed) == user_card);
    }

    // -- DIST-11: --sdcard-upgrade -------------------------------------------------
    {
        user_card_only(); write_file(declined, std::vector<uint8_t>(kNew.begin(), kNew.end()));
        Spy sp; sp.answer = sdcard::UpgradeChoice::Keep;
        sdcard::ProvisionOptions o; o.download = zip_dl; o.upgrade = spy_fn(sp); o.upgrade_mode = sdcard::UpgradeMode::Ask;
        (void)sdcard::provision_sd_card(o);
        check("PROV-DIST-11", "ask forgets a 'do not ask again' and asks again",
              sp.calls == 1 && !file_exists(declined));
        user_card_only(); sp.calls = 0;
        o.upgrade_mode = sdcard::UpgradeMode::Never;
        (void)sdcard::provision_sd_card(o);
        check("PROV-DIST-11b", "never writes the declined sidecar and calls no UI",
              sp.calls == 0 && slurp_text(declined) == kNew + "\n" && read_file(fixed) == user_card);
        user_card_only();
        o.upgrade_mode = sdcard::UpgradeMode::No;
        (void)sdcard::provision_sd_card(o);
        check("PROV-DIST-11c", "no keeps the card for this run: no UI, nothing recorded",
              sp.calls == 0 && !file_exists(declined) && read_file(fixed) == user_card);
        user_card_only(); downloads = 0;
        o.upgrade_mode = sdcard::UpgradeMode::Fresh; o.download = failing_dl; o.retries = 0;   // GH #497: one attempt
        auto r = sdcard::provision_sd_card(o);
        check("PROV-DIST-11d", "fresh upgrades without asking (the UI is not called, the download is)",
              sp.calls == 0 && downloads == 1 && r.status == sdcard::ProvisionStatus::Ok && !r.warning.empty());
        // yes carries the files over, which this card (no original image on disk) cannot: refused before any download
        user_card_only(); downloads = 0;
        o.upgrade_mode = sdcard::UpgradeMode::Yes;
        auto r2 = sdcard::provision_sd_card(o);
        check("PROV-DIST-11e", "yes on a card with no original image is refused with the reason and the fresh hint, before any download",
              r2.status == sdcard::ProvisionStatus::Failed && downloads == 0 && read_file(fixed) == user_card &&
              r2.error.find("cannot be carried over") != std::string::npos &&
              r2.error.find("--sdcard-upgrade fresh") != std::string::npos, r2.error);
    }
    // -- SDNEW: an older jnext meeting a newer card (GH #555 S7) -------------------------------------------------
    {
        using sdcard::backup::compare_distributions;
        check("SDNEW-01", "distributions order by version, not by text: 24.11 < 26.9 < 26.11 < 26.11a < 26.11b < 26.12 < 27.1; equal names are equal; a name with no version is unknown",
              compare_distributions("sn-emulator-24.11.zip", "sn-emulator-26.9.zip") == -1 &&
              compare_distributions("sn-emulator-26.9.zip", "sn-emulator-26.11.zip") == -1 &&
              compare_distributions("sn-emulator-26.11.zip", "sn-emulator-26.11a.zip") == -1 &&
              compare_distributions("sn-emulator-26.11a.zip", "sn-emulator-26.11b.zip") == -1 &&
              compare_distributions("sn-emulator-26.11b.zip", "sn-emulator-26.12.zip") == -1 &&
              compare_distributions("sn-emulator-26.12.zip", "sn-emulator-27.1.zip") == -1 &&
              compare_distributions("sn-emulator-27.1.zip", "sn-emulator-26.12.zip") == 1 &&
              compare_distributions("sn-emulator-26.11a.zip", "sn-emulator-26.11a.zip") == 0 &&
              compare_distributions("foo.zip", "sn-emulator-26.11.zip") == 2);
        // the card is 99.99, this jnext's distribution is 99.98: the card is newer
        jtp::set_env("JNEXT_SDCARD_DISTRO_URL", url_newer.c_str());
        user_card_only(); downloads = 0;
        write_file(fixed_distro, std::vector<uint8_t>{'s','n','-','e','m','u','l','a','t','o','r','-','9','9','.','9','9','.','z','i','p','\n'});
        Spy sp; sp.answer = sdcard::UpgradeChoice::Replace;
        int notices = 0; std::string note;
        sdcard::ProvisionOptions o; o.download = zip_dl; o.upgrade = spy_fn(sp);
        o.notice = [&](const std::string& m) { ++notices; note = m; };
        auto r = sdcard::provision_sd_card(o);
        const bool first_ok = r.status == sdcard::ProvisionStatus::Ok && r.path == fixed && sp.calls == 0 && downloads == 0 &&
                              read_file(fixed) == user_card && notices == 1;
        check("SDNEW-02", "a card newer than this jnext's distribution gets no offer and no download, is used as it is, and the notice names both versions",
              first_ok && note.find("NextZXOS 99.99") != std::string::npos && note.find("NextZXOS 99.98") != std::string::npos &&
                  note.find("used as it is") != std::string::npos, note);
        auto r2 = sdcard::provision_sd_card(o);
        check("SDNEW-04", "the notice is given once per card distribution: the second start does not repeat it",
              r2.status == sdcard::ProvisionStatus::Ok && notices == 1 && sp.calls == 0);
        // an unparsable distribution name is treated as newer
        user_card_only(); std::remove((fixed + ".newer-seen").c_str());
        write_file(fixed_distro, std::vector<uint8_t>{'f','o','o','.','z','i','p','\n'});
        Spy sp5; notices = 0; downloads = 0;
        sdcard::ProvisionOptions o5; o5.download = zip_dl; o5.upgrade = spy_fn(sp5); o5.notice = [&](const std::string&) { ++notices; };
        auto r5 = sdcard::provision_sd_card(o5);
        check("SDNEW-05", "a distribution whose name cannot be placed in the order is treated as newer: no offer, no download, used as it is",
              r5.status == sdcard::ProvisionStatus::Ok && sp5.calls == 0 && downloads == 0 && read_file(fixed) == user_card && notices == 1);
        // an OLDER distribution name with a recipe greater than this jnext's counts as newer
        jtp::set_env("JNEXT_SDCARD_DISTRO_URL", url_new.c_str());
        user_card_only(); std::remove((fixed + ".newer-seen").c_str());
        write_file(fixed_distro, std::vector<uint8_t>{'s','n','-','e','m','u','l','a','t','o','r','-','2','4','.','1','1','.','z','i','p','\n'});
        write_file(recipe, std::vector<uint8_t>{'9','9','\n'});
        Spy sp3; downloads = 0;
        sdcard::ProvisionOptions o3; o3.download = zip_dl; o3.upgrade = spy_fn(sp3);
        auto r3 = sdcard::provision_sd_card(o3);
        check("SDNEW-03", "a card whose recipe is greater than this jnext's counts as newer even when its distribution is older: no offer, no download",
              r3.status == sdcard::ProvisionStatus::Ok && sp3.calls == 0 && downloads == 0 && read_file(fixed) == user_card);
        std::remove(recipe.c_str());
        std::remove((fixed + ".newer-seen").c_str());
    }
    jtp::unset_env("JNEXT_SDCARD_DISTRO_URL");

    // -- distribution_title: SpecNext's names (latest-distro page "sn-emulator-26.11a.zip", README "System/Next 26.11a")
    check("PROV-DIST-12", "the title of sn-emulator-26.11a.zip is NextZXOS 26.11a",
          sdcard::distribution_title("sn-emulator-26.11a.zip") == "NextZXOS 26.11a");
    check("PROV-DIST-12b", "26.11 and 24.11 keep their titles; a name that is not a version plus at most one lower-case letter stays as it is",
          sdcard::distribution_title("sn-emulator-26.11.zip") == "NextZXOS 26.11" &&
          sdcard::distribution_title("sn-emulator-24.11.zip") == "NextZXOS 24.11" &&
          sdcard::distribution_title("sn-emulator-26.11ab.zip") == "sn-emulator-26.11ab.zip" &&
          sdcard::distribution_title("sn-emulator-26.11A.zip") == "sn-emulator-26.11A.zip" &&
          sdcard::distribution_title("sn-emulator-a.zip") == "sn-emulator-a.zip" &&
          sdcard::distribution_title("sn-emulator-.zip") == "sn-emulator-.zip");

    // -- SER-01..03: each distribution's card has its own serial -----------------
    {
        clean();
        copy_sparse(src, raw); write_sha256_sidecar(raw, shared.sha); write_default_raw_distro(raw);   // raw == src
        sdcard::ProvisionOptions o; o.download = failing_dl; o.confirm = [](const std::string&) { return true; };
        auto r = sdcard::provision_sd_card(o);
        const uint32_t want = sdcard::volume_id_from_sha256(shared.sha);
        const uint32_t got = volume_serial(fixed, 63, 0), bak = volume_serial(fixed, 63, 6);
        check("PROV-SER-01", "the derived card's BS_VolID32 and its backup boot sector copy equal the first 4 bytes of the raw's SHA-256",
              r.status == sdcard::ProvisionStatus::Ok && want != 0 && got == want && bak == want,
              r.error + " want=" + std::to_string(want) + " got=" + std::to_string(got) + " backup=" + std::to_string(bak));
        const uint32_t first = got;
        clean();
        // the same raw again: the same serial; another raw (one boot-code byte differs): another serial
        copy_sparse(src, raw); write_sha256_sidecar(raw, shared.sha); write_default_raw_distro(raw);
        (void)sdcard::provision_sd_card(o);
        const uint32_t again = volume_serial(fixed, 63, 0);
        clean();
        copy_sparse(src, raw);
        {   // one boot-code byte differs
            std::fstream f(raw, std::ios::in | std::ios::out | std::ios::binary);
            char c = 0;
            f.seekg(0x10); f.read(&c, 1); c = static_cast<char>(c ^ 0x5A);
            f.seekp(0x10); f.write(&c, 1);
        }
        write_sha256_sidecar(raw, sdcard::sha256_file(raw)); write_default_raw_distro(raw);
        (void)sdcard::provision_sd_card(o);
        const uint32_t different = volume_serial(fixed, 63, 0);
        check("PROV-SER-02", "the same raw gives the same serial twice; a different raw gives a different one",
              first == again && different != first && different == sdcard::volume_id_from_sha256(sdcard::sha256_file(raw)),
              std::to_string(first) + " " + std::to_string(again) + " " + std::to_string(different));
        clean();
    }
    {
        // 03: --sdcard-download-force re-derives with the serial of the raw it downloaded
        user_card_only(); downloads = 0;
        sdcard::ProvisionOptions o; o.download = zip_dl; o.force_download = true; o.auto_confirm = true;
        auto r = sdcard::provision_sd_card(o);
        check("PROV-SER-03", "--sdcard-download-force replaces the card and gives it the downloaded raw's serial",
              r.status == sdcard::ProvisionStatus::Ok && downloads == 1 &&
              volume_serial(fixed, 63, 0) == sdcard::volume_id_from_sha256(sdcard::sha256_file(raw)) &&
              volume_serial(fixed, 63, 0) != 0, r.error);
        clean();
    }
    jtp::unset_env("JNEXT_CONFIG_DIR");
}


// GH #497 - retry with exponential backoff. The "server" is a stub DownloadFn; the clock is a recording
// SleepFn, so no row waits. Oracle: the issue's "up to 3 times, exponential backoff" (2, 4, 8 s).
void test_retry_rows() {
    const std::string cfg = g_tmpdir + "/retry";
    jtp::set_env("JNEXT_CONFIG_DIR", cfg.c_str());
    jtp::make_dir(cfg.c_str());
    jtp::make_dir((cfg + "/sdcard").c_str());
    const std::string dir = sdcard::default_sdcard_dir();
    const std::string raw = sdcard::default_sdcard_raw_image_path();
    const std::string fixed = sdcard::default_sdcard_image_path();
    const std::string zip = dir + "/sn-emulator.zip";
    auto clean = [&] {
        for (const std::string& f : {raw, raw + ".sha256", raw + sdcard::kDistroSuffix, fixed,
                                     fixed + sdcard::kDistroSuffix, fixed + sdcard::kFixedImageRecipeSuffix,
                                     zip})
            std::remove(f.c_str());
        sdcard::discard_partial(zip);
    };
    const SharedSrc& shared = shared_src();
    const std::string& good_zip = shared.zip;
    const std::string& serr = shared.err;
    const bool src_ok = shared.ok;
    check("PROV-RETRY-01", "the offline fixtures (a FAT32 source image and its zip) are built", src_ok, serr);
    if (!src_ok) { jtp::unset_env("JNEXT_CONFIG_DIR"); return; }
    jtp::unset_env("JNEXT_SDCARD_RETRY_BACKOFF_MS");   // the real 2 s base for these rows

    std::vector<unsigned> waits;
    int calls = 0;
    auto good = [&](const std::string& dst) {
        std::error_code ec;
        std::filesystem::copy_file(good_zip, dst, std::filesystem::copy_options::overwrite_existing, ec);
        return !ec;
    };
    // a download that fails `n_bad` times (kind: "net" = transport error, "body" = a 12 KB page that is no
    // zip), then serves the zip
    auto server = [&](int n_bad, const char* kind) {
        return [&, n_bad, kind](const std::string&, const std::string& dst, const sdcard::ProgressFn&, std::string& err) {
            ++calls;
            if (calls <= n_bad) {
                if (std::string(kind) == "net") { err = "stub: no network"; return false; }
                write_file(dst, std::vector<uint8_t>(12288, '<'));
                return true;
            }
            return good(dst);
        };
    };
    auto run = [&](sdcard::DownloadFn dl, int retries = 3) {
        clean(); calls = 0; waits.clear();
        sdcard::ProvisionOptions o;
        o.auto_confirm = true;
        o.download = dl;
        o.retries = retries;
        o.sleep = [&](unsigned ms, const std::string&) { waits.push_back(ms); };
        o.sandbox_marker = tp("no-such-flatpak-info-retry");
        return sdcard::provision_sd_card(o);
    };
    const std::vector<unsigned> w2 = {2000, 4000}, w3 = {2000, 4000, 8000};

    {   // 02: fails twice, succeeds on the third attempt
        const auto r = run(server(2, "net"));
        check("PROV-RETRY-02", "a download that fails twice then works succeeds on the 3rd attempt after waits of 2 s and 4 s",
              r.status == sdcard::ProvisionStatus::Ok && calls == 3 && waits == w2, r.error);
    }
    {   // 03: a wrong body (no zip) counts as a failed attempt; the 2nd attempt works
        const auto r = run(server(1, "body"));
        check("PROV-RETRY-03", "a 12 KB body that is no zip counts as a failed attempt and is fetched again after 2 s",
              r.status == sdcard::ProvisionStatus::Ok && calls == 2 && waits == std::vector<unsigned>{2000}, r.error);
    }
    {   // 04: gives up after 1 + 3 attempts with the LAST error, nothing left behind
        const auto r = run(server(99, "net"));
        check("PROV-RETRY-04", "a download that always fails stops after 4 attempts (waits 2 s, 4 s, 8 s) and reports the error",
              r.status == sdcard::ProvisionStatus::Failed && calls == 4 && waits == w3 &&
              r.error.find("download failed: stub: no network") == 0, r.error);
        const auto rb = run(server(99, "body"));
        check("PROV-RETRY-05", "a body that never unzips stops after 4 attempts with 'unzip failed' and no zip or raw left",
              rb.status == sdcard::ProvisionStatus::Failed && calls == 4 && waits == w3 &&
              rb.error.find("unzip failed") == 0 && !file_exists(zip) && !file_exists(raw), rb.error);
    }
    {   // 06: a partial kept by a failed attempt is still there for the next one (resume, GH #358)
        bool saw_partial = false;
        const auto r = run([&](const std::string& url, const std::string& dst, const sdcard::ProgressFn&, std::string& err) {
            ++calls;
            if (calls == 1) {
                write_file(sdcard::partial_path(dst), std::vector<uint8_t>(1000, 'p'));
                sdcard::ResumeInfo ri;
                ri.url = url; ri.validator_kind = "etag"; ri.validator = "\"v1\""; ri.total = 5000;
                sdcard::write_resume_info(dst, ri);
                err = "stub: connection lost";
                return false;
            }
            uint64_t have = 0, total = 0;
            saw_partial = sdcard::resumable_partial(dst, url, have, total) && have == 1000 && total == 5000;
            sdcard::discard_partial(dst);
            return good(dst);
        });
        check("PROV-RETRY-06", "the partial a failed attempt left is intact and resumable when the retry starts",
              r.status == sdcard::ProvisionStatus::Ok && calls == 2 && saw_partial, r.error);
    }
    {   // 07: a cancel is final
        const auto r = run([&](const std::string&, const std::string&, const sdcard::ProgressFn&, std::string& err) {
            ++calls; err = "cancelled by user"; return false;
        });
        check("PROV-RETRY-07", "a user cancel is not retried: one attempt, no wait",
              r.status == sdcard::ProvisionStatus::Failed && calls == 1 && waits.empty(), r.error);
    }
    {   // 08: retries = 0 is the old behaviour
        const auto r = run(server(99, "net"), 0);
        check("PROV-RETRY-08", "with retries = 0 a failing download is attempted once, no wait",
              r.status == sdcard::ProvisionStatus::Failed && calls == 1 && waits.empty(), r.error);
    }
    {   // 09: the first-wait seam
        jtp::set_env("JNEXT_SDCARD_RETRY_BACKOFF_MS", "5");
        (void)run(server(99, "net"));
        jtp::unset_env("JNEXT_SDCARD_RETRY_BACKOFF_MS");   // rows 10-12 want the real 2 s base
        check("PROV-RETRY-09", "$JNEXT_SDCARD_RETRY_BACKOFF_MS sets the first wait; each later one doubles it",
              waits == std::vector<unsigned>({5, 10, 20}));
    }
    {   // 10: nothing set but the seams: the DEFAULT is 3 retries
        clean(); calls = 0; waits.clear();
        sdcard::ProvisionOptions o;   // retries NOT assigned
        o.auto_confirm = true;
        o.download = server(99, "net");
        o.sleep = [&](unsigned ms, const std::string&) { waits.push_back(ms); };
        o.sandbox_marker = tp("no-such-flatpak-info-retry");
        (void)sdcard::provision_sd_card(o);
        check("PROV-RETRY-10", "default-constructed ProvisionOptions retry 3 times: 4 attempts, waits 2 s, 4 s, 8 s",
              calls == 4 && waits == w3);
    }
    {   // 11: attempts that fail DIFFERENTLY: the error reported is the last one's
        const auto r = run([&](const std::string&, const std::string& dst, const sdcard::ProgressFn&, std::string& err) {
            ++calls;
            if (calls == 1) { err = "stub: first no network"; return false; }
            write_file(dst, std::vector<uint8_t>(12288, '<'));   // later attempts: a body that is no zip
            return true;
        });
        check("PROV-RETRY-11", "when the attempts fail differently the error reported is the LAST attempt's, not the first's",
              r.status == sdcard::ProvisionStatus::Failed && calls == 4 && r.error.find("unzip failed") == 0 &&
              r.error.find("first no network") == std::string::npos, r.error);
        const auto r2 = run([&](const std::string&, const std::string& dst, const sdcard::ProgressFn&, std::string& err) {
            ++calls;
            if (calls == 1) { write_file(dst, std::vector<uint8_t>(12288, '<')); return true; }
            err = "stub: last no network"; return false;
        });
        check("PROV-RETRY-11b", "and the other way round: a transport error last replaces an unzip failure first",
              r2.status == sdcard::ProvisionStatus::Failed && calls == 4 &&
              r2.error.find("download failed: stub: last no network") == 0, r2.error);
    }
    {   // 12: the terminal says so, on stderr (the man page's promise)
        const std::string cap = tp("retry-stderr.txt");
        std::fflush(stderr);
        const int saved = dup(2);
        const int fd = open(cap.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        dup2(fd, 2); close(fd);
        (void)run(server(2, "net"));
        std::fflush(stderr);
        dup2(saved, 2); close(saved);
        const std::string text = slurp_text(cap);
        check("PROV-RETRY-12", "each retry is noted on stderr: 'Retry 1 of 3 in 2 s' then 'Retry 2 of 3 in 4 s', with the reason",
              text.find("\nRetry 1 of 3 in 2 s...\n") != std::string::npos &&   // the terminal line, not the log record's copy
              text.find("\nRetry 2 of 3 in 4 s...\n") != std::string::npos &&
              text.find("Retry 3 of 3") == std::string::npos && text.find("stub: no network") != std::string::npos, text);
    }
    {   // 13-20: an HTTP 4xx answer is a refusal, asking again only delays it (RFC 9110 15.5); 408, 429 and 5xx are transient
        auto http = [&](long status) {
            return [&, status](const std::string&, const std::string&, const sdcard::ProgressFn&, std::string& err) {
                ++calls;
                err = sdcard::http_status_reason(status);
                return false;
            };
        };
        const auto r404 = run(http(404));
        check("PROV-RETRY-13", "an HTTP 404 answer is a permanent refusal: one attempt, no wait, the 404 reported",
              r404.status == sdcard::ProvisionStatus::Failed && calls == 1 && waits.empty() &&
              r404.error.find("(HTTP 404)") != std::string::npos, r404.error);
        const auto r503 = run(http(503));
        check("PROV-RETRY-14", "an HTTP 503 answer is transient: 4 attempts, waits 2 s, 4 s, 8 s",
              r503.status == sdcard::ProvisionStatus::Failed && calls == 4 && waits == w3 &&
              r503.error.find("(HTTP 503)") != std::string::npos, r503.error);
        const auto r429 = run(http(429));
        check("PROV-RETRY-15", "an HTTP 429 answer is transient: 4 attempts, waits 2 s, 4 s, 8 s",
              r429.status == sdcard::ProvisionStatus::Failed && calls == 4 && waits == w3 &&
              r429.error.find("(HTTP 429)") != std::string::npos, r429.error);
        const auto r206 = run([&](const std::string&, const std::string&, const sdcard::ProgressFn&, std::string& err) {
            ++calls; err = "unexpected partial content (HTTP 206)"; return false; });
        check("PROV-RETRY-17", "the 'unexpected partial content (HTTP 206)' failure is not a refusal: 4 attempts, waits 2 s, 4 s, 8 s",
              r206.status == sdcard::ProvisionStatus::Failed && calls == 4 && waits == w3, r206.error);
        const auto r400 = run(http(400));
        check("PROV-RETRY-18", "an HTTP 400 answer (the lowest 4xx) is permanent: one attempt, no wait",
              r400.status == sdcard::ProvisionStatus::Failed && calls == 1 && waits.empty() &&
              r400.error.find("(HTTP 400)") != std::string::npos, r400.error);
        const auto r500 = run(http(500));
        check("PROV-RETRY-19", "an HTTP 500 answer (the lowest 5xx) is transient: 4 attempts, waits 2 s, 4 s, 8 s",
              r500.status == sdcard::ProvisionStatus::Failed && calls == 4 && waits == w3 &&
              r500.error.find("(HTTP 500)") != std::string::npos, r500.error);
        const auto r499 = run(http(499));
        check("PROV-RETRY-20", "an HTTP 499 answer (the highest 4xx) is permanent: one attempt, no wait",
              r499.status == sdcard::ProvisionStatus::Failed && calls == 1 && waits.empty() &&
              r499.error.find("(HTTP 499)") != std::string::npos, r499.error);
        const auto r408 = run(http(408));
        check("PROV-RETRY-16", "an HTTP 408 answer is transient: 4 attempts, waits 2 s, 4 s, 8 s",
              r408.status == sdcard::ProvisionStatus::Failed && calls == 4 && waits == w3 &&
              r408.error.find("(HTTP 408)") != std::string::npos, r408.error);
    }
    jtp::set_env("JNEXT_SDCARD_RETRY_BACKOFF_MS", "0");   // back to the suite's no-wait setting
    clean();
    jtp::unset_env("JNEXT_CONFIG_DIR");
}


// GH #579: .mmc is a known SD-card image extension everywhere .img is. Oracle: the owner's request on the issue;
// the consumers are the zip extraction (program_archive_test ZIPL-40/41), the three "Disk Images" open-file
// filters (which build their text from kDiskImageFilterPatterns) and the --sdcard help (CLI-MMC-01).
void test_extension_rows() {
    check("SDEXT-01", "has_image_extension accepts .img and .mmc in any case and nothing else (not a bare 'mmc', .mmcx, .img.bak, .zip, .nex)",
          sdcard::has_image_extension("a.img") && sdcard::has_image_extension("A.IMG") && sdcard::has_image_extension("dir/Card.Mmc") &&
          sdcard::has_image_extension("x.mmc") && sdcard::has_image_extension("C:\\cards\\x.MMC") &&
          !sdcard::has_image_extension("mmc") && !sdcard::has_image_extension("x.mmcx") && !sdcard::has_image_extension("x.img.bak") &&
          !sdcard::has_image_extension("x.zip") && !sdcard::has_image_extension("x.nex") && !sdcard::has_image_extension(""));
    const std::string f = sdcard::kDiskImageFilterPatterns;
    check("SDEXT-02", "the open-file filter patterns list *.img and *.mmc, and still the *.bin and *.raw the dialogs always offered",
          f == "*.img *.mmc *.bin *.raw");
}

// GH #579: the default card is jnext-sdcard.img; a card an earlier jnext named cspect-next-1gb-fixed.img keeps
// its name and is used when the new name does not exist. Oracle (the owner's rule, recorded in
// sdcard_provisioner.h): every function that opens or manages a card resolves its name through card_name_in
// (new name if it exists, else old, else new); every download or provisioning writes the new name only;
// nothing renames, moves or deletes an existing old-name card. Each row runs in its own config directory under
// the fake HOME, with a download seam that counts and a confirm seam that counts. (The IDs SDREN-01..16 of an
// earlier design that RENAMED the card are retired, never reused.)
void test_name_rows() {
    namespace fs = std::filesystem;
    const std::string cfg = g_tmpdir + "/nm";
    jtp::set_env("JNEXT_CONFIG_DIR", cfg.c_str());
    const std::string dir = sdcard::default_sdcard_dir();
    const std::string newn = sdcard::kFixedImageFileName, oldn = sdcard::kLegacyFixedImageFileName;
    const std::string cur_distro = sdcard::distribution_of_url(sdcard::kDistroUrl);
    jtp::unset_env("JNEXT_SDCARD_DISTRO_URL");
    const SharedSrc& shared = shared_src();

    int downloads = 0, confirms = 0;
    auto zip_dl = [&](const std::string&, const std::string& dst, const sdcard::ProgressFn&, std::string&) {
        ++downloads; std::error_code ec;
        fs::copy_file(shared.zip, dst, fs::copy_options::overwrite_existing, ec);
        return !ec; };
    auto no_dl = [&](const std::string&, const std::string&, const sdcard::ProgressFn&, std::string& err) {
        ++downloads; err = "stub: a download must not happen"; return false; };
    auto opts = [&](bool real_download) {
        sdcard::ProvisionOptions o;
        o.download = real_download ? sdcard::DownloadFn(zip_dl) : sdcard::DownloadFn(no_dl);
        o.confirm = [&](const std::string&) { ++confirms; return false; };
        o.upgrade = [&](const std::string&, const std::string&, const std::string&, bool) {
            ++confirms; return sdcard::UpgradeChoice::Keep; };
        return o;
    };
    auto wipe = [&]() { std::error_code ec; fs::remove_all(cfg, ec); fs::create_directories(dir, ec); downloads = confirms = 0; };
    auto put = [&](const std::string& path, const std::string& text) {
        std::ofstream f(path, std::ios::binary | std::ios::trunc); f << text; };
    auto gone = [&](const std::string& path) {
        std::error_code ec; return fs::symlink_status(path, ec).type() == fs::file_type::not_found; };
    // The directory listing with every file's size and mtime: "nothing renamed, moved or deleted".
    auto listing = [&](const std::string& d) {
        std::vector<std::string> v; std::error_code ec;
        for (const auto& e : fs::recursive_directory_iterator(d, fs::directory_options::skip_permission_denied, ec)) {
            const std::string n = e.path().string();
            if (n.find("/locks") != std::string::npos) continue;
            v.push_back(n + ":" + (e.is_regular_file(ec) ? std::to_string(e.file_size(ec)) + ":" +
                                   std::to_string(static_cast<long long>(e.last_write_time(ec).time_since_epoch().count())) : std::string("d")));
        }
        std::sort(v.begin(), v.end());
        std::string out; for (const auto& x : v) out += x + "\n";
        return out;
    };
    auto card_set = [&](const std::string& name, const std::string& bytes) {
        put(dir + "/" + name, bytes);
        put(dir + "/" + name + ".distro", cur_distro + "\n");
        put(dir + "/" + name + ".recipe", "3\n");
    };
    const std::string old_bytes = "THE-OLD-NAMED-CARD";

    // 01: nothing there: the new name, and nothing is created by asking.
    {
        wipe();
        std::error_code ec;
        check("SDNAME-01", "an empty directory: the card is dir/jnext-sdcard.img, resolving creates nothing",
              sdcard::card_name_in(dir) == newn && sdcard::default_sdcard_image_path() == dir + "/" + newn &&
              sdcard::default_sdcard_new_image_path() == dir + "/" + newn && fs::is_empty(dir, ec));
    }
    // 02: old only: used under its name; nothing renamed, moved, deleted or rewritten; no download, no question.
    {
        wipe(); card_set(oldn, old_bytes);
        put(dir + "/" + oldn + ".distro-declined", "sn-emulator-99.99.zip\n");
        const std::string before = listing(dir), dig = sdcard::sha256_file(dir + "/" + oldn);
        const sdcard::ProvisionResult r = sdcard::provision_sd_card(opts(false));
        check("SDNAME-02", "a card with the old name only is used under that name: Ok on the old path, the directory (names, sizes, mtimes) "
              "unchanged, no jnext-sdcard.img appears, no download, no question",
              r.status == sdcard::ProvisionStatus::Ok && r.path == dir + "/" + oldn && sdcard::card_name_in(dir) == oldn &&
              sdcard::default_sdcard_image_path() == dir + "/" + oldn && listing(dir) == before &&
              sdcard::sha256_file(dir + "/" + oldn) == dig && gone(dir + "/" + newn) && downloads == 0 && confirms == 0, r.error);
    }
    // 03: new only.
    {
        wipe(); card_set(newn, "THE-NEW-CARD");
        const std::string before = listing(dir);
        const sdcard::ProvisionResult r = sdcard::provision_sd_card(opts(false));
        check("SDNAME-03", "a card with the new name only is used: Ok on the new path, nothing changed, nothing at the old name",
              r.status == sdcard::ProvisionStatus::Ok && r.path == dir + "/" + newn && listing(dir) == before && gone(dir + "/" + oldn) &&
              downloads == 0 && confirms == 0, r.error);
    }
    // 04: both, different cards: the new one wins and the old one is left exactly as it is.
    {
        wipe(); card_set(oldn, old_bytes); card_set(newn, "THE-NEW-CARD");
        const std::string before = listing(dir);
        const sdcard::ProvisionResult r = sdcard::provision_sd_card(opts(false));
        check("SDNAME-04", "both names present: the new one is used, every file of both is unchanged, no download, no question",
              r.status == sdcard::ProvisionStatus::Ok && r.path == dir + "/" + newn && listing(dir) == before &&
              slurp_text(dir + "/" + oldn) == old_bytes && slurp_text(dir + "/" + newn) == "THE-NEW-CARD" && downloads == 0 && confirms == 0, r.error);
    }
    // 04b: both names are hard links of one card (the test master on a host that kept both): nothing deleted.
    {
        wipe(); card_set(newn, "MASTER");
        std::error_code ec;
        for (const std::string& x : {std::string(), std::string(".distro"), std::string(".recipe")})
            fs::create_hard_link(dir + "/" + newn + x, dir + "/" + oldn + x, ec);
        const std::string before = listing(dir);
        const sdcard::ProvisionResult r = sdcard::provision_sd_card(opts(false));
        check("SDNAME-04b", "both names hard links of one card: the new one is used, nothing is deleted, rewritten or re-downloaded",
              !ec && r.status == sdcard::ProvisionStatus::Ok && r.path == dir + "/" + newn && fs::hard_link_count(dir + "/" + newn, ec) == 2 &&
              listing(dir) == before && slurp_text(dir + "/" + oldn) == "MASTER" && downloads == 0 && confirms == 0, r.error);
    }
    // 05: neither: a download creates the NEW name only.
    {
        wipe();
        if (!shared.ok) {
            check("SDNAME-05", "neither name: a provisioning creates the card under the new name only", false, shared.err);
        } else {
            sdcard::ProvisionOptions o = opts(true); o.auto_confirm = true;
            const sdcard::ProvisionResult r = sdcard::provision_sd_card(o);
            check("SDNAME-05", "neither name: a provisioning downloads once and creates the card under the new name only",
                  r.status == sdcard::ProvisionStatus::Ok && r.path == dir + "/" + newn && fs::is_regular_file(dir + "/" + newn) &&
                  fs::is_regular_file(dir + "/" + newn + ".distro") && gone(dir + "/" + oldn) && downloads == 1, r.error);
        }
    }
    // 06: --sdcard-download-force beside an old-named card: the new name is created, the old card is untouched.
    {
        wipe(); card_set(oldn, old_bytes);
        std::vector<std::string> keep;
        const std::string dig = sdcard::sha256_file(dir + "/" + oldn);
        if (!shared.ok) {
            check("SDNAME-06", "--sdcard-download-force beside an old-named card creates the new name and leaves the old card as it is", false, shared.err);
        } else {
            sdcard::ProvisionOptions o = opts(true); o.force_download = true; o.auto_confirm = true;
            const sdcard::ProvisionResult r = sdcard::provision_sd_card(o);
            check("SDNAME-06", "--sdcard-download-force beside an old-named card creates the new name and leaves the old card and its sidecars as they are",
                  r.status == sdcard::ProvisionStatus::Ok && r.path == dir + "/" + newn && fs::is_regular_file(dir + "/" + newn) &&
                  sdcard::sha256_file(dir + "/" + oldn) == dig && slurp_text(dir + "/" + oldn + ".distro") == cur_distro + "\n" &&
                  slurp_text(dir + "/" + oldn + ".recipe") == "3\n" && downloads == 1, r.error);
        }
    }
    // 07/08: an accepted upgrade of an old-named card installs the NEW name; the old set goes to previous/ under
    // its own name; the set machinery (status, go back) finds both through card_name_in; go back restores the old.
    {
        wipe(); card_set(oldn, old_bytes);
        put(dir + "/" + oldn + ".distro", "sn-emulator-23.01.zip\n");
        put(dir + "/" + sdcard::kImageFileName, "oldraw");
        if (!shared.ok) {
            check("SDNAME-07", "an accepted upgrade of an old-named card installs the new name and keeps the old set as the backup under its own name", false, shared.err);
            check("SDNAME-08", "go back from that backup restores the old-named card and the set machinery resolves it", false, shared.err);
        } else {
            jtp::set_env("JNEXT_SDCARD_DISTRO_URL", "http://127.0.0.1:1/sn-emulator-99.99.zip");
            sdcard::ProvisionOptions o = opts(true);
            o.upgrade = [&](const std::string&, const std::string&, const std::string&, bool) { return sdcard::UpgradeChoice::Replace; };
            const sdcard::ProvisionResult r = sdcard::provision_sd_card(o);
            const sdcard::backup::Status st = sdcard::backup::card_set_status(dir, "sn-emulator-99.99.zip", false);
            check("SDNAME-07", "an accepted upgrade of an old-named card installs the new name and keeps the old set as the backup under its own name (status sees it)",
                  r.status == sdcard::ProvisionStatus::Ok && r.path == dir + "/" + newn && fs::is_regular_file(dir + "/" + newn) &&
                  slurp_text(dir + "/previous/" + oldn) == old_bytes && gone(dir + "/" + oldn) && st.backup && st.backup_distro == "sn-emulator-23.01.zip" &&
                  st.card_present && slurp_text(dir + "/" + newn + ".distro") == "sn-emulator-99.99.zip\n" &&
                  sdcard::upgrade::backup_distribution(dir) == "sn-emulator-23.01.zip", r.error + r.warning + " path=" + r.path + " new=" + std::to_string(fs::is_regular_file(dir + "/" + newn)) +
                  " prev_old=" + slurp_text(dir + "/previous/" + oldn) + " old_gone=" + std::to_string(gone(dir + "/" + oldn)) +
                  " backup=" + std::to_string(st.backup) + " present=" + std::to_string(st.card_present) +
                  " distro=" + slurp_text(dir + "/" + newn + ".distro") + " bdist=" + sdcard::upgrade::backup_distribution(dir));
            std::string err;
            const sdcard::backup::Result gb = sdcard::backup::go_back(dir, err);
            const sdcard::backup::Status st2 = sdcard::backup::card_set_status(dir, "sn-emulator-99.99.zip", false);
            check("SDNAME-08", "go back restores the old-named card as the current one (resolved by name, nothing at the new name) and the new card becomes the backup",
                  gb == sdcard::backup::Result::Ok && sdcard::card_name_in(dir) == oldn && slurp_text(dir + "/" + oldn) == old_bytes &&
                  gone(dir + "/" + newn) && fs::is_regular_file(dir + "/previous/" + newn) && st2.card_present && st2.backup, err);
            check("SDNAME-11", "go back to an old-named card records the distribution just left as <old name>.distro-declined (what the provisioner reads), and none under the new name",
                  slurp_text(dir + "/" + oldn + ".distro-declined") == "sn-emulator-99.99.zip\n" && gone(dir + "/" + newn + ".distro-declined"),
                  slurp_text(dir + "/" + oldn + ".distro-declined"));
            jtp::unset_env("JNEXT_SDCARD_DISTRO_URL");
        }
    }
    // 09: an interrupted upgrade of an old-named card (stopped after step 1, the old set in previous.new/ under
    // its name) is finished by the next start: the new card has the new name, the backup keeps the old one.
    {
        wipe(); card_set(oldn, old_bytes);
        put(dir + "/" + oldn + ".distro", "sn-emulator-23.01.zip\n");
        put(dir + "/" + sdcard::kImageFileName, "oldraw");
        if (!shared.ok) {
            check("SDNAME-09", "an interrupted upgrade of an old-named card is finished with the new name for the new card and the old name in the backup", false, shared.err);
        } else {
            jtp::set_env("JNEXT_SDCARD_DISTRO_URL", "http://127.0.0.1:1/sn-emulator-99.99.zip");
            sdcard::ProvisionOptions o = opts(true);
            o.upgrade = [&](const std::string&, const std::string&, const std::string&, bool) { return sdcard::UpgradeChoice::Replace; };
            sdcard::upgrade::g_fail_switch_step_for_test = 2;
            (void)sdcard::provision_sd_card(o);
            sdcard::upgrade::g_fail_switch_step_for_test = 0;
            const bool marker = fs::exists(dir + "/upgrade-work/SWITCHING");
            const sdcard::ProvisionResult r = sdcard::provision_sd_card(o);
            check("SDNAME-09", "an interrupted upgrade of an old-named card is finished by the next start: the new card has the new name, the backup keeps the old one",
                  marker && r.status == sdcard::ProvisionStatus::Ok && r.path == dir + "/" + newn &&
                  slurp_text(dir + "/previous/" + oldn) == old_bytes && gone(dir + "/" + oldn) &&
                  slurp_text(dir + "/" + newn + ".distro") == "sn-emulator-99.99.zip\n", r.error + " marker=" + std::to_string(marker));
            jtp::unset_env("JNEXT_SDCARD_DISTRO_URL");
        }
    }
    // 09b: the same interruption BEFORE the old card moved (step 1): recovery finishes the switch first, and only then
    // is the card's name resolved, so the run neither derives a new card under the old name nor loses the old one
    {
        wipe(); card_set(oldn, old_bytes);
        put(dir + "/" + oldn + ".distro", "sn-emulator-23.01.zip\n");
        put(dir + "/" + sdcard::kImageFileName, "oldraw");
        if (!shared.ok) {
            check("SDNAME-09b", "an upgrade of an old-named card interrupted at step 1 is finished first: the new card has the new name, the backup keeps the old one, no old-named card is made", false, shared.err);
        } else {
            jtp::set_env("JNEXT_SDCARD_DISTRO_URL", "http://127.0.0.1:1/sn-emulator-99.99.zip");
            sdcard::ProvisionOptions o = opts(true);
            o.upgrade = [&](const std::string&, const std::string&, const std::string&, bool) { return sdcard::UpgradeChoice::Replace; };
            sdcard::upgrade::g_fail_switch_step_for_test = 1;
            (void)sdcard::provision_sd_card(o);
            sdcard::upgrade::g_fail_switch_step_for_test = 0;
            const bool marker = fs::exists(dir + "/upgrade-work/SWITCHING");
            const int dl0 = downloads;
            const sdcard::ProvisionResult r = sdcard::provision_sd_card(o);
            check("SDNAME-09b", "an upgrade of an old-named card interrupted at step 1 is finished first: the new card has the new name, the backup keeps the old one, no old-named card is made, no second download",
                  marker && r.status == sdcard::ProvisionStatus::Ok && r.path == dir + "/" + newn &&
                  slurp_text(dir + "/previous/" + oldn) == old_bytes && gone(dir + "/" + oldn) && downloads == dl0 &&
                  slurp_text(dir + "/" + newn + ".distro") == "sn-emulator-99.99.zip\n", r.error + " marker=" + std::to_string(marker));
            jtp::unset_env("JNEXT_SDCARD_DISTRO_URL");
        }
    }
    // 10: a go back from a new-named card to an old-named backup, interrupted after its step 1: the next start finishes
    // it and uses the restored OLD-named card: it makes no new-named card, asks for no download, offers nothing
    {
        wipe(); card_set(newn, "THE-NEW-CARD");
        fs::create_directories(dir + "/previous");
        put(dir + "/previous/" + oldn, old_bytes);
        put(dir + "/previous/" + oldn + ".distro", "sn-emulator-23.01.zip\n");
        sdcard::backup::g_fail_step_for_test = 2;
        std::string gerr;
        (void)sdcard::backup::go_back(dir, gerr);
        sdcard::backup::g_fail_step_for_test = 0;
        const bool marker = fs::exists(dir + "/go-back-work");
        const sdcard::ProvisionResult r = sdcard::provision_sd_card(opts(false));
        check("SDNAME-10", "a go back to an old-named backup interrupted after step 1 is finished by the next start: the old-named card is in use, no new-named card is made, no download, no question; the card that was in use is the backup",
              marker && r.status == sdcard::ProvisionStatus::Ok && r.path == dir + "/" + oldn && slurp_text(dir + "/" + oldn) == old_bytes &&
              gone(dir + "/" + newn) && slurp_text(dir + "/previous/" + newn) == "THE-NEW-CARD" && downloads == 0 && confirms == 0,
              r.error + " marker=" + std::to_string(marker));
    }
    // 12: a go back from an OLD-named current card to an old-named backup (the state of every v1.4.x upgrader):
    // the cards swap under their own names and the distribution just left is declined under the current name
    {
        wipe(); card_set(oldn, "CURRENT-OLD");
        fs::create_directories(dir + "/previous");
        put(dir + "/" + oldn + ".distro", "sn-emulator-99.98.zip\n");
        put(dir + "/previous/" + oldn, "BACKUP-OLD");
        put(dir + "/previous/" + oldn + ".distro", "sn-emulator-23.01.zip\n");
        std::string gerr;
        const sdcard::backup::Result gb = sdcard::backup::go_back(dir, gerr);
        check("SDNAME-12", "go back from an old-named card to an old-named backup swaps them under their own names, declines the distribution left under the old name, and makes no new-named file",
              gb == sdcard::backup::Result::Ok && slurp_text(dir + "/" + oldn) == "BACKUP-OLD" && slurp_text(dir + "/previous/" + oldn) == "CURRENT-OLD" &&
              slurp_text(dir + "/" + oldn + ".distro") == "sn-emulator-23.01.zip\n" &&
              slurp_text(dir + "/" + oldn + ".distro-declined") == "sn-emulator-99.98.zip\n" &&
              gone(dir + "/" + newn) && gone(dir + "/previous/" + newn) && gone(dir + "/" + newn + ".distro-declined"), gerr);
    }
    // 13: a writes file bound to the card in an OLD-named backup belongs to the backup (the --sdcard-writes refusal says "go back")
    {
        wipe(); card_set(newn, "THE-NEW-CARD");
        fs::create_directories(dir + "/previous");
        put(dir + "/previous/" + oldn, std::string(4096, 'x'));
        const std::string pc = dir + "/previous/" + oldn, wf = cfg + "/user.jsdw";
        sd_write_journal::Binding b; std::error_code ec;
        b.bytes = fs::file_size(pc, ec);
        b.mtime = static_cast<int64_t>(fs::last_write_time(pc, ec).time_since_epoch().count());
        std::string jwhy;
        const bool bound = sd_write_journal::bind(pc, wf, b, true, jwhy);
        if (bound) { uint8_t sec[sd_write_journal::kSectorBytes]; std::memset(sec, 0x5A, sizeof sec); sd_write_journal::for_image(pc)->commit(9, sec); }
        sd_write_journal::forget_image(pc);
        check("SDNAME-13", "a writes file bound to the card of an old-named backup belongs to the backup; a file that does not exist does not",
              bound && sdcard::upgrade::file_belongs_to_backup(dir, wf) && !sdcard::upgrade::file_belongs_to_backup(dir, cfg + "/none.jsdw"), jwhy);
    }
    jtp::unset_env("JNEXT_CONFIG_DIR");
}

int main() {
    // Isolated HOME so path/default-location tests are hermetic.
    g_tmpdir = jtp::make_temp_dir("jnext_prov_");
    if (g_tmpdir.empty()) { std::printf("cannot mkdtemp\n"); return 1; }
    jtp::set_env("HOME", g_tmpdir.c_str());
    // GH #497: a failing download is retried with a wait; no row waits (the retry rows set their own).
    jtp::set_env("JNEXT_SDCARD_RETRY_BACKOFF_MS", "0");

    // -- PROV-FILEURL-01: a local zip as the distribution address (CI's cached zip; WinHTTP has no file://) --
    {
        const std::string src = g_tmpdir + "/fileurl-src.zip", dst = g_tmpdir + "/fileurl-dst.zip";
        { std::ofstream o(src, std::ios::binary); o << "local distribution bytes"; }
#ifdef _WIN32
        std::string fp = src;
        std::replace(fp.begin(), fp.end(), '\\', '/');
        const std::string url = (fp[0] == '/' ? "file:///Z:" : "file:///") + fp;   // a Unix path seen from wine, else C:/..
#else
        const std::string url = "file://" + src;
#endif
        std::string err;
        const bool ok = sdcard::default_http_download(url, dst, {}, err);
        check("PROV-FILEURL-01", "default_http_download reads a file:// address: dest gets the file's bytes",
              ok && slurp_text(dst) == "local distribution bytes", "ok=" + std::to_string(ok) + " err=" + err);
    }

    // -- PROV-FILEURL-02/03: a file:// address that cannot be served is a failure with a reason, never a success --
    {
        const std::string src = g_tmpdir + "/fileurl-src2.zip";
        { std::ofstream o(src, std::ios::binary); o << "bytes"; }
        const std::string missing = g_tmpdir + "/fileurl-missing.zip", bad_dst = g_tmpdir + "/no-such-dir/dst.zip";
        auto url_of = [](std::string p) {
#ifdef _WIN32
            std::replace(p.begin(), p.end(), '\\', '/');
            return std::string(p[0] == '/' ? "file:///Z:" : "file:///") + p;
#else
            return "file://" + p;
#endif
        };
        std::string e1, e2;
        const std::string d1 = g_tmpdir + "/fileurl-dst-missing.zip";
        const bool ok1 = sdcard::default_http_download(url_of(missing), d1, {}, e1);
        check("PROV-FILEURL-02", "a file:// address naming a missing file fails with a reason and writes nothing",
              !ok1 && !e1.empty() && !std::filesystem::exists(d1), "ok=" + std::to_string(ok1) + " err=" + e1);
        const bool ok2 = sdcard::default_http_download(url_of(src), bad_dst, {}, e2);
        check("PROV-FILEURL-03", "a file:// source that exists but cannot be copied to dest fails with a reason, never a success",
              !ok2 && !e2.empty() && !std::filesystem::exists(bad_dst), "ok=" + std::to_string(ok2) + " err=" + e2);
    }

    // -- PROV-PATH-01 --
    {
        const std::string dir   = sdcard::default_sdcard_dir();
        const std::string fixed = sdcard::default_sdcard_image_path();
        const std::string raw   = sdcard::default_sdcard_raw_image_path();
        check("PROV-PATH-01", "default dir == $HOME/.jnext/sdcard",
              dir == g_tmpdir + "/.jnext/sdcard", dir);
        check("PROV-PATH-01b", "default (used) image == dir/jnext-sdcard.img",
              fixed == dir + "/jnext-sdcard.img", fixed);
        check("PROV-PATH-01c", "raw download image == dir/cspect-next-1gb.img",
              raw == dir + "/cspect-next-1gb.img", raw);
    }

    // -- PROV-PATH-02: $JNEXT_CONFIG_DIR overrides the state directory --
    // The SD image lives in the same per-user directory as jnext.conf, which
    // already honours $JNEXT_CONFIG_DIR (src/gui/app_config.cpp,
    // src/debugger/debugger_window.cpp). The
    // regression suite relies on this to hand every run a PRIVATE clone of the
    // image (GH #65) instead of sharing one mutable machine-wide file.
    {
        const std::string over = g_tmpdir + "/cfgover";
        jtp::set_env("JNEXT_CONFIG_DIR", over.c_str());
        const std::string dir   = sdcard::default_sdcard_dir();
        const std::string fixed = sdcard::default_sdcard_image_path();
        const std::string raw   = sdcard::default_sdcard_raw_image_path();
        check("PROV-PATH-02", "$JNEXT_CONFIG_DIR/sdcard replaces $HOME/.jnext/sdcard",
              dir == over + "/sdcard", dir);
        check("PROV-PATH-02b", "override dir is NOT under $HOME/.jnext",
              dir.find(g_tmpdir + "/.jnext") == std::string::npos, dir);
        check("PROV-PATH-02c", "fixed image follows the override",
              fixed == over + "/sdcard/jnext-sdcard.img", fixed);
        check("PROV-PATH-02d", "raw image follows the override",
              raw == over + "/sdcard/cspect-next-1gb.img", raw);

        // An EMPTY value means "not set" — same rule as AppConfig's
        // QString::isEmpty() test, so an exported-but-blank variable can never
        // redirect the image into "/sdcard".
        jtp::set_env("JNEXT_CONFIG_DIR", "");
        check("PROV-PATH-02e", "empty $JNEXT_CONFIG_DIR falls back to $HOME/.jnext",
              sdcard::default_sdcard_dir() == g_tmpdir + "/.jnext/sdcard",
              sdcard::default_sdcard_dir());

        jtp::unset_env("JNEXT_CONFIG_DIR");
        check("PROV-PATH-02f", "unset $JNEXT_CONFIG_DIR falls back to $HOME/.jnext",
              sdcard::default_sdcard_dir() == g_tmpdir + "/.jnext/sdcard",
              sdcard::default_sdcard_dir());
    }

    // -- PROV-PATH-04: HOME, then USERPROFILE, then "." (GH #316) --
    // Oracle: the order QDir::homePath() and screenshot.cpp's
    // default_quick_screenshot_dir() use. A native Windows session has
    // USERPROFILE and no HOME, and wine 11 exposes no HOME either, so under wine the old code returned ".".
    {
        const std::string profile = g_tmpdir + "/profile";
        jtp::unset_env("JNEXT_CONFIG_DIR");
        jtp::unset_env("HOME");
        jtp::set_env("USERPROFILE", profile.c_str());
        const std::string only_profile = sdcard::default_sdcard_dir();
        check("PROV-PATH-04", "with $HOME unset the state directory is under $USERPROFILE",
              only_profile == profile + "/.jnext/sdcard", only_profile);

        jtp::set_env("HOME", g_tmpdir.c_str());
        const std::string both = sdcard::default_sdcard_dir();
        check("PROV-PATH-04b", "$HOME wins over $USERPROFILE when both are set",
              both == g_tmpdir + "/.jnext/sdcard", both);

        jtp::unset_env("HOME");
        jtp::unset_env("USERPROFILE");
        const std::string neither = sdcard::default_sdcard_dir();
        check("PROV-PATH-04c", "with neither set the state directory is ./.jnext",
              neither == "./.jnext/sdcard", neither);

        jtp::set_env("HOME", g_tmpdir.c_str());   // the rest of the suite runs on the isolated $HOME
    }

    // -- PROV-PATH-03: resolution FOLLOWS the override, it does not merely
    // format a path. Two fixed images exist — one at $HOME/.jnext and one at
    // the override — and provision_sd_card must return the OVERRIDE one. If
    // the provisioner ignored the variable (the pre-GH-#65 behaviour) it would
    // return the $HOME path here, i.e. a regression run would silently fall
    // back to the shared master image.
    {
        const std::string over = g_tmpdir + "/cfgpick";
        jtp::make_dir((g_tmpdir + "/.jnext").c_str());
        jtp::make_dir((g_tmpdir + "/.jnext/sdcard").c_str());
        write_file(sdcard::default_sdcard_image_path(), {'H','O','M','E'});
        jtp::set_env("JNEXT_CONFIG_DIR", over.c_str());
        jtp::make_dir(over.c_str());
        jtp::make_dir((over + "/sdcard").c_str());
        write_file(sdcard::default_sdcard_image_path(), {'O','V','E','R'});
        sdcard::ProvisionOptions o;
        o.download = [](const std::string&, const std::string&,
                        const sdcard::ProgressFn&, std::string&) {
            return false; // must never be reached
        };
        auto r = sdcard::provision_sd_card(o);
        check("PROV-PATH-03", "provision resolves to the $JNEXT_CONFIG_DIR image",
              r.status == sdcard::ProvisionStatus::Ok &&
              r.path == over + "/sdcard/jnext-sdcard.img", r.path);
        check("PROV-PATH-03b", "provision does NOT fall back to the $HOME image",
              r.path.find(g_tmpdir + "/.jnext/sdcard") == std::string::npos, r.path);
        jtp::unset_env("JNEXT_CONFIG_DIR");
        std::remove((g_tmpdir + "/.jnext/sdcard/jnext-sdcard.img").c_str());
    }

    // -- SHA256-01: known-answer digests (non-circular NIST vectors) --
    {
        check("SHA256-01", "sha256_hex(\"\")",
              sdcard::sha256_hex({}) ==
              "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
        std::vector<uint8_t> abc = {'a','b','c'};
        check("SHA256-01b", "sha256_hex(\"abc\")",
              sdcard::sha256_hex(abc) ==
              "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        write_file(tp("abc.bin"), abc);
        check("SHA256-01c", "sha256_file(\"abc\")",
              sdcard::sha256_file(tp("abc.bin")) ==
              "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        check("SHA256-01d", "sha256_file(missing) => empty",
              sdcard::sha256_file(tp("no_such_file.bin")).empty());
    }

    // Download seam that records invocation and fails (so no real net op).
    // New 4-arg signature carries the ProgressFn seam.
    bool download_called = false;
    sdcard::DownloadFn recording_dl =
        [&](const std::string&, const std::string&,
            const sdcard::ProgressFn&, std::string& err) {
            download_called = true; err = "stub: no network"; return false;
        };

    // -- PROV-PREC-01: explicit path wins, no download --
    {
        download_called = false;
        sdcard::ProvisionOptions o;
        o.explicit_path = "/some/explicit/path.img";
        o.download = recording_dl;
        o.confirm = [](const std::string&) { return true; };
        auto r = sdcard::provision_sd_card(o);
        check("PROV-PREC-01", "explicit path returned as-is",
              r.status == sdcard::ProvisionStatus::Ok && r.path == "/some/explicit/path.img");
        check("PROV-PREC-01b", "download seam not invoked", !download_called);
    }

    // -- PROV-PREC-02: default-location file present --
    {
        download_called = false;
        jtp::make_dir((g_tmpdir + "/.jnext").c_str());
        jtp::make_dir((g_tmpdir + "/.jnext/sdcard").c_str());
        write_file(sdcard::default_sdcard_image_path(), {'i','m','g'});
        sdcard::ProvisionOptions o;
        o.download = recording_dl;
        o.confirm = [](const std::string&) { return true; };
        auto r = sdcard::provision_sd_card(o);
        check("PROV-PREC-02", "default-location image used",
              r.status == sdcard::ProvisionStatus::Ok &&
              r.path == sdcard::default_sdcard_image_path());
        check("PROV-PREC-02b", "download seam not invoked when local image exists",
              !download_called);
    }

    // -- PROV-PREC-03: an explicit --sdcard ALWAYS wins, even with
    // --sdcard-download-force. Force applies only to the default-location
    // flow; it must never re-download over, or discard, an explicit path.
    {
        download_called = false; // default image still present from PREC-02
        sdcard::ProvisionOptions o;
        o.explicit_path = "/some/explicit/path.img";
        o.force_download = true;
        o.auto_confirm = true; // would skip the prompt IF we reached download
        o.download = recording_dl; // must NOT be called
        auto r = sdcard::provision_sd_card(o);
        check("PROV-PREC-03", "explicit path returned verbatim despite force",
              r.status == sdcard::ProvisionStatus::Ok &&
              r.path == "/some/explicit/path.img", r.path);
        check("PROV-PREC-03b", "download seam never invoked when --sdcard given",
              !download_called);
    }

    // -- PROV-PREC-04: GH #358 — a >= 4 GiB default image is "present". Oracle: the
    // documented precedence (sdcard_provisioner.h, PROV-PREC-02). It discriminates
    // only in `make unit-test-win`: MinGW's ::stat (stat64i32) fails with EOVERFLOW
    // at 4 GiB; on Linux/macOS it passes either way. A fixture that cannot make the
    // sparse file FAILS the row (never skips).
    {
        download_called = false;
        bool confirm_called = false;
        const std::string big = sdcard::default_sdcard_image_path();
        std::remove(big.c_str());
        write_file(big, {'i'});
        std::error_code rec;
        std::filesystem::resize_file(big, 5368709120ull, rec);
        std::error_code sec;
        const auto got = std::filesystem::file_size(big, sec);
        sdcard::ProvisionOptions o;
        o.download = recording_dl;
        o.confirm = [&](const std::string&) { confirm_called = true; return true; };
        auto r = sdcard::provision_sd_card(o);
        check("PROV-PREC-04", "a 5 GiB default image is found: used, no download, no question",
              !rec && !sec && got == 5368709120ull && r.status == sdcard::ProvisionStatus::Ok &&
              r.path == big && !download_called && !confirm_called,
              "resize=" + rec.message() + " size=" + std::to_string(got) + " status=" +
              std::to_string(static_cast<int>(r.status)) + " err=" + r.error);
    }

    // Remove the default image for the confirm tests.
    std::remove(sdcard::default_sdcard_image_path().c_str());

    // -- PROV-CONF-01: declined confirm --
    {
        download_called = false;
        sdcard::ProvisionOptions o;
        o.download = recording_dl;
        o.confirm = [](const std::string&) { return false; };
        auto r = sdcard::provision_sd_card(o);
        check("PROV-CONF-01", "declined confirm => Declined",
              r.status == sdcard::ProvisionStatus::Declined);
        check("PROV-CONF-01b", "no download after decline", !download_called);
    }

    // -- PROV-CONF-02: accepted confirm, download fails --
    {
        download_called = false;
        bool confirm_called = false;
        sdcard::ProvisionOptions o;
        o.download = recording_dl;
        o.confirm = [&](const std::string&) { confirm_called = true; return true; };
        auto r = sdcard::provision_sd_card(o);
        check("PROV-CONF-02", "confirm seam invoked", confirm_called);
        check("PROV-CONF-02b", "download seam invoked after confirm", download_called);
        check("PROV-CONF-02c", "download failure => Failed",
              r.status == sdcard::ProvisionStatus::Failed);
    }

    // -- PROV-PROG-01: the progress seam is forwarded into the download seam --
    {
        // No default image present (removed above). A stub download that
        // invokes the ProgressFn it receives, records the call, then fails
        // (so no unzip/patch runs). Proves ProvisionOptions.progress reaches
        // the download seam.
        int progress_calls = 0;
        sdcard::ProvisionOptions o;
        o.auto_confirm = true; // skip the confirm prompt
        o.retries = 0;         // GH #497: one attempt, so the stub's three progress calls are counted once
        o.progress = [&](uint64_t dl, uint64_t total) {
            ++progress_calls; (void)dl; (void)total; return true;
        };
        o.download = [](const std::string&, const std::string&,
                        const sdcard::ProgressFn& prog, std::string& err) {
            if (prog) { prog(0, 100); prog(50, 100); prog(100, 100); }
            err = "stub: no network"; return false;
        };
        auto r = sdcard::provision_sd_card(o);
        check("PROV-PROG-01", "progress seam forwarded + invoked",
              progress_calls == 3, "calls=" + std::to_string(progress_calls));
        check("PROV-PROG-01b", "download failure still => Failed",
              r.status == sdcard::ProvisionStatus::Failed);
    }

    // -- PROV-PROG-02: a progress fn returning false cancels the download --
    {
        bool saw_cancel = false;
        sdcard::ProvisionOptions o;
        o.auto_confirm = true;
        // The caller's progress fn requests cancel on the first tick.
        o.progress = [&](uint64_t, uint64_t) { return false; };
        // Stub download mimics libcurl: on a false ProgressFn it aborts and
        // reports failure (partial file removed by the real impl).
        o.download = [&](const std::string&, const std::string&,
                         const sdcard::ProgressFn& prog, std::string& err) {
            if (prog && !prog(0, 100)) { saw_cancel = true;
                err = "download cancelled by user"; return false; }
            return true;
        };
        auto r = sdcard::provision_sd_card(o);
        check("PROV-PROG-02", "cancel observed at download seam", saw_cancel);
        check("PROV-PROG-02b", "cancelled download => Failed",
              r.status == sdcard::ProvisionStatus::Failed);
    }

    // -- PROV-URL-01/02/03: $JNEXT_SDCARD_DISTRO_URL test seam (GH #108
    //    Phase B). Set + non-empty replaces kDistroUrl in the download call;
    //    unset or empty falls back to the canonical URL. Proven through the
    //    download seam, which captures the URL it is handed.
    {
        std::string seen_url;
        sdcard::ProvisionOptions o;
        o.auto_confirm = true;
        o.download = [&](const std::string& url, const std::string&,
                         const sdcard::ProgressFn&, std::string& err) {
            seen_url = url; err = "stub: no network"; return false;
        };

        seen_url.clear();
        jtp::set_env("JNEXT_SDCARD_DISTRO_URL", "http://127.0.0.1:1/fixture.zip");
        (void)sdcard::provision_sd_card(o);
        check("PROV-URL-01", "$JNEXT_SDCARD_DISTRO_URL overrides kDistroUrl",
              seen_url == "http://127.0.0.1:1/fixture.zip", seen_url);

        seen_url.clear();
        jtp::unset_env("JNEXT_SDCARD_DISTRO_URL");
        (void)sdcard::provision_sd_card(o);
        check("PROV-URL-02", "unset env => canonical kDistroUrl",
              seen_url == sdcard::kDistroUrl, seen_url);

        seen_url.clear();
        jtp::set_env("JNEXT_SDCARD_DISTRO_URL", "");
        (void)sdcard::provision_sd_card(o);
        check("PROV-URL-03", "empty env => canonical kDistroUrl",
              seen_url == sdcard::kDistroUrl, seen_url);
        jtp::unset_env("JNEXT_SDCARD_DISTRO_URL");
    }

    jtp::make_dir((g_tmpdir + "/.jnext").c_str());
    jtp::make_dir((g_tmpdir + "/.jnext/sdcard").c_str());
    const std::string raw       = sdcard::default_sdcard_raw_image_path();
    const std::string fixed     = sdcard::default_sdcard_image_path();
    const std::string raw_sha   = raw + ".sha256";

    // -- PROV-FIXED-01 + PROV-SHA-MATCH-01: skip-redownload produces the fixed
    //    image from a trusted raw (SHA256 matches), no download, raw pristine --
    {
        std::remove(fixed.c_str());
        // ~600 MB partition at LBA 63 (sparse) → valid 8 KB-cluster FAT32: a copy of the shared source.
        const SharedSrc& shared = shared_src();
        std::string berr = shared.err;
        bool src_ok = shared.ok && copy_sparse(shared.img, raw);
        check("PROV-FIXED-01", "raw FAT32 source built", src_ok, berr);

        const std::string h_before = shared.sha;   // raw is a byte copy of the source
        write_sha256_sidecar(raw, h_before); write_default_raw_distro(raw); // trusted raw

        download_called = false;
        sdcard::ProvisionOptions o;
        o.download = recording_dl; // must NOT be called (skip-redownload)
        o.confirm  = [](const std::string&) { return true; };
        // Busy seam spy: records the phase label and that it wrapped the slow
        // copy+patch, then runs the real work so provisioning still succeeds.
        bool busy_called = false;
        std::string busy_phase;
        o.busy = [&](const std::string& p, const std::function<bool()>& w) {
            busy_called = true; busy_phase = p; return w();
        };
        auto r = src_ok ? sdcard::provision_sd_card(o) : sdcard::ProvisionResult{};

        check("PROV-FIXED-01b", "provision Ok, path is the fixed image",
              src_ok && r.status == sdcard::ProvisionStatus::Ok &&
              r.path == fixed, r.path);
        check("PROV-BUSY-01", "busy seam wraps the copy+patch step", busy_called);
        check("PROV-BUSY-01b", "busy phase label is 'Fixing downloaded image'",
              busy_phase == "Fixing downloaded image", busy_phase);
        check("PROV-SHA-MATCH-01", "no download when raw SHA256 matches",
              !download_called);
        check("PROV-FIXED-01c", "fixed image produced", file_exists(fixed));
        check("PROV-FIXED-01d", "raw image kept", file_exists(raw));
        // Pristine: raw bytes unchanged (would fail if code patched raw).
        check("PROV-FIXED-01e", "raw is byte-identical (pristine)",
              !h_before.empty() && sdcard::sha256_file(raw) == h_before);

        std::remove(raw.c_str());
        std::remove(raw_sha.c_str());
        std::remove(fixed.c_str());
    }

    // -- PROV-BUSY-02: a BusyFn that fails (short-circuits the work) makes
    //    provisioning Failed and leaves no fixed image — proves the seam's
    //    return value is honoured, not ignored. --
    {
        std::remove(fixed.c_str());
        const SharedSrc& shared = shared_src();
        std::string berr = shared.err;
        bool src_ok = shared.ok && copy_sparse(shared.img, raw);
        check("PROV-BUSY-02", "raw FAT32 source built", src_ok, berr);
        write_sha256_sidecar(raw, shared.sha); write_default_raw_distro(raw); // trusted raw

        sdcard::ProvisionOptions o;
        o.download = recording_dl; // must NOT be called (skip-redownload)
        o.confirm  = [](const std::string&) { return true; };
        bool work_ran = false;
        o.busy = [&](const std::string&, const std::function<bool()>&) {
            work_ran = true;    // simulate a UI-side failure before running work
            return false;
        };
        auto r = src_ok ? sdcard::provision_sd_card(o) : sdcard::ProvisionResult{};
        check("PROV-BUSY-02b", "busy returning false => Failed",
              r.status == sdcard::ProvisionStatus::Failed);
        check("PROV-BUSY-02c", "no fixed image left when busy fails",
              !file_exists(fixed) && work_ran);

        std::remove(raw.c_str());
        std::remove(raw_sha.c_str());
        std::remove(fixed.c_str());
    }

    // -- PROV-COPY-FAIL-01: a CopyFn failure removes the (partial) fixed --
    {
        std::remove(fixed.c_str());
        write_file(raw, {'r','a','w'});           // small trusted raw
        write_sha256_sidecar(raw, sdcard::sha256_file(raw)); write_default_raw_distro(raw);

        download_called = false;
        sdcard::ProvisionOptions o;
        o.download = recording_dl;                // must NOT be called
        o.confirm  = [](const std::string&) { return true; };
        // CopyFn writes a PARTIAL fixed then fails (mimics a truncated copy):
        // the pre-fix no-remove code would leave this file behind.
        o.copy = [](const std::string&, const std::string& dst,
                    std::string& err) {
            std::ofstream f(dst, std::ios::binary | std::ios::trunc);
            f << "partial";
            err = "stub: copy failed"; return false;
        };
        auto r = sdcard::provision_sd_card(o);
        check("PROV-COPY-FAIL-01", "copy failure => Failed",
              r.status == sdcard::ProvisionStatus::Failed);
        check("PROV-COPY-FAIL-01b", "fixed removed after copy failure",
              !file_exists(fixed));
        check("PROV-COPY-FAIL-01c", "no download (raw trusted)", !download_called);

        std::remove(raw.c_str());
        std::remove(raw_sha.c_str());
        std::remove(fixed.c_str());
    }

    // -- PROV-PATCH-FAIL-01: a non-FAT32 raw copies OK but patch fails →
    //    the fixed image is removed --
    {
        std::remove(fixed.c_str());
        std::vector<uint8_t> junk(4096, 0xEE);    // no MBR/FAT32 partition
        write_file(raw, junk);
        write_sha256_sidecar(raw, sdcard::sha256_file(raw)); write_default_raw_distro(raw);

        download_called = false;
        sdcard::ProvisionOptions o;
        o.download = recording_dl;                // must NOT be called
        o.confirm  = [](const std::string&) { return true; };
        // real default copy runs (fixed = copy of junk); patch then fails.
        auto r = sdcard::provision_sd_card(o);
        check("PROV-PATCH-FAIL-01", "patch failure => Failed",
              r.status == sdcard::ProvisionStatus::Failed);
        check("PROV-PATCH-FAIL-01b", "fixed removed after patch failure",
              !file_exists(fixed));
        check("PROV-PATCH-FAIL-01c", "no download (raw trusted)", !download_called);

        std::remove(raw.c_str());
        std::remove(raw_sha.c_str());
        std::remove(fixed.c_str());
    }

    // -- PROV-RECIPE-01..04 (GH #284): the fixed image's recipe sidecar --
    const std::string recipe = fixed + sdcard::kFixedImageRecipeSuffix;
    const std::string recipe_now = std::to_string(sdcard::kFixedImageRecipe) + "\n";
    {
        // 01: a derive records the recipe that made the image, replacing a
        // stale sidecar from an older one.
        std::remove(fixed.c_str());
        const SharedSrc& shared = shared_src();
        std::string berr = shared.err;
        bool src_ok = shared.ok && copy_sparse(shared.img, raw);
        write_sha256_sidecar(raw, shared.sha); write_default_raw_distro(raw);
        write_file(recipe, {'1', '\n'});
        sdcard::ProvisionOptions o;
        o.download = recording_dl;
        o.confirm  = [](const std::string&) { return true; };
        auto r = src_ok ? sdcard::provision_sd_card(o) : sdcard::ProvisionResult{};
        check("PROV-RECIPE-01", "a derive writes <fixed>.recipe holding kFixedImageRecipe",
              src_ok && r.status == sdcard::ProvisionStatus::Ok &&
              file_exists(fixed) && slurp_text(recipe) == recipe_now,
              berr + r.error + " recipe='" + slurp_text(recipe) + "'");

        std::remove(raw.c_str());
        std::remove(raw_sha.c_str());
        std::remove(fixed.c_str());
        std::remove(recipe.c_str());
    }
    {
        // 02: a derive that fails (the raw is not FAT32, so the patch fails)
        // leaves no sidecar, not even the stale one it found.
        write_file(raw, std::vector<uint8_t>(4096, 0xEE));
        write_sha256_sidecar(raw, sdcard::sha256_file(raw)); write_default_raw_distro(raw);
        write_file(recipe, {'1', '\n'});
        sdcard::ProvisionOptions o;
        o.download = recording_dl;
        o.confirm  = [](const std::string&) { return true; };
        auto r = sdcard::provision_sd_card(o);
        check("PROV-RECIPE-02", "a failed derive leaves no fixed image and no recipe sidecar",
              r.status == sdcard::ProvisionStatus::Failed &&
              !file_exists(fixed) && !file_exists(recipe));

        std::remove(raw.c_str());
        std::remove(raw_sha.c_str());
        std::remove(fixed.c_str());
        std::remove(recipe.c_str());
    }
    {
        // 03: an EXISTING fixed image is never rebuilt for being old. It holds
        // the user's own files (NextZXOS writes back, jnext persists it), so
        // regenerating it from the raw would destroy them. Every image made
        // before recipes existed has no sidecar (03); a newer jnext will meet
        // images whose sidecar is merely old (03b).
        const std::vector<uint8_t> user_image = {'u', 's', 'e', 'r', 'd', 'a', 't', 'a'};
        write_file(raw, {'r', 'a', 'w'});
        write_sha256_sidecar(raw, sdcard::sha256_file(raw)); write_default_raw_distro(raw);
        for (int with_old_sidecar = 0; with_old_sidecar < 2; ++with_old_sidecar) {
            write_file(fixed, user_image);
            std::remove(recipe.c_str());
            if (with_old_sidecar) write_file(recipe, {'1', '\n'});
            download_called = false;
            bool copy_called = false;
            sdcard::ProvisionOptions o;
            o.download = recording_dl;
            o.confirm  = [](const std::string&) { return true; };
            o.copy = [&](const std::string&, const std::string&, std::string& err) {
                copy_called = true; err = "stub: must not copy"; return false;
            };
            auto r = sdcard::provision_sd_card(o);
            const bool used_as_is =
                r.status == sdcard::ProvisionStatus::Ok && r.path == fixed &&
                !download_called && !copy_called && read_file(fixed) == user_image;
            if (!with_old_sidecar)
                check("PROV-RECIPE-03",
                      "an existing fixed image with NO recipe sidecar is used as-is, "
                      "not rebuilt, and no sidecar is invented for it",
                      used_as_is && !file_exists(recipe), r.error);
            else
                check("PROV-RECIPE-03b",
                      "an existing fixed image with an OLD recipe sidecar is used "
                      "as-is, not rebuilt, and its sidecar is left alone",
                      used_as_is && slurp_text(recipe) == "1\n", r.error);
        }
        std::remove(raw.c_str());
        std::remove(raw_sha.c_str());
        std::remove(fixed.c_str());
        std::remove(recipe.c_str());
    }
    // 04: pins the number the header's recipe list gives the zx81 recipe (2,
    // one above Task 27's recipe 1). The sidecars written to disk and the
    // regression suite's master gate both key off this constant, so changing
    // it is a deliberate act that must edit this row too.
    check("PROV-RECIPE-04", "kFixedImageRecipe is 3 and the sidecar suffix is .recipe",
          sdcard::kFixedImageRecipe == 3 &&
          std::string(sdcard::kFixedImageRecipeSuffix) == ".recipe");

    // -- PROV-SHA-MISMATCH-01: a raw that no longer matches its .sha256 is
    //    untrusted → skip REJECTED, the download seam IS invoked --
    {
        std::remove(fixed.c_str());
        write_file(raw, {'t','a','m','p','e','r','e','d'});
        // Sidecar holds the hash of DIFFERENT bytes → mismatch.
        write_sha256_sidecar(raw, sdcard::sha256_hex({'o','t','h','e','r'}));

        download_called = false;
        sdcard::ProvisionOptions o;
        o.auto_confirm = true;      // skip the prompt; go straight to download
        o.download = recording_dl;  // MUST be invoked (skip rejected)
        auto r = sdcard::provision_sd_card(o);
        check("PROV-SHA-MISMATCH-01", "download invoked on SHA256 mismatch",
              download_called);
        check("PROV-SHA-MISMATCH-01b", "mismatch + failed download => Failed",
              r.status == sdcard::ProvisionStatus::Failed);

        std::remove(raw.c_str());
        std::remove(raw_sha.c_str());
        std::remove(fixed.c_str());
    }

    // -- PROV-SHA-WRITE-01: a successful download writes a matching sidecar --
    {
        std::remove(fixed.c_str());
        std::remove(raw.c_str());
        std::remove(raw_sha.c_str());

        // Stub download: produce a STORED zip containing the official image
        // name, so the real unzip lands a raw file at the raw path. Payload is
        // non-FAT32, so the later patch fails — but the sidecar is written
        // BEFORE the copy/patch step, which is what we assert here.
        std::vector<uint8_t> payload;
        for (int i = 0; i < 2048; ++i) payload.push_back(static_cast<uint8_t>(i));
        std::vector<uint8_t> zip = make_zip("cspect-next-1gb.img", payload, 0);
        sdcard::ProvisionOptions o;
        o.auto_confirm = true;
        o.download = [&](const std::string&, const std::string& dst,
                         const sdcard::ProgressFn&, std::string&) {
            write_file(dst, zip); return true; // "downloaded" the zip
        };
        auto r = sdcard::provision_sd_card(o);
        (void)r; // status is Failed (payload isn't FAT32) — not asserted here
        check("PROV-SHA-WRITE-01", "sidecar written after successful download",
              file_exists(raw_sha));
        check("PROV-SHA-WRITE-01b", "sidecar matches raw's actual hash",
              !sdcard::sha256_file(raw).empty() &&
              read_first_token(raw_sha) == sdcard::sha256_file(raw));

        std::remove(raw.c_str());
        std::remove(raw_sha.c_str());
        std::remove(fixed.c_str());
    }


    // -- PROV-SANDBOX-01/02/03: GH #271 sandbox note on a download failure --
    //
    // The bug these exist for: a Flatpak without --share=network has no DNS,
    // so libcurl says "Could not resolve hostname" for a host the same machine
    // resolves fine outside the sandbox. The reporter concluded the DOWNLOADER
    // was broken. jnext now says where to look.
    //
    // ProvisionOptions.sandbox_marker is what makes BOTH directions testable
    // on a host that is not in a sandbox: point it at a file that exists, or
    // at one that does not. Production leaves the default (/.flatpak-info).
    {
        const std::string marker = tp("fake-flatpak-info");
        write_file(marker, {'x'});

        auto failing_dl = [](const std::string&, const std::string&,
                             const sdcard::ProgressFn&, std::string& err) {
            err = "Could not resolve hostname"; return false;
        };

        // 01: inside a sandbox, the note is appended AND the libcurl text is
        // still there (the note adds to the diagnosis, it does not replace it).
        sdcard::ProvisionOptions o1;
        o1.auto_confirm   = true;
        o1.download       = failing_dl;
        o1.sandbox_marker = marker;
        auto r1 = sdcard::provision_sd_card(o1);
        check("PROV-SANDBOX-01", "sandboxed download failure names the sandbox",
              r1.status == sdcard::ProvisionStatus::Failed &&
              r1.error.find("Flatpak sandbox") != std::string::npos &&
              r1.error.find("--share=network") != std::string::npos,
              r1.error);
        check("PROV-SANDBOX-01b", "the underlying error text is preserved",
              r1.error.find("Could not resolve hostname") != std::string::npos,
              r1.error);

        // 02: NOT in a sandbox (marker path does not exist) — byte-identical
        // to the message jnext printed before this change. This is the row
        // that fails if the note ever leaks onto an ordinary desktop run.
        sdcard::ProvisionOptions o2;
        o2.auto_confirm   = true;
        o2.download       = failing_dl;
        o2.sandbox_marker = tp("no-such-flatpak-info");
        auto r2 = sdcard::provision_sd_card(o2);
        // GH #385: the message now names the address and what happens next (three lines); the
        // invariant this row guards is unchanged and still pinned by EXACT equality: nothing
        // follows them outside a sandbox.
        check("PROV-SANDBOX-02", "no note outside a sandbox",
              r2.status == sdcard::ProvisionStatus::Failed &&
              r2.error == "download failed: Could not resolve hostname\n  URL: " + std::string(sdcard::kDistroUrl) +
                              "\n  nothing was kept, so the next start downloads it from the beginning",
              r2.error);

        // 03: inside a sandbox, but the DOWNLOAD SUCCEEDED and a later step
        // failed. The note must not appear: the network plainly worked, and a
        // note pointing at sandbox permissions would be a false lead. The stub
        // writes a file that is not a zip, so unzip_entry fails.
        sdcard::ProvisionOptions o3;
        o3.auto_confirm   = true;
        o3.sandbox_marker = marker;
        o3.download       = [](const std::string&, const std::string& dest,
                               const sdcard::ProgressFn&, std::string&) {
            std::ofstream f(dest, std::ios::binary | std::ios::trunc);
            f << "not a zip";
            return true;
        };
        auto r3 = sdcard::provision_sd_card(o3);
        check("PROV-SANDBOX-03", "no note on a non-network failure in a sandbox",
              r3.status == sdcard::ProvisionStatus::Failed &&
              r3.error.find("Flatpak sandbox") == std::string::npos,
              r3.error);

        // 04: the DEFAULT marker path. Rows 01-03 all set sandbox_marker
        // explicitly, so every one of them stays green if the default is
        // changed to "" or to a path no sandbox has — and then the note never
        // reaches a single real user. This row is what stops that: the default
        // is the whole feature in production.
        check("PROV-SANDBOX-04", "default sandbox marker is /.flatpak-info",
              sdcard::ProvisionOptions{}.sandbox_marker == "/.flatpak-info",
              sdcard::ProvisionOptions{}.sandbox_marker);

        // -- PROV-PREFIX-01/02: ONE "download failed:", not two --
        //
        // The bug report for GH #271 contains the doubled text verbatim:
        //
        //   error: SD-card image: download failed: download failed: Could not
        //   resolve hostname
        //
        // Both halves said it: the backend framed its own `err`, and
        // provision_sd_card framed it again. The backends now report a BARE
        // reason (see the DownloadFn contract) and the caller owns the single
        // "download failed: ".
        //
        // These two rows drive the REAL default_http_download, not a stub —
        // the stub rows above cannot see a backend that re-prefixes. No
        // network is touched: an unsupported URL scheme fails inside libcurl
        // before any socket or resolver call, which is also why it is
        // deterministic on an offline CI box.
        const char* kOfflineFailUrl = "xyzzy://nowhere";

        std::string dl_err;
        bool dl_ok = sdcard::default_http_download(kOfflineFailUrl,
                                                   tp("prefix01.part"),
                                                   sdcard::ProgressFn{}, dl_err);
        check("PROV-PREFIX-01", "the real backend reports a BARE reason",
              !dl_ok && !dl_err.empty() &&
              dl_err.find("download failed") == std::string::npos &&
              dl_err.find("download cancelled") == std::string::npos &&
              dl_err.find("download produced") == std::string::npos,
              dl_err);

        // End to end through the real backend, which is the line the reporter
        // pasted. Counted rather than compared to a literal: libcurl's wording
        // for the scheme error is its business, the number of prefixes is ours.
        std::remove(fixed.c_str());
        std::remove(raw.c_str());
        std::remove(raw_sha.c_str());
        jtp::set_env("JNEXT_SDCARD_DISTRO_URL", kOfflineFailUrl);
        sdcard::ProvisionOptions o4;
        o4.auto_confirm   = true;   // no download override: the REAL backend
        o4.sandbox_marker = tp("no-such-flatpak-info");
        auto r4 = sdcard::provision_sd_card(o4);
        jtp::unset_env("JNEXT_SDCARD_DISTRO_URL");
        size_t n_prefix = 0;
        for (size_t at = r4.error.find("download failed");
             at != std::string::npos;
             at = r4.error.find("download failed", at + 1))
            ++n_prefix;
        check("PROV-PREFIX-02", "user-visible error says 'download failed' ONCE",
              r4.status == sdcard::ProvisionStatus::Failed &&
              r4.error.rfind("download failed: ", 0) == 0 && n_prefix == 1,
              r4.error);
    }

    // -- PROV-UNZIP-01/02/03 --
    {
        std::vector<uint8_t> payload;
        for (int i = 0; i < 5000; ++i) payload.push_back(static_cast<uint8_t>(i * 7 + 3));

        std::string err;
        // Stored.
        write_file(tp("stored.zip"), make_zip("cspect-next-1gb.img", payload, 0));
        bool s_ok = sdcard::unzip_entry(tp("stored.zip"), "cspect-next-1gb.img",
                                        tp("out_stored.bin"), err);
        check("PROV-UNZIP-01", "stored entry extracted",
              s_ok && read_file(tp("out_stored.bin")) == payload, err);

        // Deflated.
        write_file(tp("defl.zip"), make_zip("cspect-next-1gb.img", payload, 8));
        bool d_ok = sdcard::unzip_entry(tp("defl.zip"), "cspect-next-1gb.img",
                                        tp("out_defl.bin"), err);
        check("PROV-UNZIP-02", "deflated entry extracted",
              d_ok && read_file(tp("out_defl.bin")) == payload, err);

        // Missing.
        bool m_ok = sdcard::unzip_entry(tp("stored.zip"), "does-not-exist.img",
                                        tp("out_missing.bin"), err);
        check("PROV-UNZIP-03", "missing entry returns false", !m_ok);
    }

    // -- PROV-ZX81-01..09 (GH #284): double the known 16 KB zx81.rom only --
    {
        const std::vector<uint8_t> rom = zx81_standin();
        const std::string known = sdcard::sha256_hex(rom);
        const std::vector<uint8_t> rom_x2 = twice(rom);

        // 01: the known 16 KB file becomes the same 16 KB twice (upstream
        // tbblue e2df8e15's 32 KB file), in place, with nothing else touched.
        {
            Fat32Tree t = zx81_tree(&rom);
            const bool applied = sdcard::double_known_zx81_rom(t, known);
            const Fat32Node* z = at(t, "MACHINES", "NEXT", "zx81.rom");
            const Fat32Node* n = child(child(t.root, "MACHINES")->children, "NEXT");
            check("PROV-ZX81-01", "the known 16 KB zx81.rom is reported as doubled",
                  applied);
            check("PROV-ZX81-01b", "...and is now 32 KB = the 16 KB file twice",
                  z && z->data == rom_x2,
                  "size=" + std::to_string(z ? z->data.size() : 0));
            check("PROV-ZX81-01c", "...and its sibling and directory are untouched",
                  n && n->children.size() == 2 &&
                  at(t, "MACHINES", "NEXT", "48.rom")->data ==
                      std::vector<uint8_t>(16384, 0x48));
        }
        // 02: a different 16 KB file (one byte off) is not the known one.
        {
            std::vector<uint8_t> other = rom;
            other[8000] ^= 0x01;
            Fat32Tree t = zx81_tree(&other);
            const bool applied = sdcard::double_known_zx81_rom(t, known);
            const Fat32Node* z = at(t, "MACHINES", "NEXT", "zx81.rom");
            check("PROV-ZX81-02", "a DIFFERENT 16 KB zx81.rom is left untouched",
                  !applied && z && z->data == other);
        }
        // 03: a 32 KB file — upstream's fixed file, or a later distribution's
        // — is left alone even though its first half is the known file.
        {
            Fat32Tree t = zx81_tree(&rom_x2);
            const bool applied = sdcard::double_known_zx81_rom(t, known);
            const Fat32Node* z = at(t, "MACHINES", "NEXT", "zx81.rom");
            check("PROV-ZX81-03", "a 32 KB zx81.rom is left untouched",
                  !applied && z && z->data == rom_x2);
        }
        // 04: another size whose first 16 KB is the known file (so a guard
        // that hashes only a 16 KB prefix would accept it).
        {
            std::vector<uint8_t> longer = rom;
            longer.push_back(0x00);
            Fat32Tree t = zx81_tree(&longer);
            const bool applied = sdcard::double_known_zx81_rom(t, known);
            const Fat32Node* z = at(t, "MACHINES", "NEXT", "zx81.rom");
            check("PROV-ZX81-04", "a 16385-byte zx81.rom starting with the known file is untouched",
                  !applied && z && z->data == longer);
        }
        // 05: no zx81.rom, or no MACHINES directory at all: nothing created.
        {
            Fat32Tree t = zx81_tree(nullptr);
            const bool applied = sdcard::double_known_zx81_rom(t, known);
            const Fat32Node* n = child(child(t.root, "MACHINES")->children, "NEXT");
            check("PROV-ZX81-05", "no zx81.rom in MACHINES/NEXT: nothing is created",
                  !applied && n && n->children.size() == 1 &&
                  !at(t, "MACHINES", "NEXT", "zx81.rom"));

            Fat32Tree e;
            e.root.push_back(bnode("TBBLUE.FW", {'f', 'w'}));
            const bool applied_e = sdcard::double_known_zx81_rom(e, known);
            check("PROV-ZX81-05b", "no MACHINES directory: nothing is created",
                  !applied_e && e.root.size() == 1 && !child(e.root, "MACHINES"));
        }
        // 06: idempotent — a second pass over the doubled file changes nothing.
        {
            Fat32Tree t = zx81_tree(&rom);
            const bool first = sdcard::double_known_zx81_rom(t, known);
            const bool second = sdcard::double_known_zx81_rom(t, known);
            const Fat32Node* z = at(t, "MACHINES", "NEXT", "zx81.rom");
            check("PROV-ZX81-06", "a re-run does nothing: still exactly the file twice",
                  first && !second && z && z->data == rom_x2);
        }
        // 07: FAT names are case-insensitive, and the image's own spelling of
        // the directories and the file is kept.
        {
            Fat32Tree t = zx81_tree(&rom, "ZX81.ROM", "machines", "next");
            const bool applied = sdcard::double_known_zx81_rom(t, known);
            const Fat32Node* z = at(t, "machines", "next", "ZX81.ROM");
            check("PROV-ZX81-07", "machines/next/ZX81.ROM is matched and doubled in place",
                  applied && z && z->data == rom_x2);
        }
        // 08: the known bytes anywhere but MACHINES/NEXT are not the boot
        // menu's ROM and are left alone.
        {
            Fat32Tree t;
            t.root.push_back(bnode("zx81.rom", rom));
            t.root.push_back(dnode("MACHINES", {dnode("ZX81", {bnode("zx81.rom", rom)})}));
            const bool applied = sdcard::double_known_zx81_rom(t, known);
            check("PROV-ZX81-08", "zx81.rom outside MACHINES/NEXT is left untouched",
                  !applied && child(t.root, "zx81.rom")->data == rom &&
                  at(t, "MACHINES", "ZX81", "zx81.rom")->data == rom);
        }
        // 09: end to end on disk — patch_image_fat32 applies it, and the
        // 32 KB file reads back from the reformatted volume, next to the
        // injected config.ini and the untouched 48.rom.
        {
            const std::string img = tp("zx81.img");
            const uint32_t part_lba = 63, total = 1228800;
            std::string err;
            bool built = make_fat32_source(img, part_lba, total, err);
            if (built) {
                // Lay the MACHINES/NEXT tree down as the source's content.
                Fat32Tree src = zx81_tree(&rom);
                built = fat32_format_and_populate(img, part_lba, total, src, err);
            }
            const bool patched = built && sdcard::patch_image_fat32(img, err, known);
            Fat32Tree back;
            const bool read = patched && fat32_read_tree(img, part_lba, back);
            const Fat32Node* z = read ? at(back, "MACHINES", "NEXT", "zx81.rom") : nullptr;
            const Fat32Node* c = read ? at(back, "MACHINES", "NEXT", "config.ini") : nullptr;
            const Fat32Node* r48 = read ? at(back, "MACHINES", "NEXT", "48.rom") : nullptr;
            check("PROV-ZX81-09", "patch_image_fat32 writes the doubled zx81.rom to the image",
                  z && z->data == rom_x2, err + " size=" +
                  std::to_string(z ? z->data.size() : 0));
            check("PROV-ZX81-09b", "...beside the injected config.ini and the untouched 48.rom",
                  c && c->data == sdcard::default_config_ini() &&
                  r48 && r48->data == std::vector<uint8_t>(16384, 0x48));
            std::remove(img.c_str());
        }
    }

    test_resume_rows();
    test_stall_rows();
    test_reason_rows();
    test_failure_message_rows();
    test_retry_rows();
    test_console_rows();
    test_upgrade_rows();
    test_name_rows();
    test_extension_rows();

    for (const auto& d : g_deferred) d();   // joins the PROV-STALL-08 thread before g_tmpdir goes
    std::printf("\n====================================\n");
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n",
                g_total + g_skip, g_pass, g_fail, g_skip);
    // The mkdtemp $HOME is this run's alone: remove it, or every run leaves one
    // behind in /tmp (a RAM tmpfs on the dev host).
    std::error_code ec;
    std::filesystem::remove_all(g_tmpdir, ec);
    return g_fail ? 1 : 0;
}
