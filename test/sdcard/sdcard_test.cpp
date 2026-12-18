// SD card compliance tests — focused on the SdCardDevice SPI-mode state
// machine.  These tests exercise the public SpiDevice surface
// (receive/send/deselect) directly against a tiny temporary raw-image
// file so the byte-accurate SPI pipeline delivered to the host can be
// asserted deterministically.
//
// Coverage today:
//   INIT-01 / INIT-02   — CMD0 + ACMD41 init sequence.
//   CMD17-01            — Single-block read returns the right 512 bytes.
//   CMD18-01 / 02 / 03  — Multi-block read streams consecutive sectors,
//                         inter-block token is 0xFE, and CMD12 aborts
//                         the stream cleanly.
//   CMD18-04            — CS deassert mid-block + reset → clean CMD17 after
//   CMD18-05            — an OPEN CMD18 stream SURVIVES CS deassert/reselect
//                         (SPI-mode cards pause on CS high; only CMD12 or a
//                         new command ends the stream. NextZXOS's esxDOS
//                         driver relies on this across driver calls —
//                         the 2026-07-10 NextZXOS-boot fix).
//   CMD18-06            — CMD18 started two sectors before end-of-image
//                         streams both and terminates cleanly (was a second
//                         CMD18-05 until the GH #243 audit split them).
//   SD-NAC-01..05       — ≥1 idle (0xFF) Nac gap byte between R1 and the
//                         0xFE data token on CMD17/CMD18 first block (SD
//                         Physical Layer Simplified Spec § 7.5.2). GH #84:
//                         zero-gap token emission shifted Atic Atac Next's
//                         whole CMD18 stream one sector (its command sender
//                         clocks one flush byte after R1, which swallowed
//                         the token). SD-NAC-03 reproduces that exact host
//                         idiom and asserts the FIRST requested sector is
//                         still delivered.
//
//   SD-APPCMD-01..08    — APP_CMD (CMD55) survives a CS release; esxDOS 0.8.9
//                         releases CS between CMD55 and ACMD41 (GH #628).
//
// The fixture writes a small image with distinctive per-sector patterns
// (sector S has bytes = S*1..S*1+511 mod 256 in its first few positions),
// which lets each block's bytes be verified in isolation.
//
// Output follows the project-wide line:
//   Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d
// so the Makefile aggregator picks it up.

#include "peripheral/sd_card.h"
#include "peripheral/sd_write_journal.h"
#include "core/log.h"
#include "core/saveable.h"
#include "save/state_desc_defaults.h"

#include <spdlog/sinks/ringbuffer_sink.h>

#include <chrono>
#include <cstdio>
#include <fstream>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <unistd.h>   // write, close, mkstemp
#include <sys/stat.h> // chmod (V15-DIVMMC-01: SD-28 RO image test)
#include <vector>
#include "../row_id.h"
#include "../test_portable.h"
#include "../dac_caps_dropped.h"

// ─── Test infrastructure ─────────────────────────────────────────────
namespace {

int g_pass = 0, g_fail = 0, g_total = 0, g_skip = 0;

struct SkipNote {
    const char* id;
    const char* reason;
};
std::vector<SkipNote> g_skipped;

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

void skip(const char* id, const char* reason) {
    report_row_id(id);
    ++g_skip;
    g_skipped.push_back({id, reason});
}

// Build a temp image of N sectors.  Sector S's first 4 bytes encode S
// as a 32-bit LE magic plus its index so the first few bytes uniquely
// identify the sector in a stream.
std::string make_image(uint32_t n_sectors) {
    char tmpl[] = "/tmp/jnext-sdcard-test-XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd < 0) { std::perror("mkstemp"); std::exit(1); }
    for (uint32_t s = 0; s < n_sectors; ++s) {
        unsigned char buf[512] = {};
        buf[0] = static_cast<unsigned char>( s        & 0xFF);
        buf[1] = static_cast<unsigned char>((s >> 8)  & 0xFF);
        buf[2] = static_cast<unsigned char>((s >> 16) & 0xFF);
        buf[3] = static_cast<unsigned char>((s >> 24) & 0xFF);
        // fill remainder with a rolling pattern (s + i) for full-block
        // verification if ever needed
        for (int i = 4; i < 512; ++i)
            buf[i] = static_cast<unsigned char>((s + i) & 0xFF);
        if (write(fd, buf, 512) != 512) {
            std::perror("write"); std::exit(1);
        }
    }
    close(fd);
    return tmpl;
}

// Send one byte from host to card.  Mirrors SpiMaster::write_data().
void spi_write(SdCardDevice& sd, uint8_t v) { (void)sd.receive(v); }

// Read one byte from card to host.  Returns the byte the host sees
// (matches SpiMaster::read_data() pipeline: returns previous rx, then
// samples next).
//
// The tests call spi_read() in tight loops; to model the one-byte
// pipeline delay a stateful pipeline mirror would be needed.  Here
// we collapse to a direct model: after each read, the byte the HOST
// sees is the one the device returned.  This matches the real VHDL
// behaviour AT THE DEVICE SIDE (send() advances device state and
// returns the next byte); the SpiMaster pipeline delay is tested
// separately in divmmc_test.cpp and is not duplicated here.
uint8_t spi_read(SdCardDevice& sd) { return sd.send(); }

// Send a 6-byte SPI command and return the first non-0xFF response byte
// (the R1).  Caller is responsible for CS already being asserted
// (which in SPI mode is implicit while the test holds no CS management).
uint8_t send_cmd_r1(SdCardDevice& sd, uint8_t cmd, uint32_t arg) {
    spi_write(sd, 0x40 | (cmd & 0x3F));
    spi_write(sd, (arg >> 24) & 0xFF);
    spi_write(sd, (arg >> 16) & 0xFF);
    spi_write(sd, (arg >>  8) & 0xFF);
    spi_write(sd,  arg        & 0xFF);
    spi_write(sd, 0x95);  // dummy CRC + stop bit (valid for CMD0)

    for (int i = 0; i < 16; ++i) {
        uint8_t b = spi_read(sd);
        if (b != 0xFF) return b;
    }
    return 0xFF;  // timeout
}

// After R1, poll for the 0xFE data token.  Returns true if found.
bool wait_token(SdCardDevice& sd, int max_polls = 16) {
    for (int i = 0; i < max_polls; ++i) {
        uint8_t b = spi_read(sd);
        if (b == 0xFE) return true;
        if (b != 0xFF && b != 0x00) return false;  // unexpected byte
    }
    return false;
}

// Read 512 data bytes + 2 CRC bytes (CRC discarded).
void read_block(SdCardDevice& sd, uint8_t* out) {
    for (int i = 0; i < 512; ++i) out[i] = spi_read(sd);
    (void)spi_read(sd);  // CRC hi
    (void)spi_read(sd);  // CRC lo
}

// Bring the card out of reset into ready state for CMD17/CMD18 reads.
void init_card(SdCardDevice& sd) {
    (void)send_cmd_r1(sd, 0, 0);           // CMD0 GO_IDLE
    (void)send_cmd_r1(sd, 8, 0x1AA);       // CMD8 SEND_IF_COND
    (void)send_cmd_r1(sd, 55, 0);          // CMD55 APP_CMD
    (void)send_cmd_r1(sd, 41, 0x40000000); // ACMD41 SD_SEND_OP_COND
    (void)send_cmd_r1(sd, 58, 0);          // CMD58 READ_OCR
}

// ─── GH #94 (SDSC) helpers ───────────────────────────────────────────

// Bring the card up as a STANDARD CAPACITY card.
//
// SD Phys Layer Simplified Spec § 4.2.3: ACMD41's argument bit 30 is HCS
// (Host Capacity Support). Clearing it tells the card the host does not
// support high capacity, so the card must answer CMD58 with CCS=0 (§ 5.1)
// and behave as an SDSC card from then on — byte addresses (§ 4.7.4) and a
// CSD Version 1.0 register (§ 5.3.2). This is exactly FatFs's SDv1 branch,
// which issues ACMD41 with a zero argument.
void init_card_sdsc(SdCardDevice& sd) {
    (void)send_cmd_r1(sd, 0, 0);           // CMD0 GO_IDLE
    (void)send_cmd_r1(sd, 8, 0x1AA);       // CMD8 SEND_IF_COND
    (void)send_cmd_r1(sd, 55, 0);          // CMD55 APP_CMD
    (void)send_cmd_r1(sd, 41, 0x00000000); // ACMD41 with HCS = 0
    (void)send_cmd_r1(sd, 58, 0);          // CMD58 READ_OCR
}

// CRC-16/XMODEM — CCITT polynomial 0x1021, initial value 0x0000, no
// reflection, no final XOR. SD Phys Layer Simplified Spec § 7.2.4: every SPI
// data block carries this CRC over its DATA field, whose length is the
// current block length. Recomputed here on purpose rather than reused from
// the emulator, so the test is an independent oracle for "how many bytes did
// the card actually put in the data field".
uint16_t crc16_xmodem(const uint8_t* data, size_t len) {
    uint16_t crc = 0x0000;
    for (size_t i = 0; i < len; ++i) {
        crc ^= static_cast<uint16_t>(data[i]) << 8;
        for (int b = 0; b < 8; ++b)
            crc = (crc & 0x8000) ? static_cast<uint16_t>((crc << 1) ^ 0x1021)
                                 : static_cast<uint16_t>(crc << 1);
    }
    return crc;
}

// Read `len` data bytes plus the 2 CRC bytes that follow them, and report
// whether the CRC the card emitted matches a CRC computed over exactly those
// `len` bytes. That equality is what proves the card's data field was `len`
// bytes long and not some other length.
bool read_block_len(SdCardDevice& sd, uint8_t* out, size_t len) {
    for (size_t i = 0; i < len; ++i) out[i] = spi_read(sd);
    const uint8_t hi = spi_read(sd);
    const uint8_t lo = spi_read(sd);
    const uint16_t want = crc16_xmodem(out, len);
    return hi == static_cast<uint8_t>(want >> 8) &&
           lo == static_cast<uint8_t>(want & 0xFF);
}

// Issue CMD9 and collect the 16-byte CSD register.
bool read_csd(SdCardDevice& sd, uint8_t csd[16]) {
    const uint8_t r1 = send_cmd_r1(sd, 9, 0);
    if (r1 != 0x00) return false;
    if (!wait_token(sd)) return false;
    for (int i = 0; i < 16; ++i) csd[i] = spi_read(sd);
    (void)spi_read(sd);  // CRC hi
    (void)spi_read(sd);  // CRC lo
    return true;
}

// The byte make_image() wrote at absolute offset `off`: sector S carries S as a
// 32-bit LE magic in its first 4 bytes, then a rolling (S + index) pattern.
// Having it as a function lets a row assert a block's WHOLE content against the
// fixture instead of an identity prefix — which is what distinguishes one
// candidate block address from another when the prefixes happen to coincide.
uint8_t fixture_byte(uint64_t off) {
    const uint64_t s = off / 512;
    const uint64_t j = off % 512;
    if (j < 4) return static_cast<uint8_t>((s >> (8 * j)) & 0xFF);
    return static_cast<uint8_t>((s + j) & 0xFF);
}

// Create a sparse image of `bytes` length with no content — enough for the
// CSD capacity-encoding rows, which only read file_size_.
std::string make_sparse_image(uint64_t bytes) {
    char tmpl[] = "/tmp/jnext-sdcard-sparse-XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd < 0) { std::perror("mkstemp"); std::exit(1); }
    if (ftruncate(fd, static_cast<off_t>(bytes)) != 0) {
        std::perror("ftruncate"); std::exit(1);
    }
    close(fd);
    return tmpl;
}

} // namespace

// ─── Tests ───────────────────────────────────────────────────────────

static void test_init(SdCardDevice& sd) {
    // INIT-01: CMD0 returns R1=0x01 (idle) before ACMD41.
    sd.reset();
    uint8_t r1 = send_cmd_r1(sd, 0, 0);
    check("INIT-01",
          "CMD0 returns R1=0x01 (in-idle) before ACMD41",
          r1 == 0x01, "got=" + std::to_string(r1));

    // INIT-02: After CMD0-8-55-41-58 sequence CMD17 R1 is 0x00 (ready).
    sd.reset();
    init_card(sd);
    r1 = send_cmd_r1(sd, 17, 0);
    check("INIT-02",
          "After init sequence, CMD17 R1=0x00 (ready)",
          r1 == 0x00, "got=" + std::to_string(r1));
    // Drain the CMD17 block we just started so the state machine
    // cleans up for subsequent tests.
    (void)wait_token(sd);
    uint8_t dummy[512];
    read_block(sd, dummy);
    sd.deselect();
}

static void test_cmd17_read(SdCardDevice& sd) {
    // CMD17-01: Single-block read of sector 1 returns the distinctive
    // first bytes we wrote into the image.
    sd.reset();
    init_card(sd);
    uint8_t r1 = send_cmd_r1(sd, 17, 1);
    bool tok = wait_token(sd);
    uint8_t buf[512] = {};
    if (tok) read_block(sd, buf);
    sd.deselect();

    const bool ok = (r1 == 0x00)
                 && tok
                 && buf[0] == 0x01 && buf[1] == 0x00
                 && buf[2] == 0x00 && buf[3] == 0x00;
    check("CMD17-01",
          "CMD17 sector=1 returns the correct first 4 sector-identity bytes",
          ok,
          "r1=" + std::to_string(r1) +
          " tok=" + (tok ? "1" : "0") +
          " buf0123=" + std::to_string(buf[0]) + "," +
                       std::to_string(buf[1]) + "," +
                       std::to_string(buf[2]) + "," +
                       std::to_string(buf[3]));
}

static void test_cmd18_stream(SdCardDevice& sd) {
    // CMD18-01: Start multi-block read at sector=3; read 3 consecutive
    // blocks and verify each block's first 4 bytes match the sector
    // index they correspond to.
    sd.reset();
    init_card(sd);
    uint8_t r1 = send_cmd_r1(sd, 18, 3);
    bool tok1 = wait_token(sd);
    uint8_t b1[512] = {}; if (tok1) read_block(sd, b1);

    // CMD18-02: the inter-block separator must eventually produce
    // another 0xFE token before the NEXT block's data.
    bool tok2 = wait_token(sd, 32);
    uint8_t b2[512] = {}; if (tok2) read_block(sd, b2);

    bool tok3 = wait_token(sd, 32);
    uint8_t b3[512] = {}; if (tok3) read_block(sd, b3);

    // CMD18-03: CMD12 mid-stream must leave the card in a state where
    // a subsequent CMD17 (with NO card re-init and NO CS deassert)
    // still works.  Reviewer nit 2: previous version did reset +
    // init_card between CMD12 and CMD17, which wiped the state under
    // test.  This version only does the CMD12 stop + a CS bounce
    // (matching what the firmware's disk_read tail does via
    // deselect()).
    (void)send_cmd_r1(sd, 12, 0);
    sd.deselect();

    uint8_t r1_post = send_cmd_r1(sd, 17, 5);
    bool tok_post = wait_token(sd);
    uint8_t post[512] = {}; if (tok_post) read_block(sd, post);
    sd.deselect();

    check("CMD18-01",
          "CMD18 first block at sector=3 has correct identity bytes",
          (r1 == 0x00) && tok1
              && b1[0] == 0x03 && b1[1] == 0x00
              && b1[2] == 0x00 && b1[3] == 0x00,
          "r1=" + std::to_string(r1) +
          " tok=" + (tok1 ? "1" : "0") +
          " b0=" + std::to_string(b1[0]));
    check("CMD18-02",
          "CMD18 second and third streamed blocks cover sector+1 and +2",
          tok2 && tok3
              && b2[0] == 0x04 && b3[0] == 0x05,
          "tok2=" + std::string(tok2 ? "1" : "0") +
          " tok3=" + std::string(tok3 ? "1" : "0") +
          " b2_0=" + std::to_string(b2[0]) +
          " b3_0=" + std::to_string(b3[0]));
    check("CMD18-03",
          "CMD12 aborts CMD18 stream cleanly; card ready for subsequent CMD17",
          (r1_post == 0x00) && tok_post && post[0] == 0x05,
          "r1_post=" + std::to_string(r1_post) +
          " tok_post=" + (tok_post ? "1" : "0") +
          " post0=" + std::to_string(post[0]));
}

static void test_cmd18_end_of_image(SdCardDevice& sd) {
    // CMD18-06: Starting CMD18 two sectors before end-of-image
    // (image is 16 sectors; start at sector 14) must cleanly stream
    // sectors 14 and 15 and then terminate — no garbage, no infinite
    // 0xFE-emission, and the card must go back to IDLE so a follow-up
    // CMD17 on the same card works.  Covers the multi_block_ past-end
    // warn+IDLE branch in send().
    sd.reset();
    init_card(sd);
    uint8_t r1 = send_cmd_r1(sd, 18, 14);
    bool tok14 = wait_token(sd);
    uint8_t b14[512] = {}; if (tok14) read_block(sd, b14);
    bool tok15 = wait_token(sd, 32);
    uint8_t b15[512] = {}; if (tok15) read_block(sd, b15);

    // Now drain a few more bytes — should be 0xFF (IDLE), NOT another
    // 0xFE token.  If our end-of-image guard is broken, the host would
    // see a bogus 0xFE followed by garbage data and fail downstream.
    bool seen_spurious_token = false;
    for (int i = 0; i < 16; ++i) {
        if (spi_read(sd) == 0xFE) { seen_spurious_token = true; break; }
    }

    // CS bounce to clean up before next command (matches host path).
    sd.deselect();

    // A fresh CMD17 after the end-of-image termination should still work.
    uint8_t r1_after = send_cmd_r1(sd, 17, 2);
    bool tok_after = wait_token(sd);
    uint8_t after[512] = {}; if (tok_after) read_block(sd, after);
    sd.deselect();

    check("CMD18-06",
          "CMD18 that hits end-of-image (sectors 14..15) terminates "
          "cleanly; no spurious token; follow-up CMD17 works",
          (r1 == 0x00)
              && tok14 && b14[0] == 0x0E
              && tok15 && b15[0] == 0x0F
              && !seen_spurious_token
              && (r1_after == 0x00) && tok_after && after[0] == 0x02,
          "r1=" + std::to_string(r1) +
          " tok14=" + (tok14 ? "1" : "0") +
          " b14_0=" + std::to_string(b14[0]) +
          " tok15=" + (tok15 ? "1" : "0") +
          " b15_0=" + std::to_string(b15[0]) +
          " spurious=" + (seen_spurious_token ? "1" : "0") +
          " r1_after=" + std::to_string(r1_after) +
          " after_0=" + std::to_string(after[0]));
}

static void test_cmd18_cs_deassert_aborts(SdCardDevice& sd) {
    // CMD18-04: CS deassert mid-stream no longer kills the card state
    // outright (see CMD18-05), but a full reset + re-init afterwards must
    // still leave a clean card: a fresh CMD17 works.
    sd.reset();
    init_card(sd);
    (void)send_cmd_r1(sd, 18, 2);
    (void)wait_token(sd);
    // Read partial data; abort mid-block by deselecting.
    for (int i = 0; i < 64; ++i) (void)spi_read(sd);
    sd.deselect();

    // Re-select and re-issue CMD17 at a new sector.
    sd.reset();
    init_card(sd);
    uint8_t r1 = send_cmd_r1(sd, 17, 7);
    bool tok = wait_token(sd);
    uint8_t b[512] = {}; if (tok) read_block(sd, b);
    sd.deselect();

    check("CMD18-04",
          "CS deassert during CMD18 stream aborts cleanly; CMD17 afterward works",
          (r1 == 0x00) && tok && b[0] == 0x07,
          "r1=" + std::to_string(r1) +
          " tok=" + (tok ? "1" : "0") +
          " b0=" + std::to_string(b[0]));
}

static void test_nac_gap(SdCardDevice& sd) {
    // SD-NAC-01: after CMD17's R1, the very next byte on the bus must be
    // an idle 0xFF (Nac read-access gap, SD Physical Layer Simplified
    // Spec § 7.5.2 — a real card ALWAYS needs ≥1 byte of access time
    // before the start-of-block token), and the 0xFE token must follow.
    // Pre-GH#84-fix the byte right after R1 was the 0xFE token itself.
    sd.reset();
    init_card(sd);
    uint8_t r1 = send_cmd_r1(sd, 17, 1);
    uint8_t gap = spi_read(sd);          // byte immediately after R1
    bool tok = wait_token(sd);           // token must still arrive after gap
    uint8_t buf[512] = {};
    if (tok) read_block(sd, buf);
    sd.deselect();
    check("SD-NAC-01",
          "CMD17: >=1 idle (0xFF) Nac gap byte between R1 and 0xFE token",
          (r1 == 0x00) && gap == 0xFF && tok && buf[0] == 0x01,
          "r1=" + std::to_string(r1) + " gap=" + std::to_string(gap) +
          " tok=" + (tok ? "1" : "0") + " b0=" + std::to_string(buf[0]));

    // SD-NAC-02: same contract on CMD18's FIRST block (the between-blocks
    // path already emitted a 0xFF filler before each subsequent token;
    // the first block was the one missing it).
    sd.reset();
    init_card(sd);
    r1 = send_cmd_r1(sd, 18, 3);
    gap = spi_read(sd);
    tok = wait_token(sd);
    uint8_t b1[512] = {};
    if (tok) read_block(sd, b1);
    (void)send_cmd_r1(sd, 12, 0);        // stop stream
    sd.deselect();
    check("SD-NAC-02",
          "CMD18 first block: >=1 idle (0xFF) Nac gap byte before 0xFE token",
          (r1 == 0x00) && gap == 0xFF && tok && b1[0] == 0x03,
          "r1=" + std::to_string(r1) + " gap=" + std::to_string(gap) +
          " tok=" + (tok ? "1" : "0") + " b0=" + std::to_string(b1[0]));

    // SD-NAC-03: the GH #84 host idiom. Atic Atac Next's command sender
    // polls for R1 and then clocks EXACTLY ONE extra byte before
    // returning; its data reader then token-polls from scratch. On a
    // real card the extra clock eats a Nac 0xFF; with the pre-fix
    // zero-gap emission it ate the 0xFE token, the token-poll consumed
    // all of block 0 as non-token bytes and synced on block 1's token —
    // shifting the whole stream one sector (RAM[k] = file[k+1]).
    // Assert the first delivered block is STILL the requested sector.
    sd.reset();
    init_card(sd);
    r1 = send_cmd_r1(sd, 18, 3);
    (void)spi_read(sd);                  // the game's one-byte flush after R1
    tok = wait_token(sd);
    uint8_t f1[512] = {};
    if (tok) read_block(sd, f1);
    (void)send_cmd_r1(sd, 12, 0);
    sd.deselect();
    check("SD-NAC-03",
          "CMD18 with one host flush byte after R1 still delivers the FIRST requested sector",
          (r1 == 0x00) && tok && f1[0] == 0x03,
          "r1=" + std::to_string(r1) + " tok=" + (tok ? "1" : "0") +
          " b0=" + std::to_string(f1[0]) + " (b0==4 => one-sector shift)");

    // SD-NAC-04: same § 7.5.2 contract on CMD9 SEND_CSD (GH #98 — the
    // #84 fix reviewer spotted that the CSD/CID block reads still emitted
    // R1 and 0xFE back-to-back). Byte after R1 must be an idle 0xFF, the
    // token must still follow, and the payload must still be the CSD
    // (CSD_STRUCTURE=01 -> first byte 0x40, SD spec § 5.3.3).
    sd.reset();
    init_card(sd);
    r1 = send_cmd_r1(sd, 9, 0);
    gap = spi_read(sd);
    tok = wait_token(sd);
    uint8_t csd0 = tok ? spi_read(sd) : 0;
    for (int i = 0; i < 15 + 2 && tok; ++i) (void)spi_read(sd);  // rest + CRC
    sd.deselect();
    check("SD-NAC-04",
          "CMD9 SEND_CSD: >=1 idle (0xFF) Nac gap byte between R1 and 0xFE token",
          (r1 == 0x00) && gap == 0xFF && tok && csd0 == 0x40,
          "r1=" + std::to_string(r1) + " gap=" + std::to_string(gap) +
          " tok=" + (tok ? "1" : "0") + " csd0=" + std::to_string(csd0));

    // SD-NAC-05: same contract on CMD10 SEND_CID. Payload check: CID[0] is
    // the Manufacturer ID 0x03 (SD spec § 5.2).
    sd.reset();
    init_card(sd);
    r1 = send_cmd_r1(sd, 10, 0);
    gap = spi_read(sd);
    tok = wait_token(sd);
    uint8_t cid0 = tok ? spi_read(sd) : 0;
    for (int i = 0; i < 15 + 2 && tok; ++i) (void)spi_read(sd);  // rest + CRC
    sd.deselect();
    check("SD-NAC-05",
          "CMD10 SEND_CID: >=1 idle (0xFF) Nac gap byte between R1 and 0xFE token",
          (r1 == 0x00) && gap == 0xFF && tok && cid0 == 0x03,
          "r1=" + std::to_string(r1) + " gap=" + std::to_string(gap) +
          " tok=" + (tok ? "1" : "0") + " cid0=" + std::to_string(cid0));
}

static void test_cmd18_stream_survives_deselect(SdCardDevice& sd) {
    // CMD18-05 (NextZXOS-boot fix, 2026-07-10): an open CMD18 stream is
    // PAUSED, not aborted, by CS deassert. NextZXOS's esxDOS driver keeps
    // one CMD18 stream open across driver calls: it reads block N,
    // deselects, and later reselects + token-polls for block N+1 WITHOUT
    // sending any command. Pre-fix jnext aborted the stream in deselect(),
    // so the resumed poll saw endless $FF → esxDOS timeout (error 2) → the
    // native NextZXOS boot died at a RET-to-$0000 sentinel trap.
    sd.reset();
    init_card(sd);
    (void)send_cmd_r1(sd, 18, 2);
    (void)wait_token(sd);
    uint8_t b2[512] = {}; read_block(sd, b2);      // consume block @2 + CRC

    sd.deselect();                                  // driver releases CS

    // Reselect: continue the SAME stream — no command. The card must
    // deliver the next block (sector 3) after idle filler + 0xFE token.
    bool tok = wait_token(sd);
    uint8_t b3[512] = {}; if (tok) read_block(sd, b3);

    // CMD12 closes the stream properly.
    (void)send_cmd_r1(sd, 12, 0);
    sd.deselect();

    check("CMD18-05",
          "open CMD18 stream survives CS deassert; next block streams on "
          "reselect without a command (esxDOS cross-call streaming)",
          (b2[0] == 0x02) && tok && (b3[0] == 0x03),
          std::string("b2_0=") + std::to_string(b2[0]) +
          " tok=" + (tok ? "1" : "0") +
          " b3_0=" + std::to_string(b3[0]));
}

// ─── New: CMD13 SEND_STATUS R2 response ─────────────────────────────────

static void test_cmd13_status(SdCardDevice& sd) {
    // SD-02: CMD13 returns R1 followed by R2 (2-byte response).
    // After reading the first non-0xFF byte (R1), the next byte read MUST
    // be R2 (no further command needed, no other 0xFF padding).
    sd.reset();
    init_card(sd);

    // Inline the send-and-poll so we can capture R1 and the IMMEDIATELY-
    // following byte (R2) without losing it to send_cmd_r1's discard.
    spi_write(sd, 0x40 | 13);
    spi_write(sd, 0x00);
    spi_write(sd, 0x00);
    spi_write(sd, 0x00);
    spi_write(sd, 0x00);
    spi_write(sd, 0x95);

    uint8_t r1 = 0xFF;
    for (int i = 0; i < 16; ++i) {
        uint8_t b = spi_read(sd);
        if (b != 0xFF) { r1 = b; break; }
    }
    // Next byte MUST be R2 (the second byte of the R2 response).  resp_buf_
    // for CMD13 is { NCR=0xFF, R1, R2 } so the very next send() call returns
    // R2.
    uint8_t r2 = spi_read(sd);
    sd.deselect();

    check("SD-02",
          "CMD13 SEND_STATUS returns R2 (2-byte): R1=0x00 then R2=0x00",
          r1 == 0x00 && r2 == 0x00,
          "r1=" + std::to_string(r1) + " r2=" + std::to_string(r2));
}

// ─── New: CMD16 SET_BLOCKLEN ack ────────────────────────────────────────

static void test_cmd16_set_blocklen(SdCardDevice& sd) {
    // SD-12: CMD16 accept/reject split.
    //
    // SD Phys Layer Simplified Spec § 4.3.2 names exactly one error case for
    // SET_BLOCKLEN, and it is the same one in both capacity classes: "if block
    // length is set larger than 512 Bytes, the card sets the BLOCK_LEN_ERROR
    // bit". A length inside 1..512 is accepted (on a Standard Capacity card it
    // takes effect; on a High Capacity card it is accepted but the transfer
    // length stays 512 — see SDSC-CMD16-01 / SDSC-CMD16-03).
    //
    // GH #94: this row used to assert that arg=256 came back with the
    // illegal-command bit, which is neither of the two things the spec
    // describes. The over-long case is now asserted instead, and the R1
    // carrier is bit 6 PARAMETER_ERROR — § 7.3.2.1 Table 7-9 defines it as
    // "the command's argument (e.g. address, block length) was outside the
    // allowed range for this card", which names the field.
    sd.reset();
    init_card(sd);
    uint8_t r1_ok = send_cmd_r1(sd, 16, 512);
    sd.deselect();

    // Must keep card initialized for the second sub-test.  The reset below
    // would clear that, so re-init.
    sd.reset();
    init_card(sd);
    uint8_t r1_bad = send_cmd_r1(sd, 16, 1024);
    sd.deselect();

    check("SD-12",
          "CMD16 SET_BLOCKLEN: arg=512 ack (R1=0x00); arg=1024 (>512) is "
          "BLOCK_LEN_ERROR → R1 bit 6 PARAMETER_ERROR (§ 4.3.2, § 7.3.2.1)",
          r1_ok == 0x00 && (r1_bad & 0x40) != 0,
          "r1_ok=" + std::to_string(r1_ok) +
          " r1_bad=" + std::to_string(r1_bad));
}

// ─── New: CMD23 SET_BLOCK_COUNT ack ─────────────────────────────────────

static void test_cmd23_block_count(SdCardDevice& sd) {
    // SD-13: CMD23 acks (R1=0x00) without disturbing subsequent state.
    // We verify the ack and then that a subsequent CMD17 still works.
    sd.reset();
    init_card(sd);
    uint8_t r1 = send_cmd_r1(sd, 23, 10);

    // Now issue CMD17 sector=4 — must still return correct identity bytes.
    uint8_t r1_post = send_cmd_r1(sd, 17, 4);
    bool tok = wait_token(sd);
    uint8_t b[512] = {}; if (tok) read_block(sd, b);
    sd.deselect();

    check("SD-13",
          "CMD23 SET_BLOCK_COUNT acks (R1=0x00); subsequent CMD17 still works",
          r1 == 0x00 && r1_post == 0x00 && tok && b[0] == 0x04,
          "r1=" + std::to_string(r1) +
          " r1_post=" + std::to_string(r1_post) +
          " tok=" + (tok ? "1" : "0") +
          " b0=" + std::to_string(b[0]));
}

// ─── Post-write BUSY window (GH #177) ───────────────────────────────────

// Replays the EXACT poll esxdos runs after a CMD24 data phase
// (enNxtmmc.rom $1FB9):
//
//     $1FB9  CALL $1F3D    ; read until a non-$FF byte, giving up after 12800
//     $1FBC  AND A
//     $1FBD  JR Z,$1FB9    ; 0x00 => still busy, go round again
//
// so $FF means "keep polling", 0x00 means "still busy", and ONLY a byte that
// is neither ends the wait. Returns the number of SPI reads it took, or -1 if
// it hit the firmware's own 12800-read timeout.
static int esxdos_wait_busy(SdCardDevice& sd) {
    int reads = 0;
    for (int outer = 0; outer < 64; ++outer) {         // $1FBD retry envelope
        uint8_t a = 0xFF;
        int i = 0;
        for (; i < 12800; ++i) {                        // $1F3D: LD BC,$0032
            a = spi_read(sd);
            ++reads;
            if (a != 0xFF) break;
        }
        if (i == 12800) return -1;                      // firmware timed out
        if (a != 0x00) return reads;                    // busy ended
    }
    return -1;
}

static void test_write_busy_window(SdCardDevice& sd) {
    // SD-BUSY-01..03 (GH #177). SD Physical Layer Simplified Spec § 7.3.3.1:
    // after the data-response token, a card that ACCEPTED the block holds
    // DataOut low while it programs, and releases it when programming ends.
    //
    // jnext used to skip the busy phase entirely and go straight back to the
    // 0xFF idle level. That is not "an infinitely fast card" — it is a card
    // that never emits a signal the host is waiting for, and it cost ~44% of
    // all emulated CPU time during a NextSync transfer, because esxdos spun
    // its full 12800-read timeout on EVERY sector write before falling back
    // to CMD13.
    //
    // Three properties, and the third is the one that actually binds:
    //   SD-BUSY-01  busy is ASSERTED (0x00) right after the 0x05 token;
    //   SD-BUSY-02  busy ENDS with a partial byte — neither 0x00 nor 0xFF —
    //               because the card releases DataOut part-way through a byte,
    //               after which the line idles at 0xFF;
    //   SD-BUSY-03  the firmware's own poll loop therefore terminates in a
    //               handful of reads instead of timing out.
    //
    // A card emitting 0x00 -> 0xFF with no partial byte would satisfy
    // SD-BUSY-01 and still hang the firmware, which is why SD-BUSY-02 tests
    // the release byte's VALUE and not merely that the run of 0x00 ended.
    sd.reset();
    init_card(sd);

    uint8_t pattern[512];
    for (int i = 0; i < 512; ++i) pattern[i] = static_cast<uint8_t>(i ^ 0x3C);

    const uint8_t r1 = send_cmd_r1(sd, 24, 12);
    spi_write(sd, 0xFE);
    for (int i = 0; i < 512; ++i) spi_write(sd, pattern[i]);
    spi_write(sd, 0xFF);
    spi_write(sd, 0xFF);

    // Consume up to the data-response token.
    uint8_t token = 0xFF;
    for (int i = 0; i < 32; ++i) {
        uint8_t b = spi_read(sd);
        if (b != 0xFF) { token = b; break; }
    }

    // The very next byte must be the asserted busy level.
    const uint8_t first_busy = spi_read(sd);

    // Walk to the end of the busy run and capture the byte that ends it.
    uint8_t release = 0x00;
    int busy_len = 1;
    for (int i = 0; i < 4096 && release == 0x00; ++i) {
        release = spi_read(sd);
        if (release == 0x00) ++busy_len;
    }
    const uint8_t after_release = spi_read(sd);
    sd.deselect();

    check("SD-BUSY-01",
          "CMD24 accepted: the byte after the 0x05 data-response token is 0x00 "
          "(card drives DataOut low while programming, SD spec 7.3.3.1)",
          r1 == 0x00 && token == 0x05 && first_busy == 0x00,
          "r1=" + std::to_string(r1) + " token=" + std::to_string(token) +
          " first_busy=" + std::to_string(first_busy));

    check("SD-BUSY-02",
          "the busy window ends with a PARTIAL byte (neither 0x00 nor 0xFF) — "
          "DataOut is released part-way through a byte — and the line idles at "
          "0xFF afterwards",
          release != 0x00 && release != 0xFF && after_release == 0xFF,
          "release=" + std::to_string(release) + " busy_len=" +
          std::to_string(busy_len) + " after=" + std::to_string(after_release));

    // Now the property that motivated the whole thing: run the firmware's own
    // loop against a fresh write and require it to finish, quickly.
    sd.reset();
    init_card(sd);
    (void)send_cmd_r1(sd, 24, 13);
    spi_write(sd, 0xFE);
    for (int i = 0; i < 512; ++i) spi_write(sd, pattern[i]);
    spi_write(sd, 0xFF);
    spi_write(sd, 0xFF);
    for (int i = 0; i < 32; ++i) if (spi_read(sd) == 0x05) break;   // eat the token
    const int reads = esxdos_wait_busy(sd);
    sd.deselect();

    check("SD-BUSY-03",
          "esxdos's post-write busy poll (enNxtmmc.rom $1FB9) completes in a "
          "handful of SPI reads instead of hitting its 12800-read timeout",
          reads > 0 && reads <= 16,
          "reads=" + std::to_string(reads) +
          (reads < 0 ? " (FIRMWARE TIMEOUT)" : ""));
}

static void test_write_busy_cs_deassert(SdCardDevice& sd) {
    // SD-BUSY-05 (GH #177 review). The busy window does NOT survive a CS
    // deassert, and that is deliberate — this row exists so a future change
    // cannot quietly assume it does.
    //
    // A real card keeps programming across CS and resumes signalling busy on
    // reselect ONLY because programming takes real time. jnext models it as
    // instantaneous (kWriteBusyBytes), so by the time the host reselects the
    // write has notionally completed and "not busy" ($FF) is the honest
    // answer; carrying the window across CS would report busy after the fact.
    //
    // Nothing regresses either way: in enNxtmmc.rom's only write routine
    // ($1F92) the sole CS-deassert is at the shared exit $1F79, AFTER the busy
    // poll resolves — so the firmware never takes this path. The row pins the
    // property, it does not bless a firmware behaviour.
    sd.reset();
    init_card(sd);

    uint8_t pattern[512];
    for (int i = 0; i < 512; ++i) pattern[i] = static_cast<uint8_t>(i ^ 0x5C);

    (void)send_cmd_r1(sd, 24, 14);
    spi_write(sd, 0xFE);
    for (int i = 0; i < 512; ++i) spi_write(sd, pattern[i]);
    spi_write(sd, 0xFF);
    spi_write(sd, 0xFF);
    for (int i = 0; i < 32; ++i) if (spi_read(sd) == 0x05) break;   // eat the token

    // Drop CS between the data-response token and the busy poll, then reselect
    // and read. The window is gone: the card reports idle, not busy.
    sd.deselect();
    uint8_t after_cs[4];
    for (auto& b : after_cs) b = spi_read(sd);
    sd.deselect();

    bool all_idle = true;
    for (uint8_t b : after_cs) if (b != 0xFF) all_idle = false;

    check("SD-BUSY-05",
          "a CS deassert ENDS the post-write busy window — on reselect the "
          "card reads $FF (programming is modelled as instantaneous, so it has "
          "already completed); the firmware never takes this path",
          all_idle,
          "after_cs=" + std::to_string(after_cs[0]) + "," +
          std::to_string(after_cs[1]) + "," + std::to_string(after_cs[2]) +
          "," + std::to_string(after_cs[3]));
}

static void test_write_busy_not_after_reject() {
    // SD-BUSY-04 (GH #177). The mirror image of SD-BUSY-01: a block the card
    // REJECTED is never programmed, so no busy phase may follow it. SD Phys
    // Layer Simplified Spec § 7.3.3.1 ties the busy window to the card
    // "receiving and writing" the data; § 7.3.3.3's error tokens (0x0D here,
    // via a read-only mount) mean nothing was written.
    //
    // Without this row, "always assert busy" would pass SD-BUSY-01..03 and be
    // wrong — it would invent a programming delay for a write that never
    // happened.
    std::string img = make_image(16);
    SdCardDevice ro;
    const bool mounted = ro.mount(img, /*read_only=*/true);
    init_card(ro);

    (void)send_cmd_r1(ro, 24, 4);
    spi_write(ro, 0xFE);
    for (int i = 0; i < 512; ++i) spi_write(ro, 0x5A);
    spi_write(ro, 0xFF);
    spi_write(ro, 0xFF);

    uint8_t token = 0xFF;
    for (int i = 0; i < 32; ++i) {
        uint8_t b = spi_read(ro);
        if (b != 0xFF) { token = b; break; }
    }
    const uint8_t next1 = spi_read(ro);
    const uint8_t next2 = spi_read(ro);
    ro.deselect();
    ro.unmount();
    std::remove(img.c_str());

    check("SD-BUSY-04",
          "a REJECTED CMD24 (0x0D write-error token) is NOT followed by a busy "
          "window — nothing was programmed, so the line stays idle at 0xFF",
          mounted && token == 0x0D && next1 == 0xFF && next2 == 0xFF,
          "token=" + std::to_string(token) + " next1=" + std::to_string(next1) +
          " next2=" + std::to_string(next2));
}

// ─── What changes under a mounted image from outside jnext (GH #558) ───────
//
// Oracle: the owner's amendment (2026-11-25): with a writes file bound, an in-place rewrite of the image (hdfmonkey,
// mtools, a loop mount) leaves the writes file not fitting the image, so it is warned about, once; a plain image is
// written by the guest and the manager themselves (its time moves), so a time change there is not a warning; a resize
// is a warning in any mode, and the card keeps its mount-time size.
static void test_outside_change() {
    namespace fs = std::filesystem;
    auto bind_journal = [](const std::string& img) {
        sd_write_journal::Binding b;
        b.bytes = fs::file_size(img);
        b.sha256.fill(0x2B);
        std::string why;
        return sd_write_journal::bind(img, img + ".jsdw", b, false, why);
    };
    using OC = SdCardDevice::OutsideChange;
    // SDCOH-07
    {
        const std::string wimg = make_image(8);
        const bool bound = bind_journal(wimg);
        SdCardDevice w;
        w.mount(wimg, false);
        const OC fresh = w.outside_change();
        std::error_code ec;
        fs::last_write_time(wimg, fs::last_write_time(wimg, ec) + std::chrono::seconds(30), ec);   // same size, another time
        const OC first = w.outside_change();
        const OC again = w.outside_change();
        // control: a plain mount ignores the time, and so does a guest write (which changes it itself)
        const std::string pimg = make_image(8);
        SdCardDevice p;
        p.mount(pimg, false);
        init_card(p);
        fs::last_write_time(pimg, fs::last_write_time(pimg, ec) + std::chrono::seconds(30), ec);
        const OC plain_time = p.outside_change();
        (void)send_cmd_r1(p, 24, 3);
        spi_write(p, 0xFE);
        for (int i = 0; i < 512; ++i) spi_write(p, 0x5A);
        spi_write(p, 0xFF);
        spi_write(p, 0xFF);
        p.deselect();
        const OC plain_write = p.outside_change();
        w.unmount();
        p.unmount();
        sd_write_journal::forget_all_for_test();
        std::remove(wimg.c_str());
        std::remove((wimg + ".jsdw").c_str());
        std::remove(pimg.c_str());
        check("SDCOH-07", "with a writes file bound, the image's time changing in place (same size) is reported as Rewritten exactly once (latched); a plain mount reports nothing for a time change or for the guest's own write",
              bound && fresh == OC::None && first == OC::Rewritten && again == OC::None && plain_time == OC::None && plain_write == OC::None,
              std::to_string(static_cast<int>(first)) + std::to_string(static_cast<int>(again)) + std::to_string(static_cast<int>(plain_time)) +
                  std::to_string(static_cast<int>(plain_write)));
    }
    // SDCOH-09
    {
        bool all = true;
        std::string detail;
        for (int mode = 0; mode < 2; ++mode) {
            const std::string img = make_image(8);
            if (mode == 1 && !bind_journal(img)) all = false;
            SdCardDevice d;
            d.mount(img, false);
            init_card(d);
            const auto size = fs::file_size(img);
            std::error_code ec;
            const auto mt0 = fs::last_write_time(img, ec);
            fs::resize_file(img, size + 512, ec);   // grown by one sector
            fs::last_write_time(img, mt0 + std::chrono::seconds(30), ec);   // a tool's write moves the time (a coarse filesystem clock might not)
            // the first kind seen is Resized; with a writes file the changed time is a second kind (Rewritten), once
            const OC grown = d.outside_change();
            const OC grown_again = d.outside_change();
            const OC grown_third = d.outside_change();
            // the card keeps the mount-time size: the sector past the old end is still refused
            const uint8_t past_end = send_cmd_r1(d, 17, 8);
            d.deselect();
            fs::resize_file(img, size, ec);          // and truncated back: the kind is latched, nothing more is said
            const OC back = d.outside_change();   // the truncation's time change: Rewritten was already given, so nothing
            d.unmount();
            sd_write_journal::forget_all_for_test();
            std::remove(img.c_str());
            std::remove((img + ".jsdw").c_str());
            const bool ok = grown == OC::Resized && (mode == 1 ? grown_again == OC::Rewritten : grown_again == OC::None) &&
                            grown_third == OC::None && past_end != 0x00 && back == OC::None;
            all = all && ok;
            detail += std::to_string(static_cast<int>(grown)) + std::to_string(static_cast<int>(grown_again)) + std::to_string(static_cast<int>(grown_third)) + (past_end != 0 ? "r" : "R") +
                      std::to_string(static_cast<int>(back)) + " ";
        }
        check("SDCOH-09", "an image resized under a mounted card is reported as Resized once, on a plain mount and with a writes file; the card keeps its mount-time size (the sector past the old end is still refused)",
              all, detail);
    }
}

// ─── Read-only mount (GH #77, --sdcard-readonly) ────────────────────────

static void test_readonly_mount() {
    // SD-RO-01/02: `mount(path, read_only=true)` opens the host file
    // read-only ON PURPOSE, so the emulated machine sees a write-protected
    // card. This is the deliberate form of the accidental fallback that
    // mount() has always had when the file is not writable, and it shares
    // that path's outcome: the card refuses the block at the commit point
    // without handing it to the host stream (GH #455), and CMD24 emits the
    // 0x0D "data rejected due to write error" token per SD Physical Layer
    // Simplified Spec § 7.3.3.3 instead of 0x05 "data accepted".
    //
    // Two properties, and both matter — a card that merely discarded the
    // write while answering 0x05 would satisfy the second and lie about the
    // first:
    //   SD-RO-01  the card REPORTS the write error (0x0D, not 0x05);
    //   SD-RO-02  the host file is byte-identical afterwards.
    std::string img = make_image(8);

    // Capture the original sector-8-adjacent content (sector 4 is used here
    // so this row cannot be confused with SD-14's sector 8).
    auto read_sector4 = [&img]() {
        std::ifstream f(img, std::ios::binary);
        f.seekg(4 * 512, std::ios::beg);
        std::string b(512, '\0');
        f.read(&b[0], 512);
        return b;
    };
    const std::string before = read_sector4();

    SdCardDevice ro;
    const bool mounted = ro.mount(img, /*read_only=*/true);
    init_card(ro);

    // CMD24 sector=4 with a pattern that cannot occur in the fixture
    // (make_image fills byte i with (s + i) & 0xFF; 0x5A everywhere is not
    // that for any s), so a silent partial write would still be detected.
    uint8_t r1_wr = send_cmd_r1(ro, 24, 4);
    spi_write(ro, 0xFE);
    for (int i = 0; i < 512; ++i) spi_write(ro, 0x5A);
    spi_write(ro, 0xFF);
    spi_write(ro, 0xFF);

    uint8_t resp = 0xFF;
    for (int i = 0; i < 32; ++i) {
        uint8_t b = spi_read(ro);
        if (b != 0xFF) { resp = b; break; }
    }
    ro.deselect();
    ro.unmount();

    const std::string after = read_sector4();
    std::remove(img.c_str());

    check("SD-RO-01",
          "read-only mount: CMD24 is REJECTED with the 0x0D write-error token "
          "(SD spec 7.3.3.3), not accepted with 0x05",
          mounted && r1_wr == 0x00 && resp == 0x0D,
          "mounted=" + std::string(mounted ? "1" : "0") +
          " r1_wr=" + std::to_string(r1_wr) +
          " resp=0x" + [&]{ char b[8]; std::snprintf(b, sizeof b, "%02X", resp); return std::string(b); }());

    check("SD-RO-02",
          "read-only mount: the host image is byte-identical after a rejected "
          "CMD24 — the write is not silently applied",
          before == after && !before.empty(),
          "identical=" + std::string(before == after ? "1" : "0") +
          " len=" + std::to_string(before.size()));
}

// ─── GH #558: write_protected() ──────────────────────────────────────────
//
// Oracle: the contract of mount() above (GH #77): `read_only` or a failed read-write open makes the
// card write-protected; a journal-bound mount follows the caller's `read_only`; unmount clears it.
static void test_write_protected() {
    const std::string img = make_image(8);
    bool rw_false = false, ro_true = false, jr_true = false, jrw_false = false, after_unmount = false,
         unmounted_false = false, remount_false = false;
    {
        SdCardDevice d;
        unmounted_false = !d.write_protected();
        d.mount(img);
        rw_false = !d.write_protected();
        d.unmount();
        after_unmount = !d.write_protected();
        d.mount(img, true);
        ro_true = d.write_protected();
        d.unmount();
        d.mount(img);
        remount_false = !d.write_protected();
        d.unmount();
    }
    {
        const std::string jf = img + ".sdw";
        std::remove(jf.c_str());
        sd_write_journal::forget_all_for_test();
        sd_write_journal::Binding b;
        b.bytes = std::filesystem::file_size(img);
        b.sha256.fill(0x5C);
        std::string why;
        const bool bound = sd_write_journal::bind(img, jf, b, false, why);
        SdCardDevice d;
        d.mount(img, true);
        jr_true = bound && d.write_protected();
        d.unmount();
        d.mount(img, false);
        jrw_false = bound && !d.write_protected();
        d.unmount();
        sd_write_journal::forget_all_for_test();
        std::remove(jf.c_str());
    }
    std::remove(img.c_str());
    check("SDWP-01",
          "write_protected(): false unmounted and for a read-write mount, true for mount(path, true), "
          "true for a journal-bound read-only mount and false for a journal-bound read-write one, false "
          "after unmount and after a read-write remount",
          unmounted_false && rw_false && after_unmount && ro_true && jr_true && jrw_false && remount_false,
          std::string("unm=") + (unmounted_false ? "1" : "0") + " rw=" + (rw_false ? "1" : "0") +
              " aft=" + (after_unmount ? "1" : "0") + " ro=" + (ro_true ? "1" : "0") +
              " jr=" + (jr_true ? "1" : "0") + " jrw=" + (jrw_false ? "1" : "0") +
              " re=" + (remount_false ? "1" : "0"));
}

// ─── GH #455: a read-only card refuses the block before the host stream ──
//
// Oracle: SD Physical Layer Simplified Spec 9.10, 4.3.4 (a write to a
// protected area is aborted, nothing is programmed) and 7.3.3.1 (data response
// 0x0D "write error"; a rejected block has no busy phase). The Next has no
// write-protect pin (SPI only), so a card it cannot write is a card with
// internal write protection, which is what --sdcard-readonly models.

// One CMD24 of `sector` filled with `fill`. Returns the data response token;
// `after` receives the byte that follows it (0x00 would be a busy phase).
static uint8_t ro_cmd24(SdCardDevice& sd, uint32_t sector, uint8_t fill,
                        uint8_t* after = nullptr) {
    (void)send_cmd_r1(sd, 24, sector);
    spi_write(sd, 0xFE);
    for (int i = 0; i < 512; ++i) spi_write(sd, fill);
    spi_write(sd, 0xFF);
    spi_write(sd, 0xFF);
    uint8_t resp = 0xFF;
    for (int i = 0; i < 32; ++i) {
        const uint8_t b = spi_read(sd);
        if (b != 0xFF) { resp = b; break; }
    }
    if (after) *after = spi_read(sd);
    sd.deselect();
    return resp;
}

// CMD17 of `sector`; true when R1 = 0, token 0xFE and the 512 bytes equal the
// make_image() fixture.
static bool ro_reads_fixture(SdCardDevice& sd, uint32_t sector) {
    if (send_cmd_r1(sd, 17, sector) != 0x00) return false;
    if (!wait_token(sd)) return false;
    uint8_t b[512];
    read_block(sd, b);
    sd.deselect();
    for (int i = 0; i < 512; ++i)
        if (b[i] != fixture_byte(sector * 512ull + i)) return false;
    return true;
}

static std::string ro_slurp(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)),
                       std::istreambuf_iterator<char>());
}

static bool ro_sector_is(const std::string& path, uint32_t sector, uint8_t fill) {
    const std::string all = ro_slurp(path);
    if (all.size() < (sector + 1) * 512ull) return false;
    for (int i = 0; i < 512; ++i)
        if (static_cast<uint8_t>(all[sector * 512ull + i]) != fill) return false;
    return true;
}

static void test_readonly_guard() {
    // SD-RO-03 / SD-RO-04
    {
        std::string img = make_image(8);
        SdCardDevice ro;
        const bool m = ro.mount(img, /*read_only=*/true);
        init_card(ro);
        const std::uint64_t gen0 = SdCardDevice::host_write_generation();

        bool tokens_ok = true, no_busy = true;
        std::string tok;
        for (uint32_t sec : {4u, 5u, 6u}) {
            uint8_t after = 0;
            const uint8_t r = ro_cmd24(ro, sec, 0x5A, &after);
            tokens_ok = tokens_ok && r == 0x0D;
            no_busy = no_busy && after == 0xFF;
            char t[16]; std::snprintf(t, sizeof t, "%02X/%02X ", r, after);
            tok += t;
        }
        bool reads_ok = true;
        for (uint32_t sec : {4u, 1u, 7u}) reads_ok = reads_ok && ro_reads_fixture(ro, sec);

        // CMD18 from sector 3, three blocks.
        bool stream_ok = send_cmd_r1(ro, 18, 3) == 0x00;
        for (uint32_t k = 0; stream_ok && k < 3; ++k) {
            if (!wait_token(ro)) { stream_ok = false; break; }
            uint8_t b[512];
            read_block(ro, b);
            for (int i = 0; i < 512; ++i)
                if (b[i] != fixture_byte((3 + k) * 512ull + i)) stream_ok = false;
        }
        (void)send_cmd_r1(ro, 12, 0);
        ro.deselect();

        check("SD-RO-03",
              "read-only card: repeated CMD24 answers 0x0D with no busy byte "
              "(SD spec 4.3.4, 7.3.3.1) and every sector, written or not, "
              "still reads back its original bytes by CMD17 and CMD18",
              m && tokens_ok && no_busy && reads_ok && stream_ok,
              "tokens=" + tok + " reads=" + std::to_string(reads_ok) +
              " stream=" + std::to_string(stream_ok));

        const std::uint64_t attempts = ro.stream_write_attempts_for_test();
        const std::uint64_t gen1 = SdCardDevice::host_write_generation();

        // Control: a RW card must move both observables, or the RO zeros
        // above prove nothing.
        std::string img2 = make_image(8);
        SdCardDevice rw;
        rw.mount(img2, false);
        init_card(rw);
        const std::uint64_t g2 = SdCardDevice::host_write_generation();
        const uint8_t r_rw = ro_cmd24(rw, 4, 0x5A);
        const std::uint64_t g3 = SdCardDevice::host_write_generation();

        check("SD-RO-04",
              "read-only card never hands a block to the host stream (0 write "
              "attempts) and never bumps the write generation; a read-write "
              "control card does both (1 attempt, accepted 0x05, generation +1)",
              attempts == 0 && gen1 == gen0 && r_rw == 0x05 &&
              rw.stream_write_attempts_for_test() == 1 && g3 == g2 + 1,
              "ro_attempts=" + std::to_string(attempts) +
              " ro_gen_delta=" + std::to_string(gen1 - gen0) +
              " rw_attempts=" + std::to_string(rw.stream_write_attempts_for_test()) +
              " rw_resp=" + std::to_string(r_rw));
        ro.unmount();
        rw.unmount();
        std::remove(img.c_str());
        std::remove(img2.c_str());
    }

    // SD-RO-05: the host file's bytes AND mtime.
    {
        namespace fs = std::filesystem;
        auto aged = [](const std::string& p) {
            fs::last_write_time(p, fs::file_time_type::clock::now() - std::chrono::hours(1));
            return fs::last_write_time(p);
        };
        std::string img = make_image(8);
        const auto t0 = aged(img);
        const std::string before = ro_slurp(img);
        {
            SdCardDevice ro;
            ro.mount(img, true);
            init_card(ro);
            for (uint32_t sec : {4u, 5u, 6u}) (void)ro_cmd24(ro, sec, 0x5A);
            ro.unmount();
        }
        const bool same_bytes = ro_slurp(img) == before;
        const bool same_time = fs::last_write_time(img) == t0;

        std::string img2 = make_image(8);
        const auto c0 = aged(img2);
        const std::string cbefore = ro_slurp(img2);
        {
            SdCardDevice rw;
            rw.mount(img2, false);
            init_card(rw);
            (void)ro_cmd24(rw, 4, 0x5A);
            rw.unmount();
        }
        const bool ctl_bytes = ro_slurp(img2) != cbefore;
        const bool ctl_time = fs::last_write_time(img2) != c0;

        check("SD-RO-05",
              "read-only card: the host file's bytes and mtime are unchanged "
              "after rejected CMD24s; a read-write control changes both "
              "(so both measures can see a write)",
              same_bytes && same_time && ctl_bytes && ctl_time && !before.empty(),
              "ro_bytes_same=" + std::to_string(same_bytes) +
              " ro_mtime_same=" + std::to_string(same_time) +
              " ctl_bytes_differ=" + std::to_string(ctl_bytes) +
              " ctl_mtime_differs=" + std::to_string(ctl_time));
        std::remove(img.c_str());
        std::remove(img2.c_str());
    }

    // SD-RO-06: read-only by FALLBACK (image not writable) is guarded too.
    {
        std::string img = make_image(8);
        SdCardDevice sd;
        bool mounted = false, env_ok = true;
        {
            DacCapsDropped caps;
            if (jtp::running_as_root() && !caps.drop()) {
                skip("SD-RO-06", "running as root and capset refused dropping CAP_DAC_OVERRIDE");
                env_ok = false;
            } else if (chmod(img.c_str(), 0444) != 0) {
                skip("SD-RO-06", "host chmod(0444) failed; cannot construct RO image");
                env_ok = false;
            } else {
                mounted = sd.mount(img);  // RW requested, falls back
            }
        }
        if (env_ok) {
            init_card(sd);
            const uint8_t r1 = ro_cmd24(sd, 4, 0x5A);
            const uint8_t r2 = ro_cmd24(sd, 5, 0x5A);
            const bool rd = ro_reads_fixture(sd, 4);
            check("SD-RO-06",
                  "image the host will not let us write (fallback read-only "
                  "mount): CMD24 answers 0x0D, no block reaches the stream, "
                  "and the card still reads its original bytes",
                  mounted && r1 == 0x0D && r2 == 0x0D &&
                  sd.stream_write_attempts_for_test() == 0 && rd,
                  "r1=" + std::to_string(r1) + " r2=" + std::to_string(r2) +
                  " attempts=" + std::to_string(sd.stream_write_attempts_for_test()) +
                  " read_ok=" + std::to_string(rd));
        }
        sd.unmount();
        chmod(img.c_str(), 0644);
        std::remove(img.c_str());
    }

    // SD-RO-07: the data phase began on ANOTHER card (snapshot restore).
    {
        std::string img = make_image(8);
        SdCardDevice a;
        a.mount(img, false);
        init_card(a);
        (void)send_cmd_r1(a, 24, 4);
        spi_write(a, 0xFE);
        for (int i = 0; i < 200; ++i) spi_write(a, 0x5A);

        StateWriter w;
        a.save_state(w);
        std::vector<uint8_t> buf(w.position());
        StateWriter w2(buf.data(), buf.size());
        a.save_state(w2);
        a.unmount();

        SdCardDevice b;
        b.mount(img, true);
        StateReader r(buf.data(), buf.size());
        b.load_state(r);
        for (int i = 0; i < 312; ++i) spi_write(b, 0x5A);
        spi_write(b, 0xFF);
        spi_write(b, 0xFF);
        uint8_t resp = 0xFF;
        for (int i = 0; i < 32; ++i) {
            const uint8_t x = spi_read(b);
            if (x != 0xFF) { resp = x; break; }
        }
        b.deselect();
        const bool rd = ro_reads_fixture(b, 4);
        const std::uint64_t att = b.stream_write_attempts_for_test();
        b.unmount();
        bool file_ok = true;
        {
            const std::string all = ro_slurp(img);
            for (int i = 0; i < 512; ++i)
                file_ok = file_ok && static_cast<uint8_t>(all[4 * 512 + i]) ==
                                     fixture_byte(4 * 512ull + i);
        }
        check("SD-RO-07",
              "a CMD24 data phase restored from a snapshot onto a read-only "
              "card is refused at the commit point: 0x0D, 0 stream writes, "
              "file and read-back unchanged",
              resp == 0x0D && att == 0 && file_ok && rd,
              "resp=" + std::to_string(resp) + " attempts=" + std::to_string(att) +
              " file_ok=" + std::to_string(file_ok) + " read_ok=" + std::to_string(rd));
        std::remove(img.c_str());
    }

    // SD-RO-08: a later read-write mount of the same object is read-write.
    {
        std::string img = make_image(8);
        SdCardDevice sd;
        sd.mount(img, true);
        init_card(sd);
        const uint8_t r0 = ro_cmd24(sd, 4, 0x5A);

        // direct remount, then unmount + remount
        bool ok = r0 == 0x0D;
        std::string detail = "r0=" + std::to_string(r0);
        for (int pass = 0; pass < 2; ++pass) {
            if (pass == 1) {
                sd.mount(img, true);
                init_card(sd);
                ok = ok && ro_cmd24(sd, 3, 0x5A) == 0x0D;
                sd.unmount();
            }
            sd.mount(img, false);
            init_card(sd);
            const uint8_t fill = pass == 0 ? 0xA5 : 0xB6;
            const uint8_t r = ro_cmd24(sd, 2, fill);
            const bool wrote = ro_sector_is(img, 2, fill);
            // read back through the card
            bool rb = send_cmd_r1(sd, 17, 2) == 0x00 && wait_token(sd);
            uint8_t blk[512] = {};
            if (rb) { read_block(sd, blk); sd.deselect(); }
            for (int i = 0; rb && i < 512; ++i) rb = blk[i] == fill;
            ok = ok && r == 0x05 && wrote && rb;
            detail += " pass" + std::to_string(pass) + ":r=" + std::to_string(r) +
                      " file=" + std::to_string(wrote) + " card=" + std::to_string(rb);
        }
        check("SD-RO-08",
              "mounting the same card object read-write after a read-only "
              "mount (directly, and via unmount) restores CMD24: 0x05, "
              "committed to the file and read back",
              ok, detail);
        sd.unmount();
        std::remove(img.c_str());
    }
}

// ─── New: CMD24 WRITE_BLOCK round-trip ──────────────────────────────────

static void test_cmd24_write(SdCardDevice& sd) {
    // SD-14: CMD24 round-trip — write a deterministic 512-byte pattern to
    // sector 8, read it back via CMD17, verify identity.  Then restore the
    // original fixture pattern (sector 8 had byte 0..3 = 08 00 00 00,
    // bytes 4..511 = (8 + i) & 0xFF) so subsequent tests aren't disturbed.
    sd.reset();
    init_card(sd);

    // Build pattern and issue CMD24 sector=8.
    uint8_t pattern[512];
    for (int i = 0; i < 512; ++i)
        pattern[i] = static_cast<uint8_t>(i ^ 0xA5);

    // Issue CMD24 sector=8.  After the cmd24-r1-emission fix, R1 is
    // emitted on MISO before the data phase (SD spec § 7.2.4 / 7.3.3.1):
    // send_cmd_r1() polls past the NCR 0xFF and returns the actual R1
    // byte, which must be 0x00 for an initialized card.
    uint8_t r1_wr = send_cmd_r1(sd, 24, 8);

    // Send 0xFE start token + 512 pattern bytes + 2 CRC bytes (0xFF).
    spi_write(sd, 0xFE);
    for (int i = 0; i < 512; ++i) spi_write(sd, pattern[i]);
    spi_write(sd, 0xFF);
    spi_write(sd, 0xFF);

    // Poll until we see the data response token (0x05 = data accepted, per
    // SD spec § 7.3.3.1).  Cap the poll so a buggy emulator can't spin us
    // forever.
    bool data_resp_ok = false;
    for (int i = 0; i < 32; ++i) {
        uint8_t b = spi_read(sd);
        if (b == 0x05) { data_resp_ok = true; break; }
        if (b != 0xFF && b != 0x00) break;
    }
    sd.deselect();

    // Read back via CMD17 sector=8.
    sd.reset();
    init_card(sd);
    uint8_t r1_rd = send_cmd_r1(sd, 17, 8);
    bool tok = wait_token(sd);
    uint8_t got[512] = {}; if (tok) read_block(sd, got);
    sd.deselect();

    bool match = std::memcmp(got, pattern, 512) == 0;

    check("SD-14",
          "CMD24 WRITE_BLOCK round-trip: R1=0x00 + data-response 0x05 + "
          "CMD17 readback returns identical 512 bytes",
          r1_wr == 0x00 && data_resp_ok && r1_rd == 0x00 && tok && match,
          "r1_wr=" + std::to_string(r1_wr) +
          " resp=" + std::string(data_resp_ok ? "1" : "0") +
          " r1_rd=" + std::to_string(r1_rd) +
          " tok=" + (tok ? "1" : "0") +
          " match=" + (match ? "1" : "0"));

    // Restore original fixture content for sector 8 so the global image
    // shared with later tests is unchanged.
    sd.reset();
    init_card(sd);
    uint8_t orig[512];
    orig[0] = 0x08; orig[1] = 0x00; orig[2] = 0x00; orig[3] = 0x00;
    for (int i = 4; i < 512; ++i)
        orig[i] = static_cast<uint8_t>((8 + i) & 0xFF);

    (void)send_cmd_r1(sd, 24, 8);
    spi_write(sd, 0xFE);
    for (int i = 0; i < 512; ++i) spi_write(sd, orig[i]);
    spi_write(sd, 0xFF);
    spi_write(sd, 0xFF);
    for (int i = 0; i < 32; ++i) {
        uint8_t b = spi_read(sd);
        if (b == 0x05) break;
        if (b != 0xFF && b != 0x00) break;
    }
    sd.deselect();
}

// ─── New: MMC CMD1 init path ────────────────────────────────────────────

static void test_mmc_cmd1_init(SdCardDevice& sd) {
    // MMC-01: legacy MMC init via CMD1.  jnext implements cmd1_send_op_cond
    // (see src/peripheral/sd_card.cpp) which sets initialized_=true on
    // first invocation.  Verify CMD1 returns R1=0x00 (ready) and a
    // subsequent CMD17 confirms the card is initialized.
    //
    // GH #94: CMD1 carries no HCS bit (SD Phys Layer Simplified Spec § 4.2.3
    // puts HCS in ACMD41's argument), so a card brought up this way reports
    // CCS=0 in its OCR and is therefore BYTE-addressed per § 4.7.4. That is
    // also what FatFs assumes — its CT_MMC path leaves CT_BLOCK clear and
    // multiplies the sector by 512 itself before issuing CMD17. This row
    // therefore addresses sector 2 as byte 2*512; addressing it as block 2
    // (the pre-fix behaviour) now reads byte 2, which straddles two physical
    // blocks and is refused with ADDRESS_ERROR (see SDSC-ADDR-03).
    sd.reset();

    uint8_t r1 = send_cmd_r1(sd, 1, 0);

    // Now issue CMD17 for sector 2 as a BYTE address — it must return
    // R1=0x00 (initialized via legacy-MMC path), proving CMD1 alone is
    // sufficient to initialize.
    uint8_t r1_post = send_cmd_r1(sd, 17, 2 * 512);
    bool tok = wait_token(sd);
    uint8_t b[512] = {}; if (tok) read_block(sd, b);
    sd.deselect();

    check("MMC-01",
          "CMD1 (legacy MMC init) sets card to ready; subsequent CMD17 "
          "returns R1=0x00 and reads the byte address it was given",
          r1 == 0x00 && r1_post == 0x00 && tok && b[0] == 0x02,
          "r1=" + std::to_string(r1) +
          " r1_post=" + std::to_string(r1_post) +
          " tok=" + (tok ? "1" : "0") +
          " b0=" + std::to_string(b[0]));
}

// ─── New: SD hot-plug round-trip (BOOT-SD-01) ───────────────────────────

static void test_boot_sd_01() {
    // BOOT-SD-01: mount img1, read sector 0, unmount; mount img2 (with a
    // sentinel), read sector 0, verify sentinel; unmount; mount img1 again,
    // verify original content.  Uses its own local SdCardDevice + images so
    // it doesn't disturb the shared fixture in main().
    std::string img1 = make_image(8);
    std::string img2 = make_image(8);

    // Modify img2 sector 0 byte 4 to 0xAA so we can tell the images apart.
    {
        FILE* f = std::fopen(img2.c_str(), "r+b");
        std::fseek(f, 4, SEEK_SET);
        std::fputc(0xAA, f);
        std::fclose(f);
    }

    SdCardDevice sd;

    // 1) mount img1, read sector 0, expect byte 4 = 4 (i.e. (0+4)&0xFF).
    bool m1 = sd.mount(img1);
    sd.reset();
    init_card(sd);
    uint8_t r1_a = send_cmd_r1(sd, 17, 0);
    bool tok_a = wait_token(sd);
    uint8_t a[512] = {}; if (tok_a) read_block(sd, a);
    sd.deselect();
    sd.unmount();

    // 2) mount img2, read sector 0, expect byte 4 = 0xAA.
    bool m2 = sd.mount(img2);
    sd.reset();
    init_card(sd);
    uint8_t r1_b = send_cmd_r1(sd, 17, 0);
    bool tok_b = wait_token(sd);
    uint8_t b[512] = {}; if (tok_b) read_block(sd, b);
    sd.deselect();
    sd.unmount();

    // 3) re-mount img1, read sector 0, byte 4 must be 4 again.
    bool m3 = sd.mount(img1);
    sd.reset();
    init_card(sd);
    uint8_t r1_c = send_cmd_r1(sd, 17, 0);
    bool tok_c = wait_token(sd);
    uint8_t c[512] = {}; if (tok_c) read_block(sd, c);
    sd.deselect();
    sd.unmount();

    bool ok = m1 && m2 && m3
           && r1_a == 0x00 && tok_a && a[4] == 4
           && r1_b == 0x00 && tok_b && b[4] == 0xAA
           && r1_c == 0x00 && tok_c && c[4] == 4;

    check("BOOT-SD-01",
          "mount/unmount round-trip: img1→img2→img1 yields correct "
          "sector-0 content each time",
          ok,
          "a4=" + std::to_string(a[4]) +
          " b4=" + std::to_string(b[4]) +
          " c4=" + std::to_string(c[4]));

    std::remove(img1.c_str());
    std::remove(img2.c_str());
}

// ─── New: SD-15 / mount() does full reset (TASK2-VERIFY5) ───────────────

static void test_sd_15_mount_full_reset() {
    // SD-15 (TASK2-VERIFY5 commit 24a1bc4): SdCardDevice::mount() does a
    // full SPI-protocol state reset, identical to reset(). Pre-fix mount()
    // cleared only state_/initialized_/app_cmd_/cmd_idx_, leaving
    // resp_buf_/resp_idx_/data_idx_/data_crc_count_/multi_block_/
    // multi_block_addr_/persistent_response_byte_/data_block_/cmd_buf_
    // untouched. A runtime mount swap (e.g. user changes --sdcard while
    // a CMD17 SENDING_DATA is mid-transfer) leaves these fields stale.
    //
    // Reviewer finding (NEXTZXOS-BOOT-SUBSYSTEM-TESTCOV-DIVMMC-SD-SPI-
    // REVIEW.md §3 / §4.1): the original SD-15 design called init_card()
    // between mount(img2) and CMD17. The init_card sequence inevitably
    // hits receive()'s default-state abort branch (sd_card.cpp:201-218 —
    // "new CMD start byte while state_!=IDLE") because CMD8's resp_buf_
    // is left partially-drained after send_cmd_r1's "stop on first non-FF"
    // poll. That abort branch DOES clear multi_block_/multi_block_addr_/
    // pending_write_after_r1_, masking the leak — and CMD17 then re-reads
    // data_block_ from the new file. Net: original test passed both pre-
    // fix and post-fix.
    //
    // Discriminative redesign: the cleanest leaked field that survives
    // the IDLE-state path through receive()/send() is
    // persistent_response_byte_. Post-CMD0 on img1, the field is set to
    // 0x01 (ZEsarUX-style sustained response per cmd0_go_idle at line
    // 410). After mount(img2), state_=IDLE in both pre/post fix; a bare
    // send() in IDLE state returns persistent_response_byte_ verbatim
    // (sd_card.cpp:236-243). No abort branch fires, no command is issued,
    // no write touches data_block_. The IDLE-branch send() is the
    // shortest path that still surfaces the leak.
    //
    //   - Pre-fix: persistent_response_byte_=0x01 (LEAKED across mount).
    //   - Post-fix: mount() calls reset() which sets it to 0xFF.
    //
    // CRITICAL: do NOT call deselect() or reset() between issuing CMD0
    // and the post-mount probe — both would clear persistent_response_
    // byte_=0xFF and mask the leak. The probe is one bare send() call
    // in IDLE state. We also test multi-block leak indirectly by
    // confirming subsequent CMD17 returns the correct img2 content
    // (round-trip integrity preserved across remount).
    std::string img1 = make_image(8);
    std::string img2 = make_image(8);

    // Customise img2 sector 2 byte 4 to 0xCC so pre/post is unambiguous.
    {
        FILE* f = std::fopen(img2.c_str(), "r+b");
        std::fseek(f, 2 * 512 + 4, SEEK_SET);
        std::fputc(0xCC, f);
        std::fclose(f);
    }

    SdCardDevice sd;

    // (1) Mount img1 and issue a single CMD0. cmd0_go_idle() sets
    //     persistent_response_byte_=0x01 (sd_card.cpp:431). state_ ends
    //     in IDLE (RESPONDING drains eagerly when resp_buf_ is fully
    //     read by send_cmd_r1).
    bool m1 = sd.mount(img1);
    sd.reset();          // start from a known clean state
    uint8_t r1_cmd0 = send_cmd_r1(sd, 0, 0);  // R1=0x01 expected

    // (2) Critical: mount(img2) WITHOUT deselect()/reset() between.
    //     Pre-fix: state_=IDLE, but persistent_response_byte_=0x01
    //     leaks through. Post-fix: full reset() restores it to 0xFF.
    bool m2 = sd.mount(img2);

    // (3) Probe: a single bare send() in state_=IDLE returns
    //     persistent_response_byte_ verbatim (sd_card.cpp:243). This
    //     bypasses the abort branch entirely and is the most direct
    //     observation of the leaked field.
    //
    //     Pre-fix: 0x01.  Post-fix: 0xFF.
    uint8_t leaked_persistent = spi_read(sd);

    // (4) Round-trip integrity check: with proper init on img2, CMD17
    //     sector=2 must return img2's content (byte 4 = 0xCC). This
    //     is the original sanity-check intent of SD-15. Pass-fix and
    //     post-fix should both succeed here, but it pins the broader
    //     contract that mount(img2) leaves the card usable.
    init_card(sd);
    uint8_t r1_17 = send_cmd_r1(sd, 17, 2);
    bool tok17 = wait_token(sd);
    uint8_t got[512] = {}; if (tok17) read_block(sd, got);
    sd.deselect();
    sd.unmount();

    // The PRIMARY discriminator is `leaked_persistent==0xFF`. Pre-fix
    // it equals 0x01 (leaked from CMD0 on img1); post-fix it equals
    // 0xFF (reset by mount()'s reset() call).
    bool ok = m1 && m2
           && r1_cmd0 == 0x01
           && leaked_persistent == 0xFF
           && r1_17 == 0x00 && tok17 && got[4] == 0xCC && got[0] == 0x02;

    check("SD-15",
          "mount() does full reset() — persistent_response_byte_ MUST "
          "NOT leak across a runtime mount swap. Probe: after CMD0 on "
          "img1 (which sets persistent_response_byte_=0x01), mount(img2) "
          "must clear it back to 0xFF. A bare send() in IDLE state then "
          "returns 0xFF (post-fix) instead of the leaked 0x01 (pre-fix). "
          "Round-trip integrity also pinned via subsequent CMD17 on img2. "
          "Pre-fix mount() cleared only state_/initialized_/app_cmd_/"
          "cmd_idx_; post-fix calls reset() canonically (TASK2-VERIFY5 "
          "commit 24a1bc4)",
          ok,
          "r1_cmd0=" + std::to_string(r1_cmd0) +
          " leaked=" + std::to_string(leaked_persistent) +
          " r1_17=" + std::to_string(r1_17) +
          " tok17=" + (tok17 ? "1" : "0") +
          " got4=" + std::to_string(got[4]) +
          " got0=" + std::to_string(got[0]));

    std::remove(img1.c_str());
    std::remove(img2.c_str());
}

// ─── New: SD-16 / cmd16 idle-bit reflects initialized_ (TASK2-VERIFY5) ──

static void test_sd_16_cmd16_idle_bit(SdCardDevice& sd) {
    // SD-16 (TASK2-VERIFY5 commit 24a1bc4): the R1 idle bit (bit 0) of a
    // REJECTED CMD16 must reflect initialized_ — NOT be hard-coded to 1.
    // SD spec § 7.3.2.1 R1 layout: bit 0 = "in idle state" (the card is in
    // initialization), bit 6 = parameter error. Pre-fix the handler returned
    // the idle bit unconditionally, mis-reporting a post-init
    // (ACMD41-completed) card as still in idle.
    //
    // Discriminative shape (complements SD-12 above, which only checks the
    // error bit): with the card INITIALIZED via init_card(), an over-long
    // CMD16 must return R1=0x40 (parameter error only, idle CLEAR). With the
    // card RESET (uninit), it returns R1=0x41 (idle + parameter error). Both
    // reflect the same cmd16_set_blocklen() branch but pin both legs of the
    // idle-bit derivation.
    //
    // GH #94: the rejected argument is 1024 rather than 256, for the reason
    // spelled out on SD-12 — 256 is a legal block length, not a rejection.
    sd.reset();
    init_card(sd);
    uint8_t r1_init = send_cmd_r1(sd, 16, 1024);   // bad blocklen, init
    sd.deselect();

    sd.reset();   // back to uninit (CMD0 not issued -> initialized_=false)
    uint8_t r1_uninit = send_cmd_r1(sd, 16, 1024); // bad blocklen, uninit
    sd.deselect();

    check("SD-16",
          "CMD16 SET_BLOCKLEN over-long arg R1: initialized card -> 0x40 "
          "(parameter error only, idle CLEAR); uninitialized card -> 0x41 "
          "(idle + parameter error). Idle bit must derive from "
          "initialized_, not be hard-coded (SD spec § 7.3.2.1)",
          r1_init == 0x40 && r1_uninit == 0x41,
          "init=" + std::to_string(r1_init) +
          " uninit=" + std::to_string(r1_uninit));
}

// ─── New: SD-17 / CMD24 0xFF gap-byte tolerance (TASK2-VERIFY4) ─────────

static void test_sd_17_cmd24_gap_bytes(SdCardDevice& sd) {
    // SD-17 (TASK2-VERIFY4 commit c7acf9e): CMD24 RECEIVING_DATA must
    // tolerate spec-mandated 0xFF gap bytes between R1 and the 0xFE
    // start-of-data token. SD Physical Layer Simplified Spec 6.00
    // § 7.3.3.2: "Following the command response (R1) and one (or
    // more) bytes of $FF (host SPI clock), the data must be sent
    // following a Data Token byte ($FE for single block)." The card
    // MUST tolerate any number of 0xFF gap bytes before the data token.
    // Pre-fix code absorbed each 0xFF into data_block_, shifting the
    // 512-byte payload and corrupting the write. esxdos / generic
    // FatFs DO send gap bytes per spec; tbblue's xmit_datablock writes
    // the token immediately after R1 and missed the bug.
    //
    // Test shape: build a deterministic 512-byte payload, write it via
    // CMD24 with N=4 leading 0xFF gap bytes after R1 (before the 0xFE
    // token), read back via CMD17, verify identity. Pre-fix the first 4
    // bytes of the readback would be shifted (bytes 0..3 of the payload
    // would be lost, replaced by 0xFF); post-fix the readback matches
    // the payload byte-for-byte.
    sd.reset();
    init_card(sd);

    uint8_t pattern[512];
    for (int i = 0; i < 512; ++i)
        pattern[i] = static_cast<uint8_t>((i * 7 + 0x33) & 0xFF);

    // Use sector=10 to avoid clobbering fixtures that other tests rely on.
    uint8_t r1_wr = send_cmd_r1(sd, 24, 10);

    // The fix: emit GAP bytes (0xFF) BEFORE the 0xFE token. Per spec
    // these are clock-only fillers; pre-fix they leaked into data_block_.
    constexpr int N_GAP = 4;
    for (int i = 0; i < N_GAP; ++i) spi_write(sd, 0xFF);

    spi_write(sd, 0xFE);   // start-of-data token
    for (int i = 0; i < 512; ++i) spi_write(sd, pattern[i]);
    spi_write(sd, 0xFF);   // CRC hi
    spi_write(sd, 0xFF);   // CRC lo

    bool data_resp_ok = false;
    for (int i = 0; i < 32; ++i) {
        uint8_t b = spi_read(sd);
        if (b == 0x05) { data_resp_ok = true; break; }
        if (b != 0xFF && b != 0x00) break;
    }
    sd.deselect();

    // Read back via CMD17.
    sd.reset();
    init_card(sd);
    uint8_t r1_rd = send_cmd_r1(sd, 17, 10);
    bool tok = wait_token(sd);
    uint8_t got[512] = {};
    if (tok) read_block(sd, got);
    sd.deselect();

    bool match = std::memcmp(got, pattern, 512) == 0;

    check("SD-17",
          "CMD24 tolerates leading 0xFF gap bytes between R1 and the "
          "0xFE start-of-data token; readback equals payload byte-for-"
          "byte (SD Phys Layer Spec 6.00 § 7.3.3.2)",
          r1_wr == 0x00 && data_resp_ok && r1_rd == 0x00 && tok && match,
          "r1_wr=" + std::to_string(r1_wr) +
          " resp=" + std::string(data_resp_ok ? "1" : "0") +
          " r1_rd=" + std::to_string(r1_rd) +
          " tok=" + (tok ? "1" : "0") +
          " match=" + (match ? "1" : "0") +
          " got0=" + std::to_string(got[0]) +
          " exp0=" + std::to_string(pattern[0]));

    // Restore fixture content for sector 10 so subsequent tests are
    // unaffected: sector S has byte 0..3 = LE(S) and bytes 4..511 =
    // (S+i) & 0xFF.
    sd.reset();
    init_card(sd);
    uint8_t orig[512];
    orig[0] = 0x0A; orig[1] = 0x00; orig[2] = 0x00; orig[3] = 0x00;
    for (int i = 4; i < 512; ++i)
        orig[i] = static_cast<uint8_t>((10 + i) & 0xFF);
    (void)send_cmd_r1(sd, 24, 10);
    spi_write(sd, 0xFE);
    for (int i = 0; i < 512; ++i) spi_write(sd, orig[i]);
    spi_write(sd, 0xFF); spi_write(sd, 0xFF);
    for (int i = 0; i < 32; ++i) {
        uint8_t b = spi_read(sd);
        if (b == 0x05) break;
        if (b != 0xFF && b != 0x00) break;
    }
    sd.deselect();
}

// ─── New: SD-18 / unhandled CMD R1 illegal-cmd bit (TASK2-VERIFY8) ──────

static void test_sd_18_unhandled_cmd(SdCardDevice& sd) {
    // SD-18 (TASK2-VERIFY8 commit 6ebfd2b): the default branch of the
    // CMD switch (unhandled command, e.g. CMD20 / CMD40 / CMD45 /
    // CMD59) must set R1 bit 2 (illegal command) per SD spec § 7.3.2.1.
    // Pre-fix returned only the idle bit (R1=0x00 or 0x01), letting
    // firmware silently ignore unsupported-command failures instead
    // of triggering its illegal-command error path.
    //
    // Use CMD20 — not implemented in jnext (not in the case switch),
    // unambiguously hits the `default:` branch. With the card
    // initialized, R1 bit 0 = 0 (not idle) and bit 2 = 1 (illegal).
    sd.reset();
    init_card(sd);
    uint8_t r1 = send_cmd_r1(sd, 20, 0);
    sd.deselect();

    check("SD-18",
          "Unhandled CMD20 returns R1 with bit 2 (illegal command) set; "
          "bit 0 (idle) clear on initialized card "
          "(SD spec § 7.3.2.1; TASK2-VERIFY8 fix)",
          (r1 & 0x04) != 0 && (r1 & 0x01) == 0,
          "r1=" + std::to_string(r1));
}

// ─── New: SD-19 / unknown ACMD R1 illegal-cmd bit (TASK2-VERIFY8) ──────

static void test_sd_19_unknown_acmd(SdCardDevice& sd) {
    // SD-19 (TASK2-VERIFY8 commit 6ebfd2b): the unknown-ACMD branch
    // (e.g. CMD55+ACMD13/22/23/42/51 are recognised; ACMD7 etc. are
    // not) must set R1 bit 2 (illegal command). The idle bit (bit 0)
    // must reflect initialized_, NOT be hard-coded to 1. Pre-fix
    // hard-coded R1=0x05 (idle + illegal), mis-asserting idle on a
    // post-ACMD41 card.
    //
    // NB: pass-9 commit ff84d3e changed CMD55+non-ACMD41 to FALL THROUGH
    // to the regular CMD switch (per SD spec § 4.3.9.1). So a CMD55
    // followed by a non-ACMD41 command exercises the regular CMD path,
    // not the unknown-ACMD branch. To exercise the unknown-ACMD
    // default we need a CMD that has an ACMD overload that's NOT
    // explicitly recognized in jnext's process_command (CMD41 is the
    // only ACMD jnext implements; everything else falls through). After
    // pass-9 the unknown-ACMD branch is reached only when the regular
    // CMD switch ALSO doesn't match (i.e. the index is not in
    // {0,1,8,12,13,16,17,18,23,24,55,58}). CMD42 fits — no regular
    // entry, no ACMD entry → default ACMD-illegal branch (after
    // pass-9: still hits unknown-ACMD before fall-through, OR reaches
    // the regular default unhandled-CMD branch which ALSO sets bit 2
    // per pass-8). Either way, R1 bit 2 must be set with bit 0 = 0.
    sd.reset();
    init_card(sd);
    uint8_t r1_55 = send_cmd_r1(sd, 55, 0);   // APP_CMD prefix
    uint8_t r1_acmd42 = send_cmd_r1(sd, 42, 0); // unknown ACMD
    sd.deselect();

    check("SD-19",
          "CMD55+ACMD42 (or CMD42 fall-through): R1 bit 2 (illegal cmd) "
          "set; bit 0 (idle) clear on initialized card "
          "(SD spec § 7.3.2.1; TASK2-VERIFY8 fix derives idle from "
          "initialized_)",
          r1_55 == 0x00
              && (r1_acmd42 & 0x04) != 0
              && (r1_acmd42 & 0x01) == 0,
          "r1_55=" + std::to_string(r1_55) +
          " r1_acmd42=" + std::to_string(r1_acmd42));
}

// ─── New: SD-20 / CMD55+non-ACMD falls through (TASK2-VERIFY9) ──────────

static void test_sd_20_cmd55_fallthrough(SdCardDevice& sd) {
    // SD-20 (TASK2-VERIFY9 commit ff84d3e): per SD Physical Layer
    // Simplified Spec § 4.3.9.1 / § 7.3.2.1 / § 4.3.9.5, "If the next
    // command following CMD55 is not an application-specific (ACMD)
    // command, the application-specific flag is cleared and the command
    // is treated as a regular command." Pre-fix returned R1 illegal for
    // any non-ACMD41 sequence, violating spec for the regular CMD bridge
    // case (e.g. CMD55 → CMD17 must return CMD17's R1=0x00 and proceed
    // with a single-block read).
    //
    // Test shape: issue CMD55, then CMD17 sector=2 — expect R1=0x00 and
    // a successful 512-byte read (token + data) matching sector 2's
    // identity bytes.
    sd.reset();
    init_card(sd);

    // Issue CMD55 — recognized; returns R1=0x00 (init), sets app_cmd_=true.
    uint8_t r1_55 = send_cmd_r1(sd, 55, 0);

    // Next command is a REGULAR cmd (CMD17), not an ACMD. Per spec the
    // app-cmd flag must clear and CMD17 runs as normal.
    uint8_t r1_17 = send_cmd_r1(sd, 17, 2);
    bool tok = wait_token(sd);
    uint8_t blk[512] = {}; if (tok) read_block(sd, blk);
    sd.deselect();

    check("SD-20",
          "CMD55 followed by non-ACMD (CMD17) falls through to regular "
          "CMD switch; R1=0x00 + data block matches sector 2 fixture "
          "(SD spec § 4.3.9.1; TASK2-VERIFY9 fix)",
          r1_55 == 0x00 && r1_17 == 0x00 && tok
              && blk[0] == 0x02 && blk[1] == 0x00,
          "r1_55=" + std::to_string(r1_55) +
          " r1_17=" + std::to_string(r1_17) +
          " tok=" + (tok ? "1" : "0") +
          " b0=" + std::to_string(blk[0]));
}

// ─── SD-APPCMD-01..06 / APP_CMD survives a CS release ───────────────────
//
// APP_CMD is card status (SD Physical Layer Simplified Spec § 4.3.9.1: set
// by CMD55, relevant only to the NEXT command), not SPI framing. esxDOS
// 0.8.9's driver (ESXMMC.BIN $1DA3-$1DE7) releases CS between CMD55 and
// ACMD41 on every pass of its init loop, so the flag has to outlive a
// deselect. Every row starts from sd.reset(): the card is NOT initialised
// (the esxDOS case).

// Host idiom of a CS release followed by a reselect: deselect, then one
// dummy 0xFF clock (FatFs select()).
static void cs_release_reselect(SdCardDevice& sd) {
    sd.deselect();
    spi_write(sd, 0xFF);
}

static void test_sd_appcmd(SdCardDevice& sd) {
    const uint32_t kHcs = 0x40000000;

    // SD-APPCMD-01: control row, CS held across CMD55 / ACMD41.
    {
        sd.reset();
        (void)send_cmd_r1(sd, 0, 0);
        (void)send_cmd_r1(sd, 8, 0x1AA);
        uint8_t r1_55 = send_cmd_r1(sd, 55, 0);
        uint8_t r1_41 = send_cmd_r1(sd, 41, kHcs);
        uint8_t r1_58 = send_cmd_r1(sd, 58, 0);
        uint8_t ocr0 = spi_read(sd);
        sd.deselect();
        check("SD-APPCMD-01",
              "CMD0, CMD8, CMD55, ACMD41 with CS held: R1 0x01, 0x00, 0x00 "
              "and the OCR carries HCS (SD spec 4.2.3, 4.3.9.1, 5.1)",
              r1_55 == 0x01 && r1_41 == 0x00 && r1_58 == 0x00 &&
                  (ocr0 & 0xC0) == 0xC0,
              "r1_55=" + std::to_string(r1_55) + " r1_41=" + std::to_string(r1_41) +
              " r1_58=" + std::to_string(r1_58) + " ocr0=" + std::to_string(ocr0));
    }

    // SD-APPCMD-02: CS released between CMD55 and ACMD41 (esxDOS 0.8.9).
    {
        sd.reset();
        (void)send_cmd_r1(sd, 0, 0);
        (void)send_cmd_r1(sd, 8, 0x1AA);
        uint8_t r1_55 = send_cmd_r1(sd, 55, 0);
        cs_release_reselect(sd);
        uint8_t r1_41 = send_cmd_r1(sd, 41, kHcs);
        uint8_t r1_58 = send_cmd_r1(sd, 58, 0);
        uint8_t ocr0 = spi_read(sd);
        sd.deselect();
        check("SD-APPCMD-02",
              "CS released between CMD55 and ACMD41: the card still runs it as "
              "ACMD41 (R1 0x00, HCS latched), APP_CMD being card status that "
              "the next command consumes (SD spec 4.3.9.1; esxDOS 0.8.9 "
              "ESXMMC.BIN $1DA3-$1DE7)",
              r1_55 == 0x01 && r1_41 == 0x00 && r1_58 == 0x00 &&
                  (ocr0 & 0xC0) == 0xC0,
              "r1_55=" + std::to_string(r1_55) + " r1_41=" + std::to_string(r1_41) +
              " r1_58=" + std::to_string(r1_58) + " ocr0=" + std::to_string(ocr0));
    }

    // SD-APPCMD-03: CMD41 with no CMD55 is illegal and the card stays idle.
    {
        sd.reset();
        (void)send_cmd_r1(sd, 0, 0);
        (void)send_cmd_r1(sd, 8, 0x1AA);
        sd.deselect();
        uint8_t r1_41 = send_cmd_r1(sd, 41, kHcs);
        uint8_t r1_17 = send_cmd_r1(sd, 17, 0);
        sd.deselect();
        check("SD-APPCMD-03",
              "CMD41 without a CMD55: R1 0x05 (idle + illegal command), and "
              "the card is still not initialised (CMD17 R1 0x01) "
              "(SD spec 7.3.2.1: R1 bit 2)",
              r1_41 == 0x05 && r1_17 == 0x01,
              "r1_41=" + std::to_string(r1_41) + " r1_17=" + std::to_string(r1_17));
    }

    // SD-APPCMD-04: the flag is used up by the first command after CMD55, across CS.
    {
        sd.reset();
        (void)send_cmd_r1(sd, 0, 0);
        (void)send_cmd_r1(sd, 8, 0x1AA);
        (void)send_cmd_r1(sd, 55, 0);
        sd.deselect();
        uint8_t r1_8 = send_cmd_r1(sd, 8, 0x1AA);
        uint8_t r7[4];
        for (auto& b : r7) b = spi_read(sd);
        sd.deselect();
        uint8_t r1_41 = send_cmd_r1(sd, 41, kHcs);
        sd.deselect();
        check("SD-APPCMD-04",
              "CMD55, CS release, CMD8: CMD8 runs as a regular command (R7 "
              "echo 0xAA) and consumes the flag, so a later CMD41 is "
              "illegal (R1 0x05) (SD spec 4.3.9.1)",
              r1_8 == 0x01 && r7[3] == 0xAA && r1_41 == 0x05,
              "r1_8=" + std::to_string(r1_8) + " echo=" + std::to_string(r7[3]) +
              " r1_41=" + std::to_string(r1_41));
    }

    // SD-APPCMD-05: a frame cut short by CS consumes nothing.
    {
        sd.reset();
        (void)send_cmd_r1(sd, 0, 0);
        (void)send_cmd_r1(sd, 8, 0x1AA);
        (void)send_cmd_r1(sd, 55, 0);
        spi_write(sd, 0x69);
        spi_write(sd, 0x40);
        spi_write(sd, 0x00);
        sd.deselect();
        uint8_t r1_41 = send_cmd_r1(sd, 41, kHcs);
        sd.deselect();
        check("SD-APPCMD-05",
              "a CMD41 frame interrupted by a CS release was never a "
              "command, so the pending CMD55 survives it and the full "
              "CMD41 that follows runs as ACMD41 (SD spec 7.2: a command is "
              "a complete 6-byte frame)",
              r1_41 == 0x00, "r1_41=" + std::to_string(r1_41));
    }

    // SD-APPCMD-07: a reset or a mount ends the card session: APP_CMD is gone.
    {
        sd.reset();
        (void)send_cmd_r1(sd, 0, 0);
        (void)send_cmd_r1(sd, 8, 0x1AA);
        (void)send_cmd_r1(sd, 55, 0);
        sd.reset();
        uint8_t r1_after_reset = send_cmd_r1(sd, 41, kHcs);
        sd.deselect();
        // mount() on a card of its own: the shared fixture stays mounted.
        std::string img2 = make_image(4);
        SdCardDevice m;
        const bool mounted0 = m.mount(img2);
        (void)send_cmd_r1(m, 0, 0);
        (void)send_cmd_r1(m, 8, 0x1AA);
        (void)send_cmd_r1(m, 55, 0);
        const bool mounted = mounted0 && m.mount(img2);
        uint8_t r1_after_mount = send_cmd_r1(m, 41, kHcs);
        m.deselect();
        std::remove(img2.c_str());
        check("SD-APPCMD-07",
              "CMD55 then reset() or mount(): the pending APP_CMD is cleared, "
              "so CMD41 is illegal (R1 0x05); a power-cycled card has no "
              "session (SD spec 4.3.9.1; emulator.cpp hard-reset path)",
              mounted && r1_after_reset == 0x05 && r1_after_mount == 0x05,
              "reset=" + std::to_string(r1_after_reset) +
              " mount=" + std::to_string(r1_after_mount));
    }

    // SD-APPCMD-08: the flag survives CS on an INITIALISED card too.
    {
        sd.reset();
        init_card(sd);
        uint8_t r1_55 = send_cmd_r1(sd, 55, 0);
        cs_release_reselect(sd);
        uint8_t r1_41 = send_cmd_r1(sd, 41, kHcs);
        sd.deselect();
        check("SD-APPCMD-08",
              "initialised card: CMD55 (R1 0x00), CS release, CMD41 still "
              "runs as ACMD41 (R1 0x00; 0x04 would be illegal): APP_CMD does "
              "not depend on initialisation (SD spec 4.3.9.1)",
              r1_55 == 0x00 && r1_41 == 0x00,
              "r1_55=" + std::to_string(r1_55) + " r1_41=" + std::to_string(r1_41));
    }
}

// SD-APPCMD-06: the CMD18 pause path of deselect() leaves APP_CMD alone too.
// Only a restored state can reach it (a guest's CMD18 consumes the flag), so
// the flag is forged into a saved paused stream.
static void test_sd_appcmd_pause() {
    std::string img = make_image(16);
    SdCardDevice sd;
    sd.mount(img);
    init_card(sd);
    (void)send_cmd_r1(sd, 18, 2);
    bool tok = wait_token(sd);
    uint8_t b2[512] = {};
    if (tok) read_block(sd, b2);

    auto save = [](SdCardDevice& d) {
        StateWriter m;
        d.save_state(m);
        std::vector<uint8_t> buf(m.position());
        StateWriter w(buf.data(), buf.size());
        d.save_state(w);
        return buf;
    };

    // app_cmd sits after state(1) cmd_buf(6) cmd_idx(1) resp_count(1)
    // resp_buf(32) resp_idx(2) data_block(512) data_idx(2) data_crc_count(1)
    // data_crc(2) data_token_received(1) initialized(1).
    const std::size_t kAppCmdOffset =
        1 + 6 + 1 + 1 + 32 + 2 + 512 + 2 + 1 + 2 + 1 + 1;

    std::vector<uint8_t> paused = save(sd);

    // The offset is checked on both sides before it is used.
    SdCardDevice probe;
    probe.mount(img);
    init_card(probe);
    (void)send_cmd_r1(probe, 55, 0);
    std::vector<uint8_t> after55 = save(probe);
    const bool offset_ok = paused.size() > kAppCmdOffset &&
                           after55.size() > kAppCmdOffset &&
                           paused[kAppCmdOffset] == 0 &&
                           after55[kAppCmdOffset] == 1;

    uint8_t first3 = 0xEE;
    uint8_t r1_41 = 0xEE;
    bool tok3 = false;
    if (offset_ok) {
        paused[kAppCmdOffset] = 1;
        StateReader r(paused.data(), paused.size());
        sd.load_state(r);
        sd.deselect();                     // pause path, flag forged to 1
        tok3 = wait_token(sd);
        first3 = spi_read(sd);
        r1_41 = send_cmd_r1(sd, 41, 0x40000000);
        sd.deselect();
    }

    check("SD-APPCMD-06",
          "a restored paused CMD18 stream with APP_CMD set: the CS release "
          "resumes the stream (sector 3 follows) and keeps the flag, so a "
          "CMD41 after it runs as ACMD41 (R1 0x00; 0x04 would be illegal) "
          "(SD spec 4.3.9.1; the forge offset is checked on both sides)",
          tok && offset_ok && tok3 && first3 == 0x03 && r1_41 == 0x00,
          "tok=" + std::to_string(tok) + " offset_ok=" + std::to_string(offset_ok) +
          " tok3=" + std::to_string(tok3) + " first3=" + std::to_string(first3) +
          " r1_41=" + std::to_string(r1_41));
    std::remove(img.c_str());
}

// ─── New: SD-21 / CMD24 past-EOF write-error response (TASK2-VERIFY12) ──

static void test_sd_21_cmd24_past_eof() {
    // SD-21 (V12-DIVMMC-02 + V13-DIVMMC-01 supersede): CMD24 with a sector
    // index past end-of-image must reject IMMEDIATELY at R1 with bit 6
    // (PARAMETER_ERROR) set, and MUST NOT enter the data-write phase.
    //
    // SD Physical Layer Simplified Spec § 7.3.2.1 Table 7-9 — R1 layout:
    //   bit 7 = 0 (start bit)
    //   bit 6 = PARAMETER_ERROR (= "argument was out of the allowed range")
    //   bit 5 = ADDRESS_ERROR
    //   bit 4 = ERASE_SEQUENCE_ERROR
    //   bit 3 = COM_CRC_ERROR
    //   bit 2 = ILLEGAL_COMMAND
    //   bit 1 = ERASE_RESET
    //   bit 0 = IN_IDLE_STATE
    //
    // SD Physical Layer Simplified Spec § 4.3.4 (Data Write Sequence) /
    // § 7.3.3.2: the data phase is conditional on R1=0x00. When the card
    // detects an error at R1, the host MUST NOT proceed to the data phase.
    //
    // Evolution of this row:
    //   * Pre-V12-DIVMMC-02: CMD24 unconditionally queued 0x05 (data accepted)
    //     even when the sector was past end-of-image. R1 was 0x00. Host
    //     believed every past-EOF write succeeded.
    //   * V12-DIVMMC-02 (Pass-12 verify-audit): kept R1=0x00 but flipped the
    //     end-of-data-phase response token from 0x05 to 0x0D (write error).
    //     Spec-permissible BUT the WEAKER variant of two valid behaviours.
    //   * V13-DIVMMC-01 (Pass-13 verify-audit, this fix): align with the
    //     V12-DIVMMC-04 fix that gave CMD17/CMD18 the EARLIER R1-bit-6
    //     rejection. Past-EOF CMD24 now sets R1 bit 6 immediately and the
    //     data phase never starts. Symmetric with CMD17/CMD18 past-EOF.
    //
    // Discriminative shape: build a small 8-sector image (4 KB), CMD24 to
    // sector 100 (= 51200 bytes, well past the 4096-byte boundary).
    // Post-V13: R1=0x40 (bit 6 set). Pre-V13: R1=0x00 (the V12-DIVMMC-02
    // shape — only the data response token reflected the error).
    //
    // Safety: also verify the existing in-bounds CMD24 path still emits
    // R1=0x00 + data-response token 0x05 (regression guard so the V13 fix
    // doesn't flip the sense of in-bounds CMD24).
    const uint32_t n_sectors = 8;
    std::string img = make_image(n_sectors);
    SdCardDevice sd;
    bool mounted = sd.mount(img);
    sd.reset();
    init_card(sd);

    // CMD24 sector=100 (past EOF for an 8-sector image).
    // V13-DIVMMC-01: R1 must come back with bit 6 set (PARAMETER_ERROR).
    uint8_t r1_wr = send_cmd_r1(sd, 24, 100);

    // V13-DIVMMC-01: card MUST NOT have entered the data phase. The next
    // bytes the host clocks must be the IDLE 0xFF tail (no data response
    // token). Pre-V13 the card was in RECEIVING_DATA waiting for 0xFE +
    // 512 + CRC; reading would surface 0xFF until the host obediently sent
    // the (wasted) data + CRC, then a 0x0D token. Post-V13 the FSM is back
    // to IDLE the moment R1=0x40 has been emitted on MISO, so reads return
    // 0xFF immediately and stay 0xFF.
    sd.deselect();

    // In-bounds regression guard: CMD24 to sector 0 must still emit
    // R1=0x00 + data-response 0x05.
    sd.reset();
    init_card(sd);
    uint8_t r1_ok = send_cmd_r1(sd, 24, 0);
    spi_write(sd, 0xFE);
    for (int i = 0; i < 512; ++i) spi_write(sd, 0xAA);
    spi_write(sd, 0xFF);
    spi_write(sd, 0xFF);
    uint8_t resp_ok = 0xFF;
    bool got_resp_ok = false;
    for (int i = 0; i < 32; ++i) {
        uint8_t b = spi_read(sd);
        if (b != 0xFF) { resp_ok = b; got_resp_ok = true; break; }
    }
    sd.deselect();
    sd.unmount();

    bool ok = mounted
           && r1_wr == 0x40                                     // V13-DIVMMC-01: R1 bit 6 PARAMETER_ERROR
           && r1_ok == 0x00 && got_resp_ok && resp_ok == 0x05;  // in-bounds regression

    check("SD-21",
          "CMD24 past EOF rejects at R1 with PARAMETER_ERROR (0x40) and "
          "skips the data phase; in-bounds case still returns R1=0x00 + "
          "data-accepted (0x05) "
          "(SD Physical Layer Simplified Spec § 7.3.2.1 Table 7-9 + § 4.3.4)",
          ok,
          "r1_wr=" + std::to_string(r1_wr) +
          " r1_ok=" + std::to_string(r1_ok) +
          " resp_ok=" + std::to_string(resp_ok));

    std::remove(img.c_str());
}

// ─── New: SD-25 / CMD24 past-EOF: data phase fully suppressed (V13-DIVMMC-01) ──
//
// Companion to SD-21 above — discriminative test that the data phase is
// FULLY suppressed after R1=0x40, not merely shortened. SD-21 covers the
// R1 byte itself; SD-25 covers the FSM-state contract: after the R1=0x40
// byte has been emitted the card must be back in IDLE (resp_idx_ exhausted,
// state_=IDLE), not in RECEIVING_DATA waiting for 0xFE + 512 + CRC like
// the pre-fix path.
//
// Pre-V13 the FSM was in RECEIVING_DATA after R1, so even though the
// R1 byte said "0x40 = error", the card would still consume the host's
// (mis-issued) 0xFE + 512 + CRC stream, then emit a 0x0D token. The
// discriminative shape:
//
//   1. Issue CMD24 sector=100 (past-EOF for 8-sector image).
//   2. After draining R1, send another command (CMD13 SEND_STATUS).
//   3. Pre-V13: the card is in RECEIVING_DATA — the CMD13 first byte
//      0x4D would be absorbed as data_block_[0] (no command match),
//      and CMD13 never executes. Reads continue to return 0xFF.
//   4. Post-V13: the card is in IDLE — receive() of 0x4D matches the
//      command-start pattern, RECEIVING_CMD begins, after 5 more bytes
//      process_command() runs CMD13_SEND_STATUS. Reads then return
//      NCR + R1 + status_byte.
static void test_sd_25_cmd24_past_eof_no_data_phase() {
    const uint32_t n_sectors = 8;
    std::string img = make_image(n_sectors);
    SdCardDevice sd;
    bool mounted = sd.mount(img);
    sd.reset();
    init_card(sd);

    // CMD24 sector=100 (past EOF). Drain the R1 response.
    uint8_t r1 = send_cmd_r1(sd, 24, 100);

    // Now issue CMD13 (SEND_STATUS) immediately. Post-V13 this works
    // because the FSM is back in IDLE. Pre-V13 the bytes get absorbed
    // as the (mis-issued) data block.
    spi_write(sd, 0x40 | 13);  // command byte
    spi_write(sd, 0x00);       // arg [3]
    spi_write(sd, 0x00);       // arg [2]
    spi_write(sd, 0x00);       // arg [1]
    spi_write(sd, 0x00);       // arg [0]
    spi_write(sd, 0xFF);       // CRC

    // Poll for the CMD13 R2 response. Post-V13: NCR + R1 + status.
    // Pre-V13: nothing — the bytes were eaten as data, CMD13 never ran.
    uint8_t r1_cmd13 = 0xFF;
    uint8_t status_cmd13 = 0xFF;
    bool got_cmd13 = false;
    for (int i = 0; i < 16; ++i) {
        uint8_t b = spi_read(sd);
        if (b != 0xFF) {
            r1_cmd13 = b;
            // Next byte after R1 is the status byte (R2 specific).
            status_cmd13 = spi_read(sd);
            got_cmd13 = true;
            break;
        }
    }

    sd.deselect();
    sd.unmount();
    std::remove(img.c_str());

    // Discriminative shape:
    //   r1            == 0x40  (V13-DIVMMC-01: PARAMETER_ERROR)
    //   got_cmd13     == true  (FSM returned to IDLE after R1)
    //   r1_cmd13      == 0x00  (CMD13 R1: card initialized, no errors)
    //   status_cmd13  == 0x00  (CMD13 R2: no card-status errors)
    bool ok = mounted
           && r1 == 0x40
           && got_cmd13
           && r1_cmd13 == 0x00
           && status_cmd13 == 0x00;

    check("SD-25",
          "CMD24 past EOF leaves FSM in IDLE — a follow-up CMD13 dispatches "
          "cleanly (proves data phase fully suppressed) "
          "(SD Physical Layer Simplified Spec § 4.3.4 + § 7.3.2.3)",
          ok,
          "r1=" + std::to_string(r1) +
          " got_cmd13=" + std::to_string(got_cmd13) +
          " r1_cmd13=" + std::to_string(r1_cmd13) +
          " status_cmd13=" + std::to_string(status_cmd13));
}

// ─── New: SD-22 / CMD8 R7 byte 0 command-version nibble (V12-DIVMMC-03) ──

static void test_sd_22_cmd8_r7_cmdver(SdCardDevice& sd) {
    // SD-22 (V12-DIVMMC-03 reviewer-promoted fix): SD Physical Layer
    // Simplified Spec § 7.3.2.6 R7 4-byte register layout:
    //   bits 31:28 = command version (`0001` = R7 v1)  → byte 0 = 0x10
    //   bits 27:12 = reserved (zero)
    //   bits 11:8  = voltage accepted nibble           → byte 2 low nibble
    //   bits  7:0  = check pattern echo                → byte 3
    //
    // Pre-fix the high byte of the 4-byte register was hardcoded to 0x00
    // (no command-version field). Discriminative shape: issue CMD0 then
    // CMD8 with check pattern 0xAA, drain the NCR / R1, then read 4 bytes
    // of R7 register and verify byte 0 = 0x10.
    sd.reset();
    (void)send_cmd_r1(sd, 0, 0);  // CMD0 GO_IDLE
    // CMD8 SEND_IF_COND, voltage = 0x1, check = 0xAA → arg = 0x000001AA.
    uint8_t r1 = send_cmd_r1(sd, 8, 0x000001AA);
    // After R1, four R7 bytes follow — read them.
    uint8_t r7_byte0 = spi_read(sd);
    uint8_t r7_byte1 = spi_read(sd);
    uint8_t r7_byte2 = spi_read(sd);
    uint8_t r7_byte3 = spi_read(sd);
    sd.deselect();

    bool ok = (r1 == 0x01)
           && (r7_byte0 == 0x10)        // V12-DIVMMC-03 fix: cmd version
           && (r7_byte1 == 0x00)
           && ((r7_byte2 & 0x0F) == 0x01)  // voltage accepted: 0x1
           && (r7_byte3 == 0xAA);           // check pattern echo

    check("SD-22",
          "CMD8 R7 register byte 0 = 0x10 (cmd version 1, "
          "SD Physical Layer Simplified Spec § 7.3.2.6). Pre-fix "
          "hardcoded 0x00 in the cmd-version field.",
          ok,
          "r1=" + std::to_string(r1) +
          " b0=" + std::to_string(r7_byte0) +
          " b1=" + std::to_string(r7_byte1) +
          " b2=" + std::to_string(r7_byte2) +
          " b3=" + std::to_string(r7_byte3));
}

// ─── New: SD-23 / CMD17 past-EOF R1 PARAMETER_ERROR (V12-DIVMMC-04) ────

static void test_sd_23_cmd17_past_eof_r1_paramerror() {
    // SD-23 (V12-DIVMMC-04 reviewer-promoted fix): SD Physical Layer
    // Simplified Spec § 7.3.2.1 (Table 7-9) R1 layout. Bit 6 is
    // PARAMETER_ERROR — "argument was out of the allowed range". When
    // CMD17/CMD18 is issued with a sector beyond end-of-image, the card
    // MUST set R1 bit 6 (in addition to emitting the data error token
    // 0x08). Pre-fix R1=0x00 ("no errors") was the weaker spec-permissible
    // form; the fix sets R1 = 0x40 (PARAMETER_ERROR) for spec strictness.
    //
    // Discriminative shape: small 4-sector image, CMD17 sector=100. R1
    // must have bit 6 set (= 0x40 with no other status flags). Same
    // for CMD18.
    std::string img = make_image(4);
    SdCardDevice sd;
    bool mounted = sd.mount(img);
    sd.reset();
    init_card(sd);

    uint8_t r1_cmd17 = send_cmd_r1(sd, 17, 100);
    sd.deselect();

    sd.reset();
    init_card(sd);
    uint8_t r1_cmd18 = send_cmd_r1(sd, 18, 100);
    sd.deselect();

    // Regression guard: in-bounds CMD17 sector=0 must still return R1=0x00.
    sd.reset();
    init_card(sd);
    uint8_t r1_ok = send_cmd_r1(sd, 17, 0);
    sd.deselect();
    sd.unmount();

    bool ok = mounted
           && (r1_cmd17 & 0x40) != 0    // PARAMETER_ERROR set
           && (r1_cmd18 & 0x40) != 0    // PARAMETER_ERROR set
           && r1_ok == 0x00;             // in-bounds: no errors

    check("SD-23",
          "CMD17/CMD18 past EOF set R1 bit 6 PARAMETER_ERROR per "
          "SD Phys Layer Spec § 7.3.2.1 Table 7-9. In-bounds R1=0x00.",
          ok,
          "r1_cmd17=" + std::to_string(r1_cmd17) +
          " r1_cmd18=" + std::to_string(r1_cmd18) +
          " r1_ok=" + std::to_string(r1_ok));

    std::remove(img.c_str());
}

// ─── New: SD-24 / CMD24 stray pre-token bytes ignored (V12-DIVMMC-06) ──

static void test_sd_24_cmd24_pre_token_ignored() {
    // SD-24 (V12-DIVMMC-06 reviewer-promoted fix): per SD Physical Layer
    // Simplified Spec § 7.3.3.2, after R1 the card waits for the 0xFE
    // start-of-block token. ANY pre-token byte (including but not
    // limited to 0xFF gap bytes) must be IGNORED. The pre-fix only
    // skipped 0xFF gap bytes and absorbed any other pre-token byte as
    // data_block_[0], silently shifting the entire payload by 1+.
    //
    // Discriminative shape: CMD24 sector=0; send a stray byte (0x55)
    // BEFORE the 0xFE token, then 0xFE, then a deterministic payload.
    // Read back via CMD17. Pre-fix: data_block_[0]=0x55, payload[0]
    // becomes data_block_[1], …, last byte lost. Readback would NOT
    // match the original payload. Post-fix: stray byte is ignored, the
    // payload is captured cleanly, readback matches.
    std::string img = make_image(4);
    SdCardDevice sd;
    bool mounted = sd.mount(img);
    sd.reset();
    init_card(sd);

    uint8_t pattern[512];
    for (int i = 0; i < 512; ++i)
        pattern[i] = static_cast<uint8_t>(i ^ 0x5A);

    uint8_t r1_wr = send_cmd_r1(sd, 24, 0);
    spi_write(sd, 0x55);   // STRAY pre-token byte (NOT 0xFF, NOT 0xFE)
    spi_write(sd, 0xFE);   // start token
    for (int i = 0; i < 512; ++i) spi_write(sd, pattern[i]);
    spi_write(sd, 0xFF);   // CRC hi
    spi_write(sd, 0xFF);   // CRC lo

    // Drain data response.
    bool data_resp_ok = false;
    for (int i = 0; i < 32; ++i) {
        uint8_t b = spi_read(sd);
        if (b == 0x05) { data_resp_ok = true; break; }
        if (b != 0xFF && b != 0x00) break;
    }
    sd.deselect();

    // Readback via CMD17.
    sd.reset();
    init_card(sd);
    uint8_t r1_rd = send_cmd_r1(sd, 17, 0);
    bool tok = wait_token(sd);
    uint8_t got[512] = {};
    if (tok) read_block(sd, got);
    sd.deselect();
    sd.unmount();

    bool match = std::memcmp(got, pattern, 512) == 0;
    bool ok = mounted && r1_wr == 0x00 && data_resp_ok
           && r1_rd == 0x00 && tok && match;

    check("SD-24",
          "CMD24 ignores stray pre-token bytes (other than 0xFE/0xFF) — "
          "data block boundary preserved per SD Phys Layer Spec "
          "§ 7.3.3.2. Pre-fix absorbed stray byte as data_block_[0], "
          "shifting payload.",
          ok,
          "r1_wr=" + std::to_string(r1_wr) +
          " resp=" + std::string(data_resp_ok ? "1" : "0") +
          " match=" + (match ? "1" : "0"));

    std::remove(img.c_str());
}

// ─── New: SD-26 / CMD18 mid-stream past-EOF data error token (V14-DIVMMC-01) ─

static void test_sd_26_cmd18_midstream_past_eof_error_token() {
    // SD-26 (V14-DIVMMC-01 verify-audit fix): per SD Physical Layer
    // Simplified Spec § 7.3.3.3 (Data Error Token format), when the card
    // cannot deliver the requested data block (out-of-range, ECC failure,
    // CC error, generic error), it sends a 1-byte error token in place of
    // the 0xFE start-of-block token. Bit layout (MSB to LSB) 0b0000_OECR
    // where bit 3 = O (OUT_OF_RANGE → mask 0x08), bit 2 = E (card ECC
    // failed), bit 1 = C (CC error), bit 0 = R (geneRic error); the
    // OUT_OF_RANGE-only token is 0x08.
    //
    // Pre-fix CMD18 mid-stream past-EOF silently aborted by emitting 0xFF
    // and transitioning to IDLE — diverging from spec-compliant SD cards
    // that emit 0x08 as a discriminative error token. Symmetric with the
    // V12-DIVMMC-04 + V13-DIVMMC-01 CMD17 / CMD18-initial-block past-EOF
    // fixes which already emit 0x08 in the start-of-stream case.
    //
    // Discriminative shape: 4-sector image; CMD18 starts at sector 3
    // (last valid sector). Stream block 3 OK; the AT-END inter-block
    // boundary is where the past-EOF check fires (sector 4 would be past
    // EOF). Pre-fix: byte after CRC is 0xFF (== generic line-idle).
    // Post-fix: byte after CRC is 0x08 (data error token, OUT_OF_RANGE).
    std::string img = make_image(4);
    SdCardDevice sd;
    bool mounted = sd.mount(img);
    sd.reset();
    init_card(sd);

    uint8_t r1 = send_cmd_r1(sd, 18, 3);  // start at LAST valid sector
    bool tok3 = wait_token(sd);
    uint8_t b3[512] = {};
    if (tok3) read_block(sd, b3);

    // After block 3's CRC, the next byte the card emits is the inter-block
    // filler in the SUCCESS path (next sector loaded, 0xFF returned, then
    // 0xFE in resp_buf_ for the next read). In the past-EOF path (sector
    // 4 > 3 last valid), the post-fix card returns 0x08 instead.
    //
    // Sample up to 16 post-CRC bytes; the FIRST non-0xFF byte is what the
    // card has chosen to signal — must be 0x08 (post-fix), not 0xFE
    // (would mean another block was being prepared) and not just 0xFF
    // forever (pre-fix silent abort).
    uint8_t signal_byte = 0xFF;
    bool saw_data_token = false;
    for (int i = 0; i < 16; ++i) {
        uint8_t b = spi_read(sd);
        if (b == 0xFE) { saw_data_token = true; break; }
        if (b != 0xFF) { signal_byte = b; break; }
    }
    sd.deselect();
    sd.unmount();

    bool ok = mounted
           && r1 == 0x00
           && tok3 && b3[0] == 0x03    // sector 3 streamed correctly
           && !saw_data_token          // no spurious 0xFE for sector 4
           && signal_byte == 0x08;     // V14-DIVMMC-01 fix: error token

    check("SD-26",
          "CMD18 mid-stream past-EOF emits data error token 0x08 per "
          "SD Phys Layer Spec § 7.3.3.3 (V14-DIVMMC-01). Pre-fix "
          "silently aborted with 0xFF.",
          ok,
          "r1=" + std::to_string(r1) +
          " tok3=" + (tok3 ? "1" : "0") +
          " b3_0=" + std::to_string(b3[0]) +
          " saw_data_token=" + (saw_data_token ? "1" : "0") +
          " signal=" + std::to_string(signal_byte));

    std::remove(img.c_str());
}

// ─── New: SD-27 / CMD8 R7 R1-byte reflects initialized_ (V14-DIVMMC-02) ─

static void test_sd_27_cmd8_r7_r1_post_init() {
    // SD-27 (V14-DIVMMC-02 verify-audit fix): per SD Physical Layer
    // Simplified Spec § 7.3.2.6, the R7 4-byte register is preceded by
    // an R1-format byte. R1 reflects the live card state (bit 0 = "in
    // idle state"). Pre-fix hard-coded R1=0x01 in CMD8 regardless of
    // `initialized_`, so a CMD8 issued AFTER successful ACMD41 init
    // would still report idle — diverging from spec-compliant cards.
    //
    // Discriminative shape: full init via CMD0 → CMD8 → CMD55 + ACMD41
    // → CMD58 (this proves `initialized_=true` by virtue of subsequent
    // CMD17 returning R1=0x00). Then re-issue CMD8 and read its R1
    // byte. Pre-fix: R1 = 0x01 (idle, wrong). Post-fix: R1 = 0x00
    // (ready, spec-compliant).
    std::string img = make_image(4);
    SdCardDevice sd;
    bool mounted = sd.mount(img);
    sd.reset();
    init_card(sd);  // CMD0, CMD8, CMD55+ACMD41, CMD58

    // Confirm init done: CMD17 R1 should be 0x00 (ready).
    uint8_t r1_pre = send_cmd_r1(sd, 17, 0);
    // Drain block 0 data so state machine cleans up.
    (void)wait_token(sd);
    uint8_t scratch[512];
    read_block(sd, scratch);
    sd.deselect();

    // Now re-issue CMD8 in initialized state.
    uint8_t r1_post_init = send_cmd_r1(sd, 8, 0x000001AA);
    // Drain the 4 R7 bytes after R1.
    (void)spi_read(sd);
    (void)spi_read(sd);
    (void)spi_read(sd);
    uint8_t r7_check = spi_read(sd);
    sd.deselect();
    sd.unmount();

    bool ok = mounted
           && r1_pre == 0x00            // init done sanity
           && r1_post_init == 0x00      // V14-DIVMMC-02 fix: post-init R1=0
           && r7_check == 0xAA;         // check pattern still echoes

    check("SD-27",
          "CMD8 R7 byte 0 (R1) reflects `initialized_` per SD Phys "
          "Layer Spec § 7.3.2.6 / R1 layout. Post-init CMD8 returns "
          "R1=0x00 (ready), not the pre-fix hardcoded 0x01 (idle).",
          ok,
          "r1_pre=" + std::to_string(r1_pre) +
          " r1_post_init=" + std::to_string(r1_post_init) +
          " r7_check=" + std::to_string(r7_check));

    std::remove(img.c_str());
}

// ─── New: SD-28 / CMD24 write to RO image emits 0x0D (V15-DIVMMC-01) ────
//
// V15-DIVMMC-01 (Pass-15 verify-audit, 2026-05-10): SD Physical Layer
// Simplified Spec § 7.3.3.3 (Data Response Token) — `sss=110` (= 0x0D)
// signals "data rejected due to write error". When the SD-image file is
// opened in fall-back read-only mode (mount() line 33, e.g. user file with
// no write permission, or RO mount of a system image) the card is read-only
// and refuses the block before it reaches the host stream (GH #455); when the
// underlying disk fails the host-side write (disk full, I/O error, etc.) the
// stream's `failbit` is set and the card reopens the image (the
// sdcard_posix_test rows). Before V15-DIVMMC-01 the card
// unconditionally emitted 0x05 (data accepted) regardless of the stream
// state — diverging from every real SD card with a mechanical write-
// protect tab (which would emit 0x0D for any in-bounds write attempt).
//
// Discriminative shape:
//   1. Build an 8-sector temp image, then chmod 0444 (read-only).
//   2. Mount — falls through to RO path, mount() returns true (mounted).
//   3. CMD24 sector=0 (in-bounds, R1 path is OK so data phase starts).
//   4. Send 0xFE + 512 data + 2 CRC. Pre-fix: 0x05 (data accepted, lying).
//      Post-fix: 0x0D (write error — the read-only card refused the block).
//   5. Symmetric guard: re-mount the same image with 0644 perms (RW),
//      same CMD24 succeeds with 0x05.
//
// Class-(c) latent — the canonical NextZXOS fixture is opened RW and
// writes succeed; but a forensic / user-supplied RO mount silently
// corrupts the host's expectations of write success. Symmetric with
// SD-21 / SD-25 / SD-26 past-EOF rejections and V12-DIVMMC-02 family.
static void test_sd_28_cmd24_ro_image_write_error() {
    const uint32_t n_sectors = 8;
    std::string img = make_image(n_sectors);

    // Root reads and writes through permission bits (CI runs in a container
    // as root; a local run does not): it would open a 0444 file for writing,
    // mount RW and answer 0x05. As root the two DAC capabilities are dropped
    // from the effective set around chmod + mount (the open is the only thing
    // that consults the mode), so root honours 0444 exactly like anyone else.
    // They are raised again right after mount; see test/dac_caps_dropped.h.
    SdCardDevice sd;
    bool mounted = false;
    {
        DacCapsDropped caps;
        if (jtp::running_as_root() && !caps.drop()) {
            skip("SD-28", "running as root and capset refused dropping CAP_DAC_OVERRIDE");
            std::remove(img.c_str());
            return;
        }

        // Make the image read-only on the host filesystem.
        if (chmod(img.c_str(), 0444) != 0) {
            // Permission change failed — skip rather than spuriously fail.
            skip("SD-28", "host chmod(0444) failed; cannot construct RO image");
            std::remove(img.c_str());
            return;
        }

        mounted = sd.mount(img);  // expected to fall through to RO mode
    }
    sd.reset();
    init_card(sd);

    // CMD24 sector=0 (in-bounds) → R1 should be 0x00 (no error in command).
    uint8_t r1 = send_cmd_r1(sd, 24, 0);
    spi_write(sd, 0xFE);                            // data token
    for (int i = 0; i < 512; ++i) spi_write(sd, 0xAA);  // 512 data bytes
    spi_write(sd, 0xFF);                            // CRC hi
    spi_write(sd, 0xFF);                            // CRC lo

    // Poll for the data response token.
    uint8_t resp = 0xFF;
    bool got_resp = false;
    for (int i = 0; i < 32; ++i) {
        uint8_t b = spi_read(sd);
        if (b != 0xFF) { resp = b; got_resp = true; break; }
    }
    sd.deselect();
    sd.unmount();

    // Restore RW perms so the cleanup `std::remove` works on systems where
    // the file's parent dir requires write access (and to be tidy).
    chmod(img.c_str(), 0644);

    // Symmetric regression guard: re-mount the same image RW, same CMD24
    // must now succeed with 0x05 (proves the test isn't accidentally
    // detecting a different failure mode — e.g. the image being malformed).
    SdCardDevice sd_rw;
    bool mounted_rw = sd_rw.mount(img);
    sd_rw.reset();
    init_card(sd_rw);
    uint8_t r1_rw = send_cmd_r1(sd_rw, 24, 0);
    spi_write(sd_rw, 0xFE);
    for (int i = 0; i < 512; ++i) spi_write(sd_rw, 0xAA);
    spi_write(sd_rw, 0xFF);
    spi_write(sd_rw, 0xFF);
    uint8_t resp_rw = 0xFF;
    bool got_resp_rw = false;
    for (int i = 0; i < 32; ++i) {
        uint8_t b = spi_read(sd_rw);
        if (b != 0xFF) { resp_rw = b; got_resp_rw = true; break; }
    }
    sd_rw.deselect();
    sd_rw.unmount();

    bool ok = mounted                       // RO fall-through still mounts
           && mounted_rw                    // RW remount works
           && r1 == 0x00                    // R1 says command OK (in-bounds)
           && got_resp && resp == 0x0D      // V15-DIVMMC-01: write-error token
           && r1_rw == 0x00 && got_resp_rw && resp_rw == 0x05;  // RW guard

    check("SD-28",
          "CMD24 to RO-mounted image emits data-response 0x0D (write error) "
          "per SD Phys Layer Spec § 7.3.3.3; same image mounted RW emits "
          "0x05 (data accepted) — discriminates the silent-write-loss "
          "(pre-fix) bug.",
          ok,
          "r1=" + std::to_string(r1) +
          " resp=" + std::to_string(resp) +
          " r1_rw=" + std::to_string(r1_rw) +
          " resp_rw=" + std::to_string(resp_rw));

    std::remove(img.c_str());
}

// ─── New: SD-29 / ACMD41 HCS bit reflected in CMD58 OCR CCS (V17-DIVMMC-01) ─
//
// V17-DIVMMC-01 (Pass-17 verify-audit, 2026-05-10): SD Phys Layer Simplified
// Spec § 4.2.3 / § 5.1: ACMD41's argument bit 30 is the Host Capacity Support
// (HCS) flag. When HCS=0 the host requests SDSC-only mode; the card MUST
// respond with CCS=0 (bit 30 of OCR byte 0) in the subsequent CMD58 R3
// response. Pre-fix the emulator IGNORED the HCS bit and unconditionally
// reported CCS=1 — diverging from spec for any host that requests SDSC
// compatibility mode (e.g. legacy MMC/SDSC-only firmware, strict spec
// validators). TBBlue / NextZXOS / FatFs always set HCS=1 so the
// divergence is class-(c) latent on the boot path.
//
// Discriminative shape:
//   1. Init via CMD0 → CMD8 → CMD55 → ACMD41 with HCS=0 (arg=0x00100000).
//   2. CMD58 — read R1 + 4 OCR bytes. Pre-fix: ocr0=0xC0 (bit 30 set,
//      lying about SDHC). Post-fix: ocr0=0x80 (bit 30 clear, SDSC
//      reported).
//   3. Re-init: CMD0 → CMD8 → CMD55 → ACMD41 with HCS=1 (arg=0x40000000).
//   4. CMD58 — read R1 + 4 OCR bytes. Both pre and post-fix: ocr0=0xC0
//      (bit 30 set). This second leg is the symmetric "happy path"
//      guard, ensuring the fix doesn't accidentally regress HCS=1.
static void test_sd_29_acmd41_hcs_reflected_in_ocr() {
    std::string img = make_image(4);
    SdCardDevice sd;
    bool mounted = sd.mount(img);

    // Leg 1: HCS=0 → expect CCS=0 in OCR byte 0.
    sd.reset();
    (void)send_cmd_r1(sd, 0, 0);          // CMD0 GO_IDLE
    (void)send_cmd_r1(sd, 8, 0x1AA);      // CMD8 SEND_IF_COND
    (void)send_cmd_r1(sd, 55, 0);         // CMD55 APP_CMD
    (void)send_cmd_r1(sd, 41, 0x00100000); // ACMD41 with HCS=0 (bit 30 clear)
    uint8_t r1_hcs0  = send_cmd_r1(sd, 58, 0);
    uint8_t ocr0_hcs0 = spi_read(sd);
    (void)spi_read(sd); (void)spi_read(sd); (void)spi_read(sd);  // drain rest of OCR
    sd.deselect();

    // Leg 2: HCS=1 → expect CCS=1 in OCR byte 0.
    sd.reset();
    (void)send_cmd_r1(sd, 0, 0);
    (void)send_cmd_r1(sd, 8, 0x1AA);
    (void)send_cmd_r1(sd, 55, 0);
    (void)send_cmd_r1(sd, 41, 0x40000000); // ACMD41 with HCS=1 (bit 30 set)
    uint8_t r1_hcs1  = send_cmd_r1(sd, 58, 0);
    uint8_t ocr0_hcs1 = spi_read(sd);
    (void)spi_read(sd); (void)spi_read(sd); (void)spi_read(sd);
    sd.deselect();
    sd.unmount();

    bool ok = mounted
           && r1_hcs0 == 0x00                 // init succeeded
           && (ocr0_hcs0 & 0xC0) == 0x80      // HCS=0 → bit 31 set, bit 30 clear
           && r1_hcs1 == 0x00                 // init succeeded again
           && (ocr0_hcs1 & 0xC0) == 0xC0;     // HCS=1 → both bits set

    check("SD-29",
          "ACMD41 HCS bit (arg bit 30) is reflected in CMD58 OCR CCS bit "
          "(byte 0 bit 6) per SD Phys Layer Spec § 4.2.3 / § 5.1. HCS=0 "
          "→ CCS=0 (SDSC mode); HCS=1 → CCS=1 (SDHC mode). Pre-fix "
          "unconditionally reported CCS=1.",
          ok,
          "r1_hcs0=" + std::to_string(r1_hcs0) +
          " ocr0_hcs0=0x" + [&]{ char b[8]; std::snprintf(b,sizeof(b),"%02X",ocr0_hcs0); return std::string(b); }() +
          " r1_hcs1=" + std::to_string(r1_hcs1) +
          " ocr0_hcs1=0x" + [&]{ char b[8]; std::snprintf(b,sizeof(b),"%02X",ocr0_hcs1); return std::string(b); }());

    std::remove(img.c_str());
}

// V18-DIVMMC-NIT-01: full-duplex stream advance in receive() default branch.
// Per VHDL `serial/spi_master.vhd:104-117` (oshift_r) + `:148-168` (ishift_r /
// miso_dat) + `zxnext.vhd:3270-3298`, every clocked SPI byte exchange captures
// whatever the slave drives on MISO regardless of MOSI content.  While
// state_=RESPONDING/SENDING_DATA/WRITE_RESP, the SD card is actively shifting
// out its response stream — a host write_data() with a non-CMD-start byte
// must (a) return the next response byte on MISO and (b) advance the response
// stream, exactly as if read_data() had been called.  Pre-fix, the default
// branch unconditionally returned 0xFF and left resp_idx_/data_idx_ frozen.
static void test_sd_30_full_duplex_stream_advance() {
    std::string img = make_image(4);
    SdCardDevice sd;
    bool mounted = sd.mount(img);

    sd.reset();
    init_card(sd);
    // CMD17 sector=1: card emits R1=0x00, then 0xFE token, then 512 data
    // bytes (= pattern (1+i)&0xFF for i>=4 per make_image), then 2 CRC bytes.
    uint8_t r1 = send_cmd_r1(sd, 17, 1);

    // Drain through the 0xFE data token using receive() — these are 0xFF
    // MOSI bytes interleaved with the card's RESPONDING/SENDING-token bytes.
    // We poll receive(0xFF) (write-side) directly to confirm the host sees
    // the response stream on MISO via the full-duplex semantics.
    uint8_t b_token = 0xFF;
    for (int i = 0; i < 16; ++i) {
        b_token = sd.receive(0xFF);
        if (b_token == 0xFE) break;
    }

    // Now in SENDING_DATA state, mid-block.  Read first data byte via send()
    // to anchor a baseline (sector 1, offset 0: byte = 0x01).
    uint8_t data0 = sd.send();

    // Now exercise the fix: call receive(0xFF) — a non-CMD-start byte — while
    // in SENDING_DATA.  Pre-fix returns 0xFF and leaves data_idx_ at 1.  Post-
    // fix delegates to send(), returning the byte at data_idx_=1 (sector 1
    // offset 1 = 0x00 per make_image's 4-byte sector-id header).
    uint8_t rx_during_send = sd.receive(0xFF);

    // Next send() should return the byte at data_idx_=2 (post-fix) — proving
    // the stream advanced.  Pre-fix it returns the byte at data_idx_=1 (= 0x00
    // for sector 1, indistinguishable from rx_during_send's pre-fix 0xFF
    // value via this byte alone), so we ALSO assert rx_during_send != 0xFF
    // and equals 0x00 (the expected post-fix MISO value).
    uint8_t after = sd.send();

    sd.deselect();
    sd.unmount();

    // Per make_image: sector 1 bytes are [0x01, 0x00, 0x00, 0x00, (1+4)&FF=0x05,
    // (1+5)&FF=0x06, ...].
    bool ok = mounted
           && r1 == 0x00
           && b_token == 0xFE          // token captured via full-duplex receive
           && data0 == 0x01            // anchor: sector 1 offset 0
           && rx_during_send == 0x00   // post-fix: MISO carries data_block_[1]
           && after == 0x00;           // post-fix: stream advanced to data_block_[2]

    check("SD-30",
          "receive(non-CMD-byte) in SENDING_DATA / RESPONDING / WRITE_RESP "
          "returns the next MISO byte and advances the response stream "
          "(full-duplex SPI per spi_master.vhd:104-168). Pre-fix returned "
          "0xFF and left resp_idx_/data_idx_ un-advanced.",
          ok,
          "r1=" + std::to_string(r1) +
          " b_token=" + std::to_string(b_token) +
          " data0=" + std::to_string(data0) +
          " rx_during_send=" + std::to_string(rx_during_send) +
          " after=" + std::to_string(after));

    std::remove(img.c_str());
}

// V18-DIVMMC-NIT-01 (b): same fix exercised via RESPONDING state (R1 stream
// for a CMD13 status read).  CMD13 returns a 2-byte R2 response.  After
// CMD13 we read R2[0] via send(), then call receive(0x00) (non-CMD byte) to
// snap the next byte and advance, then read again to confirm advance.
static void test_sd_31_full_duplex_responding_state() {
    std::string img = make_image(4);
    SdCardDevice sd;
    bool mounted = sd.mount(img);

    sd.reset();
    init_card(sd);
    // Issue CMD13 — card emits R2 (2 bytes, R1 + status) in RESPONDING state.
    // send_cmd_r1 returns the first non-0xFF byte and leaves the second
    // (status) byte queued.  We then have RESPONDING state with 1 byte left.
    sd.receive(0x40 | 13);                // CMD13 start byte
    sd.receive(0x00); sd.receive(0x00);   // 4 arg bytes
    sd.receive(0x00); sd.receive(0x00);
    sd.receive(0x01);                     // CRC stop bit

    // Poll for R1 via full-duplex receive().  This is the boot-path-relevant
    // sub-case where receive() is the only channel the host uses.  Pre-fix:
    // RESPONDING state's default branch in receive() returns 0xFF without
    // advancing resp_idx_.  Post-fix: send() is delegated to, returning the
    // R1 byte (0x00) and advancing resp_idx_ to point at R2[1] (status byte).
    uint8_t r1_via_receive = 0xFF;
    for (int i = 0; i < 16; ++i) {
        uint8_t b = sd.receive(0xFF);
        if (b != 0xFF) { r1_via_receive = b; break; }
    }
    // Now the R2 status byte should be next on MISO.  Read via send().
    // Per CMD13 handler the status byte is typically 0x00 for a healthy card.
    uint8_t r2_status = sd.send();

    sd.deselect();
    sd.unmount();

    bool ok = mounted
           && r1_via_receive == 0x00   // post-fix: receive() observed R1 on MISO
           && r2_status     == 0x00;   // and stream advanced to next byte

    check("SD-31",
          "receive(non-CMD-byte) in RESPONDING state observes the next "
          "response byte on MISO and advances resp_idx_ per VHDL full-duplex "
          "semantics (spi_master.vhd:104-168). Pre-fix the receive() default "
          "branch returned 0xFF and the R1 byte would never be observable "
          "via the write-side channel.",
          ok,
          "r1_via_receive=" + std::to_string(r1_via_receive) +
          " r2_status=" + std::to_string(r2_status));

    std::remove(img.c_str());
}

// ─── New: unmount mid-CMD18 stream cleanup (BOOT-SD-02) ─────────────────

static void test_boot_sd_02() {
    // BOOT-SD-02: start CMD18 sector=0, read first block, then unmount the
    // image mid-stream.  Re-mount, re-init, issue CMD17 sector=2 — verify
    // the state machine cleaned up (multi_block_, data_idx_, resp_idx_).
    std::string img = make_image(8);
    SdCardDevice sd;
    bool m1 = sd.mount(img);

    sd.reset();
    init_card(sd);
    uint8_t r1 = send_cmd_r1(sd, 18, 0);
    bool tok = wait_token(sd);
    uint8_t blk0[512] = {}; if (tok) read_block(sd, blk0);

    // Unmount mid-stream — multi_block_ is still set on the device.
    sd.unmount();

    // Re-mount the same image and run a fresh CMD17.
    bool m2 = sd.mount(img);
    sd.reset();
    init_card(sd);
    uint8_t r1_after = send_cmd_r1(sd, 17, 2);
    bool tok_after = wait_token(sd);
    uint8_t got[512] = {}; if (tok_after) read_block(sd, got);
    sd.deselect();
    sd.unmount();

    bool ok = m1 && m2
           && r1 == 0x00 && tok && blk0[0] == 0x00
           && r1_after == 0x00 && tok_after && got[0] == 0x02;

    check("BOOT-SD-02",
          "unmount mid-CMD18 stream + re-mount + CMD17 works (state "
          "machine cleaned up)",
          ok,
          "r1=" + std::to_string(r1) +
          " r1_after=" + std::to_string(r1_after) +
          " got0=" + std::to_string(got[0]));

    std::remove(img.c_str());
}

static void test_sd_33_cmd10_cid_mdt_year() {
    // SD-33 (V24-DIVMMC-01, Pass-24 convergence pressure-test, 2026-05-11):
    // per SD Physical Layer Simplified Spec v6.00 § 5.2 Table 5-1, the
    // Manufacturing Date (MDT) field is 12 bits at CID bits [19:8] in format
    // `year_offset[11:4] | month[3:0]`. Year offset is from 2000.
    //
    // The CID returned by cmd10_send_cid has its block comment stating
    // "year=2026, month=05". For that intent:
    //   year_offset = 26 = 0x1A; MDT = (0x1A << 4) | 0x5 = 0x1A5
    //   CID[13] (bits [23:16]) = `reserved[3:0] | MDT[11:8]` = 0x00 | 0x1 = 0x01
    //   CID[14] (bits [15:8])  = MDT[7:0] = 0xA5
    //
    // Pre-fix CID[14] was 0x65 -> MDT[7:0] = `0110 0101` -> year_low_nibble =
    // 0x6, month = 0x5. Combined: year_offset = (0x1 << 4) | 0x6 = 0x16 = 22
    // -> encoded year 2022 (off by 4 from intent). Class-(c) cosmetic latent
    // (TBBlue/FatFs do not inspect MDT, but a forensic firmware / mmls-style
    // tool that decodes the CID would log the wrong manufacturing date).
    //
    // Test shape: issue CMD10 SEND_CID and decode the CID response payload.
    // Expected post-fix: CID[14] == 0xA5; year_offset decoded from MDT[11:4]
    // must equal 26 (= 0x1A); month decoded from MDT[3:0] must equal 5.
    std::string img = make_image(4);
    SdCardDevice sd;
    if (!sd.mount(img)) {
        check("SD-33-MOUNT", "image mount", false);
        std::remove(img.c_str());
        return;
    }

    // Initialize the card so cmd10_send_cid doesn't short-circuit on
    // `if (!initialized_) queue_r1(0x01); return;`.
    (void)send_cmd_r1(sd, 0, 0);            // CMD0 GO_IDLE
    (void)send_cmd_r1(sd, 8, 0x1AA);        // CMD8
    (void)send_cmd_r1(sd, 55, 0);
    (void)send_cmd_r1(sd, 41, 0x40000000);  // ACMD41 -> initialized_=true

    // CMD10 SEND_CID — response is NCR + R1(0x00) + Nac gap + 0xFE + 16 CID
    // bytes + 2 CRC bytes (21 bytes total, GH #98).
    uint8_t r1 = send_cmd_r1(sd, 10, 0);
    // GH #98: CMD10 now inserts a ≥1-byte Nac gap (§ 7.5.2) between R1 and
    // the token, so token-poll like a real host instead of assuming the
    // token is the very next byte. The gap contract itself is SD-NAC-05's
    // job; this row only needs the CID payload.
    bool token_found = wait_token(sd);
    uint8_t cid_bytes[16];
    for (int i = 0; i < 16; ++i) {
        cid_bytes[i] = spi_read(sd);
    }
    (void)spi_read(sd);  // CRC high
    (void)spi_read(sd);  // CRC low

    sd.deselect();
    sd.unmount();
    std::remove(img.c_str());

    // Decode MDT per SD spec § 5.2:
    //   MDT[11:8] = CID[13] bits [3:0]
    //   MDT[7:0]  = CID[14]
    // year_offset = MDT[11:4] (8 bits), month = MDT[3:0] (4 bits).
    const uint16_t mdt = ((cid_bytes[13] & 0x0F) << 8) | cid_bytes[14];
    const uint8_t year_offset = static_cast<uint8_t>((mdt >> 4) & 0xFF);
    const uint8_t month       = static_cast<uint8_t>(mdt & 0x0F);
    const int year_full = 2000 + year_offset;

    const bool r1_ok        = (r1 == 0x00);
    const bool token_ok     = token_found;
    const bool cid14_ok     = (cid_bytes[14] == 0xA5);   // discriminative byte
    const bool year_ok      = (year_full == 2026);
    const bool month_ok     = (month == 0x05);

    check("SD-33",
          "CMD10 CID Manufacturing Date encodes year=2026 month=05 per SD "
          "Physical Layer Simplified Spec § 5.2 Table 5-1. Pre-fix CID[14] "
          "was 0x65 encoding year_offset=0x16 = 2022 (off-by-4); post-fix "
          "CID[14] = 0xA5 encoding year_offset=0x1A = 2026.",
          r1_ok && token_ok && cid14_ok && year_ok && month_ok,
          "r1=" + std::to_string(r1) +
          " token_found=" + (token_found ? "1" : "0") +
          " cid[14]=" + std::to_string(cid_bytes[14]) +
          " year=" + std::to_string(year_full) +
          " month=" + std::to_string(month));
}

// ─── Task 26 items 1/2/3 — SPI Ncr, CMD58 no-$FF, real data-block CRC ──

// Independent reference CRC-16 for the test side. Written from scratch
// (not shared with the production sd_crc16) so the assertion is not
// circular. Validated against the published catalogue check value
// CRC-16/XMODEM("123456789") = 0x31C3 in TASK26-CRC-01 below.
static uint16_t ref_crc16_xmodem(const uint8_t* p, size_t n) {
    uint16_t c = 0x0000;
    for (size_t i = 0; i < n; ++i) {
        c ^= static_cast<uint16_t>(p[i]) << 8;
        for (int b = 0; b < 8; ++b)
            c = (c & 0x8000) ? static_cast<uint16_t>((c << 1) ^ 0x1021)
                             : static_cast<uint16_t>(c << 1);
    }
    return c;
}

// TASK26-NCR-01: exactly 2 leading idle ($FF) bytes precede R1.
// SD Phys Layer Spec § 7.5.4 (Ncr). Discriminative: pre-fix jnext emitted
// a single idle byte, so byte[1] was R1 (0x01 for an idle card), not $FF.
static void test_task26_ncr_two_idle_bytes(SdCardDevice& sd) {
    sd.reset();
    // CMD0 GO_IDLE — R1 = 0x01 via queue_r1() (the shared R1 path).
    spi_write(sd, 0x40 | 0);
    for (int i = 0; i < 4; ++i) spi_write(sd, 0x00);
    spi_write(sd, 0x95);
    const uint8_t b0 = spi_read(sd);
    const uint8_t b1 = spi_read(sd);
    const uint8_t b2 = spi_read(sd);
    sd.deselect();
    check("TASK26-NCR-01",
          "CMD0 response has exactly 2 idle ($FF) bytes before R1 "
          "(SD Phys Layer § 7.5.4 Ncr). Pre-fix emitted 1 idle byte so "
          "byte[1] was R1=0x01, not $FF.",
          b0 == 0xFF && b1 == 0xFF && b2 == 0x01,
          "b0=" + std::to_string(b0) + " b1=" + std::to_string(b1) +
          " b2=" + std::to_string(b2));
}

// TASK26-OCR-01: no OCR payload byte equals the $FF idle sentinel.
// Discriminative: pre-fix the voltage-window byte [23:16] was 0xFF, which
// a skip-$FF firmware reader drops → OCR misaligns.
static void test_task26_cmd58_no_ff_payload(SdCardDevice& sd) {
    sd.reset();
    init_card(sd);
    const uint8_t r1 = send_cmd_r1(sd, 58, 0);   // skips the 2 NCR bytes
    uint8_t ocr[4];
    for (int i = 0; i < 4; ++i) ocr[i] = spi_read(sd);
    sd.deselect();
    const bool no_ff = ocr[0] != 0xFF && ocr[1] != 0xFF &&
                       ocr[2] != 0xFF && ocr[3] != 0xFF;
    // Also confirm OCR semantics intact: power-up (bit31) + CCS (bit30) set
    // for an SDHC host (init_card sends ACMD41 HCS=1).
    const bool ccs_ok = (ocr[0] & 0xC0) == 0xC0;
    check("TASK26-OCR-01",
          "CMD58 OCR payload contains no $FF byte (tbblue.fw skips $FF as "
          "idle and would misalign). Pre-fix OCR[1] (voltage window) = 0xFF.",
          r1 == 0x00 && no_ff && ccs_ok,
          "r1=" + std::to_string(r1) +
          " ocr=" + std::to_string(ocr[0]) + "," + std::to_string(ocr[1]) +
          "," + std::to_string(ocr[2]) + "," + std::to_string(ocr[3]));
}

// TASK26-CRC-01: read-data blocks carry a real CRC-16 (not dummy 0x0000).
// Discriminative: pre-fix jnext emitted 0x00,0x00 for the 2 CRC bytes.
static void test_task26_data_block_crc() {
    // (a) Validate the test-side reference against the published
    //     CRC-16/XMODEM catalogue check value, so the emitted-CRC
    //     assertion below rests on a known-correct oracle.
    const uint8_t chk[] = { '1','2','3','4','5','6','7','8','9' };
    const uint16_t chk_crc = ref_crc16_xmodem(chk, sizeof(chk));
    check("TASK26-CRC-00",
          "reference CRC-16/XMODEM(\"123456789\") == 0x31C3 (SD data-block "
          "CRC variant: poly 0x1021, init 0x0000)",
          chk_crc == 0x31C3,
          "got=0x" + [&]{ char b[8]; std::snprintf(b,sizeof(b),"%04X",chk_crc); return std::string(b); }());

    std::string img = make_image(4);
    SdCardDevice sd;
    bool mounted = sd.mount(img);
    sd.reset();
    init_card(sd);
    const uint8_t r1 = send_cmd_r1(sd, 17, 1);   // read sector 1
    const bool tok = wait_token(sd);
    uint8_t data[512];
    for (int i = 0; i < 512; ++i) data[i] = spi_read(sd);
    const uint8_t crc_hi = spi_read(sd);
    const uint8_t crc_lo = spi_read(sd);
    sd.deselect();
    sd.unmount();
    std::remove(img.c_str());

    const uint16_t emitted  = static_cast<uint16_t>((crc_hi << 8) | crc_lo);
    const uint16_t expected = ref_crc16_xmodem(data, 512);
    check("TASK26-CRC-01",
          "CMD17 data block emits the real CRC-16 (poly 0x1021, init "
          "0x0000) over the 512 data bytes, high byte first. Pre-fix "
          "emitted dummy 0x0000.",
          mounted && r1 == 0x00 && tok && expected != 0x0000 &&
          emitted == expected,
          "emitted=0x" + [&]{ char b[8]; std::snprintf(b,sizeof(b),"%04X",emitted); return std::string(b); }() +
          " expected=0x" + [&]{ char b[8]; std::snprintf(b,sizeof(b),"%04X",expected); return std::string(b); }());
}

// SD-LOGHOT-01/02 — GH #244. The CMD18 per-block trace is wrapped in a
// should_log() guard (the PortDispatch::read rationale: spdlog does not gate
// the level at the call site for a format string with arguments, so the call
// cost an out-of-line call per streamed block with tracing off). The row that
// matters is the enabled one: with sdcard at trace, streaming into a second
// block must still log it. Mutation-tested in the suppressing direction.
static void test_sd_loghot(SdCardDevice& sd) {
    auto lg = Log::sdcard();
    auto ring = std::make_shared<spdlog::sinks::ringbuffer_sink_mt>(512);
    const auto saved = lg->level();
    lg->sinks().push_back(ring);
    auto count = [&](const char* needle) {
        int n = 0;
        for (const auto& line : ring->last_formatted())
            if (line.find(needle) != std::string::npos) ++n;
        return n;
    };
    auto stream_two_blocks = [&]() {
        sd.reset();
        init_card(sd);
        (void)send_cmd_r1(sd, 18, 3);
        uint8_t buf[512];
        if (wait_token(sd)) read_block(sd, buf);
        if (wait_token(sd, 32)) read_block(sd, buf);   // advances to sector 4
        (void)send_cmd_r1(sd, 12, 0);
        sd.deselect();
    };

    lg->set_level(spdlog::level::trace);
    stream_two_blocks();
    const int on = count("CMD18 next block sector=4");
    check("SD-LOGHOT-01",
          "streaming into the next CMD18 block logs its trace line with sdcard at trace",
          on == 1, "lines=" + std::to_string(on) + " want 1");

    const size_t before = ring->last_formatted().size();
    lg->set_level(spdlog::level::info);
    stream_two_blocks();
    const size_t after = ring->last_formatted().size();
    check("SD-LOGHOT-02",
          "no CMD18 next-block trace line is emitted with the level off",
          after == before, "ring grew by " + std::to_string(after - before));

    lg->set_level(saved);
    lg->sinks().pop_back();
}

// ─── GH #94 — SDSC (byte-addressed) card support ────────────────────────
//
// SD Physical Layer Simplified Spec § 4.7.4 describes the CMD17 / CMD18 /
// CMD24 argument as a "data address ... in byte units in a Standard Capacity
// SD Memory Card and in block (512 Byte) units in a High Capacity SD Memory
// Card". Which of the two applies is decided by CCS in the OCR (§ 5.1), and
// CCS is 1 only when the host asked for it with ACMD41's HCS bit (§ 4.2.3).
//
// Pre-fix jnext multiplied the argument by 512 unconditionally, so a host
// that had negotiated HCS=0 silently read and wrote 512× past the offset it
// asked for. TBBlue / NextZXOS / FatFs all negotiate HCS=1, so no shipped
// boot path was affected — the SDHC legs below (SDSC-ADDR-02, SDSC-CMD16-03,
// SDSC-CSD-02) are the regression guards that keep it that way.

static void test_sdsc_addressing(SdCardDevice& sd) {
    // SDSC-ADDR-01: a Standard Capacity card takes a BYTE address. Sector 2
    // is reached with the argument 2*512; the pre-fix ×512 would have turned
    // that into byte 524288, well past the 8 KB fixture, so the row dies on
    // the mutation with a past-EOF R1 instead of data.
    sd.reset();
    init_card_sdsc(sd);
    uint8_t r1_sdsc = send_cmd_r1(sd, 17, 2 * 512);
    bool tok_sdsc = wait_token(sd);
    uint8_t b_sdsc[512] = {};
    bool crc_sdsc = tok_sdsc && read_block_len(sd, b_sdsc, 512);
    sd.deselect();

    check("SDSC-ADDR-01",
          "SDSC (ACMD41 HCS=0 → OCR CCS=0): CMD17 argument is a BYTE address "
          "(§ 4.7.4) — arg 2*512 delivers sector 2 with a 512-byte CRC",
          r1_sdsc == 0x00 && tok_sdsc && crc_sdsc && b_sdsc[0] == 0x02 &&
              b_sdsc[1] == 0x00,
          "r1=" + std::to_string(r1_sdsc) +
          " tok=" + (tok_sdsc ? "1" : "0") +
          " crc=" + (crc_sdsc ? "1" : "0") +
          " b0=" + std::to_string(b_sdsc[0]));

    // SDSC-ADDR-02: the shipped path is unchanged — a High Capacity card
    // still takes a 512-byte BLOCK address, so the same sector is reached
    // with the argument 2.
    sd.reset();
    init_card(sd);
    uint8_t r1_sdhc = send_cmd_r1(sd, 17, 2);
    bool tok_sdhc = wait_token(sd);
    uint8_t b_sdhc[512] = {};
    bool crc_sdhc = tok_sdhc && read_block_len(sd, b_sdhc, 512);
    sd.deselect();

    check("SDSC-ADDR-02",
          "SDHC (ACMD41 HCS=1 → OCR CCS=1): CMD17 argument stays a 512-byte "
          "BLOCK address (§ 4.7.4) — arg 2 delivers sector 2",
          r1_sdhc == 0x00 && tok_sdhc && crc_sdhc && b_sdhc[0] == 0x02 &&
              b_sdhc[1] == 0x00,
          "r1=" + std::to_string(r1_sdhc) +
          " tok=" + (tok_sdhc ? "1" : "0") +
          " crc=" + (crc_sdhc ? "1" : "0") +
          " b0=" + std::to_string(b_sdhc[0]));

    // MMC-03 (planned row, closed by GH #94): the SAME argument means two
    // different things in the two capacity classes. Argument 1536 is byte
    // 1536 (= sector 3) on a Standard Capacity card and block 1536 (= byte
    // 786432, past the 8 KB fixture) on a High Capacity one — so one
    // argument produces data in one mode and a past-EOF PARAMETER_ERROR in
    // the other. A card that ignored the class would answer both legs
    // identically.
    sd.reset();
    init_card_sdsc(sd);
    uint8_t r1_dual_sdsc = send_cmd_r1(sd, 17, 1536);
    bool tok_dual = wait_token(sd);
    uint8_t b_dual[512] = {};
    if (tok_dual) read_block(sd, b_dual);
    sd.deselect();

    sd.reset();
    init_card(sd);
    uint8_t r1_dual_sdhc = send_cmd_r1(sd, 17, 1536);
    sd.deselect();

    check("MMC-03",
          "byte-vs-block addressing duality: argument 1536 is byte 1536 "
          "(sector 3) with CCS=0 and block 1536 (past end of a 8 KB image) "
          "with CCS=1 (§ 4.7.4)",
          r1_dual_sdsc == 0x00 && tok_dual && b_dual[0] == 0x03 &&
              r1_dual_sdhc == 0x40,
          "sdsc_r1=" + std::to_string(r1_dual_sdsc) +
          " b0=" + std::to_string(b_dual[0]) +
          " sdhc_r1=" + std::to_string(r1_dual_sdhc));

    // SDSC-ADDR-03: the failure this issue exists to prevent, made loud. A
    // host that passes a SECTOR index to a byte-addressed card is asking for
    // 512 bytes starting at byte 2 — which straddles two physical blocks.
    // Both CSDs declare READ_BLK_MISALIGN = 0 (§ 5.3.2 / § 5.3.3), so § 4.3.2
    // forbids it and § 7.3.2.1 Table 7-9 bit 5 ADDRESS_ERROR is the signal:
    // "a misaligned address which did not match the block length was used in
    // the command". No data token follows a rejected command.
    sd.reset();
    init_card_sdsc(sd);
    uint8_t r1_mis = send_cmd_r1(sd, 17, 2);
    bool tok_mis = wait_token(sd);
    sd.deselect();

    check("SDSC-ADDR-03",
          "SDSC CMD17 with a misaligned byte address (a sector index used as "
          "one) → R1 bit 5 ADDRESS_ERROR and no data token (§ 4.3.2, "
          "§ 7.3.2.1)",
          r1_mis == 0x20 && !tok_mis,
          "r1=" + std::to_string(r1_mis) +
          " tok=" + (tok_mis ? "1" : "0"));

    // SDSC-ADDR-07: CMD18 enforces the same alignment contract at its own
    // call site. CMD17, CMD18 and CMD24 each test it separately, so each
    // needs its own row — a shared helper being correct says nothing about a
    // caller that forgot to call it. Beyond the R1, no stream may start: a
    // rejected CMD18 must leave multi-block mode off, so nothing follows.
    sd.reset();
    init_card_sdsc(sd);
    uint8_t r1_mis18 = send_cmd_r1(sd, 18, 2);
    bool tok_mis18 = wait_token(sd);
    sd.deselect();

    check("SDSC-ADDR-07",
          "SDSC CMD18 with a misaligned byte address → R1 bit 5 "
          "ADDRESS_ERROR, no data token and no stream started (§ 4.3.2, "
          "§ 7.3.2.1)",
          r1_mis18 == 0x20 && !tok_mis18,
          "r1=" + std::to_string(r1_mis18) +
          " tok=" + (tok_mis18 ? "1" : "0"));

    // SDSC-ADDR-04: CMD18 streaming is byte-addressed too, and the stream
    // advances one BLOCK per block — not one raw argument unit.
    sd.reset();
    init_card_sdsc(sd);
    uint8_t r1_ml = send_cmd_r1(sd, 18, 3 * 512);
    bool tok_ml1 = wait_token(sd);
    uint8_t m1[512] = {}; if (tok_ml1) read_block(sd, m1);
    bool tok_ml2 = wait_token(sd, 32);
    uint8_t m2[512] = {}; if (tok_ml2) read_block(sd, m2);
    (void)send_cmd_r1(sd, 12, 0);
    sd.deselect();

    check("SDSC-ADDR-04",
          "SDSC CMD18 starts at the byte address given and advances one "
          "512-byte block per streamed block (§ 4.7.4, § 4.3.2)",
          r1_ml == 0x00 && tok_ml1 && tok_ml2 &&
              m1[0] == 0x03 && m2[0] == 0x04,
          "r1=" + std::to_string(r1_ml) +
          " m1=" + std::to_string(m1[0]) +
          " m2=" + std::to_string(m2[0]));
}

static void test_sdsc_write(SdCardDevice& sd) {
    // SDSC-ADDR-05: CMD24 is byte-addressed on a Standard Capacity card too.
    // Write a recognisable block at byte 6*512, then read it back through a
    // High Capacity session as sector 6 — the two views must agree, which is
    // only true if the SDSC write landed where the byte address pointed.
    sd.reset();
    init_card_sdsc(sd);
    uint8_t r1_w = send_cmd_r1(sd, 24, 6 * 512);

    uint8_t payload[512];
    for (int i = 0; i < 512; ++i)
        payload[i] = static_cast<uint8_t>(0xA5 ^ (i & 0xFF));

    spi_write(sd, 0xFE);
    for (int i = 0; i < 512; ++i) spi_write(sd, payload[i]);
    spi_write(sd, 0xFF);
    spi_write(sd, 0xFF);

    uint8_t resp = 0xFF;
    for (int i = 0; i < 32; ++i) {
        uint8_t b = spi_read(sd);
        if (b != 0xFF && b != 0x00) { resp = b; break; }
    }
    sd.deselect();

    sd.reset();
    init_card(sd);
    uint8_t r1_r = send_cmd_r1(sd, 17, 6);
    bool tok = wait_token(sd);
    uint8_t back[512] = {}; if (tok) read_block(sd, back);
    sd.deselect();

    const bool match = tok && std::memcmp(back, payload, 512) == 0;
    check("SDSC-ADDR-05",
          "SDSC CMD24 writes at the BYTE address given (§ 4.7.4): a block "
          "written at byte 6*512 reads back as sector 6 in an SDHC session",
          r1_w == 0x00 && resp == 0x05 && r1_r == 0x00 && match,
          "r1_w=" + std::to_string(r1_w) +
          " resp=" + std::to_string(resp) +
          " r1_r=" + std::to_string(r1_r) +
          " match=" + (match ? "1" : "0"));

    // SDSC-ADDR-06: a misaligned CMD24 is refused before any data phase.
    // WRITE_BLK_MISALIGN = 0 in both CSDs, so § 4.3.2 forbids a write block
    // crossing a physical block boundary; § 4.3.4 says a command the card
    // rejected in R1 has no data phase. Prove both: the R1 carries
    // ADDRESS_ERROR, and the bytes the host pushes anyway do not reach the
    // image.
    sd.reset();
    init_card_sdsc(sd);
    uint8_t r1_mis = send_cmd_r1(sd, 24, 6 * 512 + 1);
    spi_write(sd, 0xFE);
    for (int i = 0; i < 512; ++i) spi_write(sd, 0x5C);
    spi_write(sd, 0xFF);
    spi_write(sd, 0xFF);
    sd.deselect();

    sd.reset();
    init_card(sd);
    (void)send_cmd_r1(sd, 17, 6);
    bool tok6 = wait_token(sd);
    uint8_t after[512] = {}; if (tok6) read_block(sd, after);
    sd.deselect();

    const bool untouched = tok6 && std::memcmp(after, payload, 512) == 0;
    check("SDSC-ADDR-06",
          "SDSC CMD24 with a misaligned byte address → R1 bit 5 "
          "ADDRESS_ERROR and no data phase; the pushed bytes never reach the "
          "image (§ 4.3.2, § 4.3.4)",
          r1_mis == 0x20 && untouched,
          "r1=" + std::to_string(r1_mis) +
          " untouched=" + (untouched ? "1" : "0"));

    // Restore the fixture content of sector 6 so later rows see the image
    // they were written against.
    sd.reset();
    init_card(sd);
    uint8_t orig[512];
    orig[0] = 0x06; orig[1] = 0x00; orig[2] = 0x00; orig[3] = 0x00;
    for (int i = 4; i < 512; ++i)
        orig[i] = static_cast<uint8_t>((6 + i) & 0xFF);
    (void)send_cmd_r1(sd, 24, 6);
    spi_write(sd, 0xFE);
    for (int i = 0; i < 512; ++i) spi_write(sd, orig[i]);
    spi_write(sd, 0xFF);
    spi_write(sd, 0xFF);
    for (int i = 0; i < 32; ++i) {
        uint8_t b = spi_read(sd);
        if (b != 0xFF && b != 0x00) break;
    }
    sd.deselect();
}

static void test_sdsc_cmd16(SdCardDevice& sd) {
    // SDSC-CMD16-01: on a Standard Capacity card CMD16 SET_BLOCKLEN "sets the
    // block length (in bytes) for all following block commands" (§ 4.3.2),
    // and a shorter length is usable for reads because CSD Version 1.0 fixes
    // READ_BL_PARTIAL to 1 (§ 5.3.2). After CMD16 256, a CMD17 must put
    // exactly 256 bytes in the data field — which the CRC that follows them
    // proves, because § 7.2.4 computes it over the data field.
    sd.reset();
    init_card_sdsc(sd);
    uint8_t r1_16 = send_cmd_r1(sd, 16, 256);
    uint8_t r1_17 = send_cmd_r1(sd, 17, 256);
    bool tok = wait_token(sd);
    uint8_t part[256] = {};
    bool crc_ok = tok && read_block_len(sd, part, 256);
    sd.deselect();

    bool content_ok = true;
    for (int i = 0; i < 256; ++i)
        if (part[i] != static_cast<uint8_t>((256 + i) & 0xFF))
            content_ok = false;

    check("SDSC-CMD16-01",
          "SDSC CMD16 arg=256 is accepted and takes effect: the next CMD17 "
          "transfers exactly 256 bytes from the byte address given, with a "
          "CRC-16 over those 256 bytes (§ 4.3.2, § 5.3.2 READ_BL_PARTIAL=1, "
          "§ 7.2.4)",
          r1_16 == 0x00 && r1_17 == 0x00 && tok && crc_ok && content_ok,
          "r1_16=" + std::to_string(r1_16) +
          " r1_17=" + std::to_string(r1_17) +
          " tok=" + (tok ? "1" : "0") +
          " crc=" + (crc_ok ? "1" : "0") +
          " content=" + (content_ok ? "1" : "0"));

    // SDSC-CMD16-02: the one error § 4.3.2 names applies in BOTH classes —
    // "if block length is set larger than 512 Bytes, the card sets the
    // BLOCK_LEN_ERROR bit" — and a rejected CMD16 must leave the current
    // block length alone, so the following read is still a full block.
    sd.reset();
    init_card_sdsc(sd);
    uint8_t r1_big_sdsc = send_cmd_r1(sd, 16, 1024);
    uint8_t r1_after    = send_cmd_r1(sd, 17, 512);
    bool tok_after = wait_token(sd);
    uint8_t full[512] = {};
    bool crc_full = tok_after && read_block_len(sd, full, 512);
    sd.deselect();

    sd.reset();
    init_card(sd);
    uint8_t r1_big_sdhc = send_cmd_r1(sd, 16, 1024);
    sd.deselect();

    check("SDSC-CMD16-02",
          "CMD16 over 512 bytes is BLOCK_LEN_ERROR in both capacity classes "
          "(R1 bit 6) and leaves the block length unchanged — the next read "
          "still transfers 512 bytes (§ 4.3.2, § 7.3.2.1)",
          (r1_big_sdsc & 0x40) != 0 && (r1_big_sdhc & 0x40) != 0 &&
              r1_after == 0x00 && tok_after && crc_full && full[0] == 0x01,
          "sdsc=" + std::to_string(r1_big_sdsc) +
          " sdhc=" + std::to_string(r1_big_sdhc) +
          " crc512=" + (crc_full ? "1" : "0") +
          " b0=" + std::to_string(full[0]));

    // SDSC-CMD16-03: the High Capacity half of the same sentence — "block
    // length set by CMD16 command does not affect the memory read and write
    // commands. Always 512 Bytes fixed block length is used" (§ 4.3.2). The
    // command is still accepted; the transfer length must not move.
    sd.reset();
    init_card(sd);
    uint8_t r1_16_hc = send_cmd_r1(sd, 16, 256);
    uint8_t r1_17_hc = send_cmd_r1(sd, 17, 1);
    bool tok_hc = wait_token(sd);
    uint8_t hc[512] = {};
    bool crc_hc = tok_hc && read_block_len(sd, hc, 512);
    sd.deselect();

    check("SDSC-CMD16-03",
          "SDHC CMD16 arg=256 is accepted (R1=0x00) but does NOT change the "
          "transfer length — the next CMD17 still delivers 512 bytes "
          "(§ 4.3.2)",
          r1_16_hc == 0x00 && r1_17_hc == 0x00 && tok_hc && crc_hc &&
              hc[0] == 0x01,
          "r1_16=" + std::to_string(r1_16_hc) +
          " r1_17=" + std::to_string(r1_17_hc) +
          " crc512=" + (crc_hc ? "1" : "0") +
          " b0=" + std::to_string(hc[0]));

    // SDSC-CMD16-04: both CSDs declare WRITE_BL_PARTIAL = 0, so a write must
    // be a whole physical block. With the block length shortened for reads, a
    // CMD24 is therefore a BLOCK_LEN_ERROR, rejected at R1 with no data phase
    // (§ 4.3.4) — the bytes the host pushes anyway must not reach the image.
    sd.reset();
    init_card_sdsc(sd);
    (void)send_cmd_r1(sd, 16, 256);
    uint8_t r1_w = send_cmd_r1(sd, 24, 7 * 512);
    spi_write(sd, 0xFE);
    for (int i = 0; i < 256; ++i) spi_write(sd, 0x3C);
    spi_write(sd, 0xFF);
    spi_write(sd, 0xFF);
    sd.deselect();

    sd.reset();
    init_card(sd);
    (void)send_cmd_r1(sd, 17, 7);
    bool tok7 = wait_token(sd);
    uint8_t s7[512] = {}; if (tok7) read_block(sd, s7);
    sd.deselect();

    bool untouched = tok7 && s7[0] == 0x07;
    for (int i = 4; i < 512 && untouched; ++i)
        if (s7[i] != static_cast<uint8_t>((7 + i) & 0xFF)) untouched = false;

    check("SDSC-CMD16-04",
          "SDSC CMD24 after CMD16 256 → R1 bit 6 PARAMETER_ERROR "
          "(WRITE_BL_PARTIAL=0, § 5.3.2) with no data phase (§ 4.3.4); the "
          "pushed bytes never reach the image",
          (r1_w & 0x40) != 0 && untouched,
          "r1_w=" + std::to_string(r1_w) +
          " untouched=" + (untouched ? "1" : "0"));

    // SDSC-CMD16-05: CMD16 sets the block length "for all following block
    // commands" (§ 4.3.2) — CMD18 included. A multi-block stream therefore
    // advances one BLOCK LENGTH per block, not a fixed 512: § 4.3.3 has the
    // card send "continuously blocks of data" from the starting address, and
    // the block is whatever CMD16 last made it.
    //
    // Discriminative shape: with the length at 256 and the stream started at
    // byte 256, the blocks must be image bytes 256..511, 512..767 and
    // 768..1023. A stride hardcoded to 512 would put the second block at
    // 768..1023 instead — and the fixture's rolling pattern makes those two
    // disagree from the second byte onward, so the whole-block comparison
    // below kills it. (The first byte coincides at 0x01 in both, which is
    // exactly why this row compares all 256 bytes rather than the identity
    // prefix that the other CMD18 rows use.)
    //
    // THREE blocks, not two, and the third is the point. The stride is
    // computed at two separate sites — cmd18_read_multiple_block() sets the
    // address of block 2, and the re-prime inside send()'s SENDING_DATA
    // branch sets the address of every block after that. A two-block read
    // exercises only the first site: the second site's result is not
    // observed until block 3 arrives. Verified by mutating each site
    // independently, which is how this row grew from two blocks to three.
    //
    // The CRC each block carries is checked too, so the row pins the data
    // FIELD length as well as the stride between fields (§ 7.2.4).
    sd.reset();
    init_card_sdsc(sd);
    uint8_t r1_16b = send_cmd_r1(sd, 16, 256);
    uint8_t r1_18  = send_cmd_r1(sd, 18, 256);
    bool tok_s1 = wait_token(sd);
    uint8_t s1[256] = {};
    bool crc_s1 = tok_s1 && read_block_len(sd, s1, 256);
    bool tok_s2 = wait_token(sd, 32);
    uint8_t s2[256] = {};
    bool crc_s2 = tok_s2 && read_block_len(sd, s2, 256);
    bool tok_s3 = wait_token(sd, 32);
    uint8_t s3[256] = {};
    bool crc_s3 = tok_s3 && read_block_len(sd, s3, 256);
    (void)send_cmd_r1(sd, 12, 0);
    sd.deselect();

    bool stride_ok = tok_s1 && tok_s2 && tok_s3;
    for (int i = 0; i < 256 && stride_ok; ++i) {
        if (s1[i] != fixture_byte(256 + i)) stride_ok = false;
        if (s2[i] != fixture_byte(512 + i)) stride_ok = false;
        if (s3[i] != fixture_byte(768 + i)) stride_ok = false;
    }

    check("SDSC-CMD16-05",
          "SDSC CMD18 after CMD16 256 streams 256-byte blocks and advances "
          "one BLOCK LENGTH between them at BOTH stride sites — three blocks "
          "are image bytes 256..511, 512..767, 768..1023, not a hardcoded "
          "512-byte stride (§ 4.3.2, § 4.3.3, § 7.2.4)",
          r1_16b == 0x00 && r1_18 == 0x00 && crc_s1 && crc_s2 && crc_s3 &&
              stride_ok,
          "r1_16=" + std::to_string(r1_16b) +
          " r1_18=" + std::to_string(r1_18) +
          " crc=" + (crc_s1 ? "1" : "0") + (crc_s2 ? "1" : "0") +
                    (crc_s3 ? "1" : "0") +
          " stride=" + (stride_ok ? "1" : "0") +
          " s2[1]=" + std::to_string(s2[1]) +
          " want2=" + std::to_string(fixture_byte(513)) +
          " s3[0]=" + std::to_string(s3[0]) +
          " want3=" + std::to_string(fixture_byte(768)));

    // SDSC-CMD16-06: the end-of-image bound scales with the block length
    // too. A 256-byte block starting 256 bytes before the end of the image
    // fits entirely inside it, so § 4.3.2 has nothing to object to and the
    // card must deliver it — the OUT_OF_RANGE condition of § 7.3.2.1 is
    // about the data the command asks for, not about a fixed 512.
    //
    // This is the row that separates "reads block_len_ bytes" from "reads
    // 512 and emits the first block_len_ of them": the latter reads past the
    // end of the file here and turns a legal request into a past-EOF error.
    // Both the length passed to the host read and the bound checked before
    // it have to use the current block length, and only a block at the very
    // end of the image can tell.
    const uint64_t kImageBytes = 16 * 512;   // the shared fixture
    sd.reset();
    init_card_sdsc(sd);
    uint8_t r1_16c = send_cmd_r1(sd, 16, 256);
    uint8_t r1_tail = send_cmd_r1(sd, 17,
                                  static_cast<uint32_t>(kImageBytes - 256));
    bool tok_tail = wait_token(sd);
    uint8_t tail[256] = {};
    bool crc_tail = tok_tail && read_block_len(sd, tail, 256);
    sd.deselect();

    bool tail_ok = tok_tail;
    for (int i = 0; i < 256 && tail_ok; ++i)
        if (tail[i] != fixture_byte(kImageBytes - 256 + i)) tail_ok = false;

    check("SDSC-CMD16-06",
          "SDSC shortened block at the very end of the image is delivered, "
          "not refused: the end-of-image bound and the host read both use "
          "the current block length, not a fixed 512 (§ 4.3.2, § 7.3.2.1)",
          r1_16c == 0x00 && r1_tail == 0x00 && crc_tail && tail_ok,
          "r1_16=" + std::to_string(r1_16c) +
          " r1_17=" + std::to_string(r1_tail) +
          " crc=" + (crc_tail ? "1" : "0") +
          " content=" + (tail_ok ? "1" : "0"));
}

// SDSC-OVL-01 — the direct-NEX read overlay is a SECTOR-indexed, SDHC-only
// compatibility bridge (set_read_overlay(); see is_overlay_addr()). One guard
// keeps a byte-addressed card away from it, and no other row here exercises
// it, because no other row installs an overlay at all: a standard-capacity
// card's addresses are byte offsets into the image and have nothing to do
// with the overlay's sector numbering, so the overlay must never answer one.
//
// The SDSC leg puts two differently-dangerous addresses through that guard.
// A 256-byte stream from byte 256 reaches byte 512, which IS sector 1's
// boundary, and byte 768, which is not a boundary but still DIVIDES to
// sector 1 — so neither an exact match nor a truncating one may be served.
//
// The SDHC leg proves the overlay is reachable at all, so the SDSC leg is a
// real negative rather than a vacuous one.
static void test_sdsc_overlay_guards() {
    const std::string img = make_image(16);
    SdCardDevice card;
    const bool mounted = card.mount(img);
    card.set_read_overlay(1, 1, [](uint32_t, uint8_t* dst) {
        std::memset(dst, 0xEE, 512);
        return true;
    });

    // SDSC leg: a 256-byte stream from byte 256 crosses byte 512 (sector 1,
    // aligned) and byte 768 (sector 1, NOT aligned). Neither may be served
    // from the overlay.
    card.reset();
    init_card_sdsc(card);
    (void)send_cmd_r1(card, 16, 256);
    (void)send_cmd_r1(card, 18, 256);
    bool sdsc_clean = true;
    for (int blk = 0; blk < 3; ++blk) {
        if (!wait_token(card, 32)) { sdsc_clean = false; break; }
        uint8_t b[256] = {};
        for (int i = 0; i < 256; ++i) b[i] = spi_read(card);
        (void)spi_read(card); (void)spi_read(card);   // CRC
        for (int i = 0; i < 256; ++i)
            if (b[i] != fixture_byte(256 + blk * 256 + i)) sdsc_clean = false;
    }
    (void)send_cmd_r1(card, 12, 0);
    card.deselect();

    // SDHC leg: the same sector IS the overlay's, and a block-addressed read
    // of it must come back as overlay content.
    card.reset();
    init_card(card);
    const uint8_t r1 = send_cmd_r1(card, 17, 1);
    const bool tok = wait_token(card);
    uint8_t ovl[512] = {};
    if (tok) read_block(card, ovl);
    card.deselect();
    card.unmount();
    std::remove(img.c_str());

    bool overlay_served = tok && r1 == 0x00;
    for (int i = 0; i < 512 && overlay_served; ++i)
        if (ovl[i] != 0xEE) overlay_served = false;

    check("SDSC-OVL-01",
          "the sector-indexed read overlay answers a block-addressed card "
          "and never a byte-addressed one — not at an address that happens "
          "to be sector-aligned, nor at one that merely divides into an "
          "overlaid sector",
          mounted && sdsc_clean && overlay_served,
          "mounted=" + std::string(mounted ? "1" : "0") +
          " sdsc_clean=" + (sdsc_clean ? "1" : "0") +
          " overlay_served=" + (overlay_served ? "1" : "0"));
}

// SDSC-CMD16-07 — a card that re-negotiates its capacity class mid-session
// must not carry a standard-capacity block length into block-addressed mode.
//
// § 4.3.2 is unambiguous that a High Capacity card "always" transfers 512
// bytes, so the moment ACMD41 comes back with HCS=1 the block length is 512
// by definition, whatever CMD16 made it while the card was standard capacity.
// The sequence that finds it out is
//
//     CMD0 → CMD8 → ACMD41(HCS=0) → CMD16(256) → ACMD41(HCS=1) → CMD18
//
// — legal commands in a legal order, just not an order any real host issues.
// Without the reset in acmd41_sd_send_op_cond(), the stream starts on a block
// boundary and then strides by the stale 256, so a BLOCK-addressed stream
// walks onto byte 768: an address that is not a sector boundary at all. That
// is the root defect. Its nastiest symptom is in the read overlay, where an
// address that merely divides into an overlaid sector would be served that
// sector's contents — a round-2 review probe demonstrated exactly that — but
// the symptom is downstream of this, and this is what the row pins: with a
// block-addressed card the stream transfers 512 bytes per block and advances
// 512 between them, so no non-boundary address is ever formed to begin with.
//
// Each block's CRC is checked, so the data-field length is pinned alongside
// the stride (§ 7.2.4).
static void test_sdsc_recapacity_block_len() {
    const std::string img = make_image(16);
    SdCardDevice card;
    const bool mounted = card.mount(img);

    card.reset();
    (void)send_cmd_r1(card, 0, 0);            // CMD0 GO_IDLE
    (void)send_cmd_r1(card, 8, 0x1AA);        // CMD8 SEND_IF_COND
    (void)send_cmd_r1(card, 55, 0);
    (void)send_cmd_r1(card, 41, 0x00000000);  // ACMD41 HCS=0 → byte-addressed
    const uint8_t r1_16 = send_cmd_r1(card, 16, 256);   // legal for SDSC
    (void)send_cmd_r1(card, 55, 0);
    (void)send_cmd_r1(card, 41, 0x40000000);  // ACMD41 HCS=1 → block-addressed
    (void)send_cmd_r1(card, 58, 0);           // CMD58 READ_OCR
    const uint8_t r1_18 = send_cmd_r1(card, 18, 2);     // BLOCK address 2

    uint8_t blk[3][512] = {};
    bool tok[3] = {};
    bool crc[3] = {};
    for (int i = 0; i < 3; ++i) {
        tok[i] = wait_token(card, 32);
        if (tok[i]) crc[i] = read_block_len(card, blk[i], 512);
    }
    (void)send_cmd_r1(card, 12, 0);
    card.deselect();
    card.unmount();
    std::remove(img.c_str());

    // Blocks are sectors 2, 3 and 4 — byte 1024, 1536, 2048. A stale 256
    // stride would deliver 256-byte blocks at 1024, 1280 and 1536 instead,
    // which fails both the content comparison and the 512-byte CRC.
    bool blocks_ok = tok[0] && tok[1] && tok[2] && crc[0] && crc[1] && crc[2];
    for (int i = 0; i < 512 && blocks_ok; ++i) {
        if (blk[0][i] != fixture_byte(1024 + i)) blocks_ok = false;
        if (blk[1][i] != fixture_byte(1536 + i)) blocks_ok = false;
        if (blk[2][i] != fixture_byte(2048 + i)) blocks_ok = false;
    }

    check("SDSC-CMD16-07",
          "re-negotiating HCS=1 after a standard-capacity CMD16 restores the "
          "512-byte block length (§ 4.3.2): the CMD18 stream transfers 512 "
          "bytes per block and strides 512, so a block-addressed card never "
          "forms an address that is not a block boundary",
          mounted && r1_16 == 0x00 && r1_18 == 0x00 && blocks_ok,
          "mounted=" + std::string(mounted ? "1" : "0") +
          " r1_16=" + std::to_string(r1_16) +
          " r1_18=" + std::to_string(r1_18) +
          " blocks_ok=" + (blocks_ok ? "1" : "0"));
}

// SDSC-CMD16-08 — CMD0 GO_IDLE_STATE returns the block length to its power-up
// value, and there is a real flow that observes it without ACMD41 in between.
//
// CMD0 is the software reset: it puts the card back in the idle state, where
// a host has issued no CMD16 and the block length is the CSD default
// (§ 4.3.2). Every SD init sequence then runs ACMD41, which resets the length
// as well — so on its own that reset would be belt-and-braces. The MMC
// fallback is the exception: FatFs's disk_initialize() gives up on ACMD41 and
// switches to CMD1 when the card does not answer as an SD card, and CMD1
// carries no capacity negotiation and resets nothing. So
//
//     ACMD41(HCS=0) → CMD16(256) → CMD0 → CMD1 → CMD17
//
// reaches a working, initialized card with CMD0 as the last thing that could
// have restored the length. The row asserts the following read is a full
// 512-byte block, which is only true if CMD0 restored it.
static void test_sdsc_cmd0_restores_block_len() {
    const std::string img = make_image(16);
    SdCardDevice card;
    const bool mounted = card.mount(img);

    card.reset();
    (void)send_cmd_r1(card, 0, 0);
    (void)send_cmd_r1(card, 8, 0x1AA);
    (void)send_cmd_r1(card, 55, 0);
    (void)send_cmd_r1(card, 41, 0x00000000);   // SDSC
    const uint8_t r1_16 = send_cmd_r1(card, 16, 256);
    const uint8_t r1_0  = send_cmd_r1(card, 0, 0);   // software reset
    const uint8_t r1_1  = send_cmd_r1(card, 1, 0);   // legacy MMC init
    // Still byte-addressed (CMD1 negotiates no capacity class), so the
    // argument is a byte address.
    const uint8_t r1_17 = send_cmd_r1(card, 17, 2 * 512);
    const bool tok = wait_token(card);
    uint8_t blk[512] = {};
    const bool crc = tok && read_block_len(card, blk, 512);
    card.deselect();
    card.unmount();
    std::remove(img.c_str());

    bool content_ok = tok && crc;
    for (int i = 0; i < 512 && content_ok; ++i)
        if (blk[i] != fixture_byte(1024 + i)) content_ok = false;

    check("SDSC-CMD16-08",
          "CMD0 restores the power-up block length (§ 4.3.2): after "
          "CMD16 256, a CMD0 + legacy-MMC CMD1 init — the one flow that "
          "initialises without ACMD41 — leaves the next read a full 512-byte "
          "block",
          mounted && r1_16 == 0x00 && r1_0 == 0x01 && r1_1 == 0x00 &&
              r1_17 == 0x00 && content_ok,
          "mounted=" + std::string(mounted ? "1" : "0") +
          " r1_16=" + std::to_string(r1_16) +
          " r1_0=" + std::to_string(r1_0) +
          " r1_1=" + std::to_string(r1_1) +
          " r1_17=" + std::to_string(r1_17) +
          " content=" + (content_ok ? "1" : "0"));
}

// SDSC-ADDR-08 — CMD0 clears the negotiated capacity class, so a card cannot
// report a class it was never told about.
//
// The host declares whether it supports high capacity in ACMD41's HCS bit
// (§ 4.2.3), and the card answers with CCS in its OCR (§ 5.1). CMD0 returns
// the card to the idle state, where no such declaration has been made — so
// the answer cannot survive it, for the same reason the CMD16 block length
// cannot (SDSC-CMD16-08).
//
// The legacy MMC path makes this observable instead of theoretical: CMD1
// initialises with no capacity negotiation at all, so
//
//     ACMD41(HCS=1) → CMD0 → CMD1 → CMD58 / CMD17
//
// reaches a working, initialized card whose only capacity declaration came
// from an ACMD41 that belongs to a previous initialisation. The row asserts
// both halves of the consequence: the OCR reports CCS=0, and the following
// CMD17 is byte-addressed (§ 4.7.4) as a CCS=0 card must be.
static void test_sdsc_cmd0_clears_capacity_class() {
    const std::string img = make_image(16);
    SdCardDevice card;
    const bool mounted = card.mount(img);

    card.reset();
    init_card(card);                                  // ACMD41 HCS=1 → SDHC
    const uint8_t r1_0 = send_cmd_r1(card, 0, 0);     // software reset
    const uint8_t r1_1 = send_cmd_r1(card, 1, 0);     // legacy MMC init

    // CMD58 R3: NCR×2 + R1 + 4 OCR bytes. R1 is the first non-0xFF byte, so
    // the next read is OCR byte 0, whose bit 6 is CCS.
    const uint8_t r1_58 = send_cmd_r1(card, 58, 0);
    const uint8_t ocr0  = spi_read(card);
    card.deselect();

    // A CCS=0 card takes BYTE addresses, so sector 2 is reached with 2*512.
    const uint8_t r1_17 = send_cmd_r1(card, 17, 2 * 512);
    const bool tok = wait_token(card);
    uint8_t blk[512] = {};
    const bool crc = tok && read_block_len(card, blk, 512);
    card.deselect();
    card.unmount();
    std::remove(img.c_str());

    bool content_ok = tok && crc;
    for (int i = 0; i < 512 && content_ok; ++i)
        if (blk[i] != fixture_byte(1024 + i)) content_ok = false;

    check("SDSC-ADDR-08",
          "CMD0 clears the negotiated capacity class: after "
          "ACMD41(HCS=1) → CMD0 → legacy-MMC CMD1 the card reports CCS=0 "
          "(§ 4.2.3, § 5.1) and is byte-addressed (§ 4.7.4), instead of "
          "carrying a declaration from a previous initialisation",
          mounted && r1_0 == 0x01 && r1_1 == 0x00 && r1_58 == 0x00 &&
              (ocr0 & 0x40) == 0 && (ocr0 & 0x80) != 0 &&
              r1_17 == 0x00 && content_ok,
          "mounted=" + std::string(mounted ? "1" : "0") +
          " r1_0=" + std::to_string(r1_0) +
          " r1_1=" + std::to_string(r1_1) +
          " r1_58=" + std::to_string(r1_58) +
          " ocr0=" + std::to_string(ocr0) +
          " r1_17=" + std::to_string(r1_17) +
          " content=" + (content_ok ? "1" : "0"));
}

static void test_sdsc_csd() {
    // The CSD rows use their own images: SDSC-CSD-03 needs a capacity that
    // forces a different C_SIZE_MULT than the 8 KB fixture does.
    const std::string small = make_image(16);            // 8 KiB
    const std::string big   = make_sparse_image(16ULL << 20);  // 16 MiB

    uint8_t csd[16] = {};

    // SDSC-CSD-01: a Standard Capacity card answers CMD9 with a CSD Version
    // 1.0 register (§ 5.3.2). CSD_STRUCTURE (bits [127:126], the top two bits
    // of byte 0) is 00, READ_BL_LEN (byte 5 low nibble) is 9 so the declared
    // physical block is the 512 the data path transfers, READ_BL_PARTIAL
    // (byte 6 bit 7) is the 1 this CSD version fixes it to — and the capacity
    // decodes through the v1.0 formula:
    //     (C_SIZE + 1) * 2^(C_SIZE_MULT + 2) * 2^READ_BL_LEN
    {
        SdCardDevice card;
        const bool mounted = card.mount(small);
        init_card_sdsc(card);
        const bool got = mounted && read_csd(card, csd);
        card.deselect();
        card.unmount();

        const uint32_t structure   = (csd[0] >> 6) & 0x03;
        const uint32_t read_bl_len = csd[5] & 0x0F;
        const uint32_t read_bl_partial = (csd[6] >> 7) & 0x01;
        const uint32_t c_size =
            (static_cast<uint32_t>(csd[6] & 0x03) << 10) |
            (static_cast<uint32_t>(csd[7]) << 2) |
            (static_cast<uint32_t>(csd[8]) >> 6);
        const uint32_t c_size_mult =
            (static_cast<uint32_t>(csd[9] & 0x03) << 1) |
            (static_cast<uint32_t>(csd[10]) >> 7);
        const uint64_t capacity = static_cast<uint64_t>(c_size + 1) *
                                  (1ULL << (c_size_mult + 2)) *
                                  (1ULL << read_bl_len);

        check("SDSC-CSD-01",
              "SDSC CMD9 returns a CSD Version 1.0 register (CSD_STRUCTURE=00, "
              "READ_BL_LEN=9, READ_BL_PARTIAL=1) whose "
              "(C_SIZE+1)*2^(C_SIZE_MULT+2)*2^READ_BL_LEN decodes to the "
              "image size (§ 5.3.2)",
              got && structure == 0 && read_bl_len == 9 &&
                  read_bl_partial == 1 && capacity == 8192,
              "got=" + std::string(got ? "1" : "0") +
              " struct=" + std::to_string(structure) +
              " rbl=" + std::to_string(read_bl_len) +
              " rbp=" + std::to_string(read_bl_partial) +
              " c_size=" + std::to_string(c_size) +
              " mult=" + std::to_string(c_size_mult) +
              " cap=" + std::to_string(capacity));
    }

    // SDSC-CSD-02: the High Capacity card keeps its CSD Version 2.0 register
    // (§ 5.3.3) — CSD_STRUCTURE=01, READ_BL_PARTIAL fixed to 0, and a
    // 22-bit C_SIZE that counts 512 KB units. Regression guard for the
    // shipped path as much as a spec assertion.
    {
        SdCardDevice card;
        const bool mounted = card.mount(small);
        init_card(card);
        const bool got = mounted && read_csd(card, csd);
        card.deselect();
        card.unmount();

        const uint32_t structure = (csd[0] >> 6) & 0x03;
        const uint32_t read_bl_partial = (csd[6] >> 7) & 0x01;
        const uint32_t c_size =
            (static_cast<uint32_t>(csd[7] & 0x3F) << 16) |
            (static_cast<uint32_t>(csd[8]) << 8) |
            static_cast<uint32_t>(csd[9]);
        const uint64_t capacity =
            (static_cast<uint64_t>(c_size) + 1) * 512ULL * 1024ULL;

        check("SDSC-CSD-02",
              "SDHC CMD9 returns a CSD Version 2.0 register "
              "(CSD_STRUCTURE=01, READ_BL_PARTIAL=0) whose 22-bit C_SIZE "
              "counts 512 KB units (§ 5.3.3)",
              got && structure == 1 && read_bl_partial == 0 &&
                  c_size == 0 && capacity == 512ULL * 1024ULL,
              "got=" + std::string(got ? "1" : "0") +
              " struct=" + std::to_string(structure) +
              " rbp=" + std::to_string(read_bl_partial) +
              " c_size=" + std::to_string(c_size) +
              " cap=" + std::to_string(capacity));
    }

    // SDSC-CSD-03: the v1.0 encoding has two capacity fields, and which
    // C_SIZE_MULT a card picks depends on its size — C_SIZE is only 12 bits,
    // so a 16 MiB card cannot use the multiplier an 8 KiB card uses. Decoding
    // must still land exactly on the image size.
    {
        SdCardDevice card;
        const bool mounted = card.mount(big);
        init_card_sdsc(card);
        const bool got = mounted && read_csd(card, csd);
        card.deselect();
        card.unmount();

        const uint32_t read_bl_len = csd[5] & 0x0F;
        const uint32_t c_size =
            (static_cast<uint32_t>(csd[6] & 0x03) << 10) |
            (static_cast<uint32_t>(csd[7]) << 2) |
            (static_cast<uint32_t>(csd[8]) >> 6);
        const uint32_t c_size_mult =
            (static_cast<uint32_t>(csd[9] & 0x03) << 1) |
            (static_cast<uint32_t>(csd[10]) >> 7);
        const uint64_t capacity = static_cast<uint64_t>(c_size + 1) *
                                  (1ULL << (c_size_mult + 2)) *
                                  (1ULL << read_bl_len);

        check("SDSC-CSD-03",
              "SDSC CSD v1.0 capacity encoding scales with the image: a "
              "16 MiB card needs C_SIZE_MULT=1 (12-bit C_SIZE cannot reach it "
              "at MULT=4) and still decodes to the exact size (§ 5.3.2)",
              got && c_size_mult == 1 && c_size == 4095 &&
                  capacity == (16ULL << 20),
              "got=" + std::string(got ? "1" : "0") +
              " c_size=" + std::to_string(c_size) +
              " mult=" + std::to_string(c_size_mult) +
              " cap=" + std::to_string(capacity));
    }

    // SDSC-CSD-04: the one image size the v1.0 encoding cannot round DOWN.
    // Capacity is (C_SIZE+1) * MULT * BLOCK_LEN with C_SIZE >= 0, MULT >= 4
    // and BLOCK_LEN = 512, so the smallest register this version can express
    // already says 2048 bytes (§ 5.3.2). An image under that is declared at
    // the floor — the only case where the declared capacity exceeds the file,
    // and therefore the one worth pinning rather than leaving implicit.
    //
    // The second half of the row is why that over-declaration is harmless:
    // nothing in the read path consults the CSD, so a host that believes the
    // 2048 and reads past the real end gets the documented out-of-range R1
    // (§ 7.3.2.1) rather than anything outside the file.
    {
        const std::string tiny = make_sparse_image(1000);
        SdCardDevice card;
        const bool mounted = card.mount(tiny);
        init_card_sdsc(card);
        const bool got = mounted && read_csd(card, csd);
        card.deselect();

        const uint32_t read_bl_len = csd[5] & 0x0F;
        const uint32_t c_size =
            (static_cast<uint32_t>(csd[6] & 0x03) << 10) |
            (static_cast<uint32_t>(csd[7]) << 2) |
            (static_cast<uint32_t>(csd[8]) >> 6);
        const uint32_t c_size_mult =
            (static_cast<uint32_t>(csd[9] & 0x03) << 1) |
            (static_cast<uint32_t>(csd[10]) >> 7);
        const uint64_t capacity = static_cast<uint64_t>(c_size + 1) *
                                  (1ULL << (c_size_mult + 2)) *
                                  (1ULL << read_bl_len);

        // A read inside the declared capacity but past the real file.
        card.reset();
        init_card_sdsc(card);
        const uint8_t r1_past = send_cmd_r1(card, 17, 512);
        card.deselect();
        card.unmount();
        std::remove(tiny.c_str());

        check("SDSC-CSD-04",
              "an image below one MULT unit is declared at the v1.0 floor "
              "(C_SIZE=0, C_SIZE_MULT=0 → 2048 bytes, § 5.3.2) — the only "
              "size the encoding cannot round down — and a read inside that "
              "declaration but past the real file is still refused with "
              "OUT_OF_RANGE (§ 7.3.2.1)",
              got && c_size == 0 && c_size_mult == 0 && capacity == 2048 &&
                  r1_past == 0x40,
              "got=" + std::string(got ? "1" : "0") +
              " c_size=" + std::to_string(c_size) +
              " mult=" + std::to_string(c_size_mult) +
              " cap=" + std::to_string(capacity) +
              " r1_past=" + std::to_string(r1_past));
    }

    std::remove(small.c_str());
    std::remove(big.c_str());
}


// ─── GH #27 S6 — the SD FSM travels (design §10.2 P1, defect D1) ─────
//
// Until S6 this class had NO save_state at all, and its own header said so.
// A rewind or snapshot taken while a loader was streaming a CMD18 multi-block
// read restored a card that was no longer streaming, so the replayed frames
// received a fresh IDLE card's framing where sector bytes belonged. On a Next
// that is most loaders.
//
// The oracle is a SECOND CARD driven identically and never interrupted: the
// bytes the restored card emits for the rest of the stream must be the bytes
// the uninterrupted one emits. Comparing against a hand-written expectation
// would only pin what this test's author believed the stream to be.
void test_s6_state_roundtrip() {
    std::printf("\n--- GH #27 S6: the SD FSM round-trips (P1 / D1) ---\n");

    const std::string img = make_image(16);

    // ── S6-SD-CMD18-MID: interrupted mid-BLOCK, mid-STREAM ──────────────
    //
    // The save is taken 200 bytes into the SECOND sector of a CMD18 stream,
    // which is the state the header comment enumerated and nothing could
    // restore: `multi_block_` + `multi_block_addr_` (which sector comes
    // next), `state_` + `data_block_` + `data_idx_` (where inside this one),
    // and `resp_buf_`/`resp_idx_` (the token framing still owed).
    {
        SdCardDevice source, oracle;
        source.mount(img);
        oracle.mount(img);
        init_card(source);
        init_card(oracle);

        // Both cards start the same CMD18 at sector 3 and are clocked
        // identically up to the save point.
        (void)send_cmd_r1(source, 18, 3);
        (void)send_cmd_r1(oracle, 18, 3);
        for (auto* c : {&source, &oracle}) {
            uint8_t blk[512];
            if (!wait_token(*c)) { std::printf("  (token not found)\n"); }
            read_block(*c, blk);          // sector 3 complete
            (void)wait_token(*c);         // 0xFE of sector 4
            for (int i = 0; i < 200; ++i) (void)spi_read(*c);
        }

        const bool in_flight = source.transfer_in_flight();

        StateWriter w;
        source.save_state(w);
        std::vector<uint8_t> buf(w.position());
        StateWriter w2(buf.data(), buf.size());
        source.save_state(w2);

        // Restore into a DIFFERENT, freshly mounted card — which is what a
        // `.jns` load does, and what `reset()` alone does NOT achieve:
        // `reset()` leaves `data_block_` holding the sector it was streaming,
        // so a declaration that dropped that field would still pass. Mutation
        // testing found exactly that.
        SdCardDevice fresh;
        fresh.mount(img);
        StateReader r(buf.data(), buf.size());
        fresh.load_state(r);
        SdCardDevice& live = fresh;

        // The rest of the stream, from both cards, byte for byte: the
        // remaining 312 data bytes + 2 CRC of sector 4, then two whole
        // further sectors with their inter-block tokens.
        std::vector<uint8_t> got, want;
        for (int i = 0; i < 312 + 2 + 2 * (1 + 512 + 2); ++i) {
            got.push_back(spi_read(live));
            want.push_back(spi_read(oracle));
        }

        std::string detail;
        if (got != want) {
            for (size_t i = 0; i < got.size(); ++i) {
                if (got[i] != want[i]) {
                    detail = "first divergence at offset " + std::to_string(i) +
                             ": got 0x" + std::to_string(got[i]) + " want 0x" +
                             std::to_string(want[i]);
                    break;
                }
            }
        }
        check("S6-SD-CMD18-MID",
              "a save taken 200 bytes into the second sector of a CMD18 "
              "stream restores a card that is still streaming: the rest of "
              "the stream is byte-identical to an uninterrupted card",
              got == want && !got.empty(), detail);

        // The same instant is what §11.3's last row called mid-transfer
        // (retired by GH #396); the observable stays for these rows.
        check("S6-SD-INFLIGHT-01",
              "a card part-way through a CMD18 block reports the transfer "
              "in flight",
              in_flight);
    }

    // ── S6-SD-INFLIGHT-02: and an idle card does not ─────────────────────
    {
        SdCardDevice sd;
        sd.mount(img);
        init_card(sd);
        uint8_t blk[512];
        (void)send_cmd_r1(sd, 17, 2);
        (void)wait_token(sd);
        read_block(sd, blk);
        // The SENDING_DATA -> IDLE transition happens on the send() AFTER
        // the last CRC byte (sd_card.cpp's `case State::SENDING_DATA`), so
        // the card is still legitimately in flight at the CRC and settles on
        // the next clock the host gives it. Clock it, as a host does.
        (void)spi_read(sd);
        check("S6-SD-INFLIGHT-02",
              "a card that has finished a CMD17 block and been clocked once "
              "more owes the host nothing and reports no transfer in flight",
              !sd.transfer_in_flight());
    }

    // ── S6-SD-ADDRESSING: the capacity class survives the round trip ─────
    //
    // GH #94's two fields decide how EVERY subsequent address is read. A
    // restore that lost them would serve sector N*512 for sector N with no
    // error anywhere, which is the silent-corruption failure D1 names.
    {
        SdCardDevice sd;
        sd.mount(img);
        init_card_sdsc(sd);              // HCS = 0 -> byte addressing
        (void)send_cmd_r1(sd, 16, 512);

        StateWriter m;
        sd.save_state(m);
        std::vector<uint8_t> buf(m.position());
        StateWriter w(buf.data(), buf.size());
        sd.save_state(w);
        sd.reset();                      // wipes sdhc + block_len + init
        StateReader r(buf.data(), buf.size());
        sd.load_state(r);

        // A byte-addressed card reads sector 2 at BYTE address 1024. If the
        // restore had lost `host_supports_sdhc_`, the same argument would be
        // read as block 1024 and the read would fail past end-of-image.
        uint8_t blk[512] = {};
        (void)send_cmd_r1(sd, 17, 2 * 512);
        const bool tok = wait_token(sd);
        read_block(sd, blk);
        check("S6-SD-ADDRESSING",
              "the negotiated capacity class (host_supports_sdhc_ + "
              "block_len_) survives save/restore: a byte-addressed card "
              "still reads sector 2 from byte address 1024",
              tok && blk[0] == 2 && blk[1] == 0 && blk[2] == 0);
    }

    // ── S6-SD-ADDRESSING-HC: the SDHC direction ─────────────────────────
    //
    // S6-SD-ADDRESSING above tests the SDSC direction, and MUTATION TESTING
    // showed that is not enough: dropping `host_supports_sdhc_` and
    // `block_len_` from the declaration killed no row, because a restore that
    // lost them lands on `reset()`'s values — which for an SDSC card are the
    // values it wanted anyway. The discriminating direction is the one where
    // the negotiated value DIFFERS from the power-on one.
    {
        SdCardDevice sd;
        sd.mount(img);
        init_card(sd);                   // HCS = 1 -> block addressing

        StateWriter m;
        sd.save_state(m);
        std::vector<uint8_t> buf(m.position());
        StateWriter w(buf.data(), buf.size());
        sd.save_state(w);
        sd.reset();                      // host_supports_sdhc_ -> false
        StateReader r(buf.data(), buf.size());
        sd.load_state(r);

        // A block-addressed card reads sector 3 from ARGUMENT 3. A restore
        // that lost the bit would read byte address 3 — inside sector 0, and
        // misaligned — so the magic would be sector 0's, or the read would be
        // refused outright.
        uint8_t blk[512] = {};
        (void)send_cmd_r1(sd, 17, 3);
        const bool tok = wait_token(sd);
        read_block(sd, blk);
        check("S6-SD-ADDRESSING-HC",
              "…and the SDHC direction, which is the one that discriminates: "
              "a block-addressed card still reads sector 3 from argument 3 "
              "after a restore, where a card that had fallen back to "
              "reset()'s byte addressing would serve sector 0",
              tok && blk[0] == 3 && blk[4] == static_cast<uint8_t>(3 + 4),
              "blk0=" + std::to_string(blk[0]) + " blk4=" +
                  std::to_string(blk[4]));
    }

    // ── S6-SD-BLOCKLEN: CMD16's length survives, observably ─────────────
    {
        SdCardDevice sd;
        sd.mount(img);
        init_card_sdsc(sd);              // SDSC: CMD16 actually takes effect
        (void)send_cmd_r1(sd, 16, 256);  // a length reset() would not restore

        StateWriter m;
        sd.save_state(m);
        std::vector<uint8_t> buf(m.position());
        StateWriter w(buf.data(), buf.size());
        sd.save_state(w);
        sd.reset();                      // block_len_ -> 512
        StateReader r(buf.data(), buf.size());
        sd.load_state(r);

        // Count the DATA FIELD: a 256-byte block ends its data after 256
        // bytes and the two CRC bytes follow. Read 256 data bytes, then the
        // two CRC, and require the CRC to be the one computed over 256 bytes
        // — the independent oracle already in this suite.
        (void)send_cmd_r1(sd, 17, 0);
        const bool tok = wait_token(sd);
        uint8_t data[256] = {};
        for (int i = 0; i < 256; ++i) data[i] = spi_read(sd);
        const uint8_t crc_hi = spi_read(sd);
        const uint8_t crc_lo = spi_read(sd);
        const uint16_t want = crc16_xmodem(data, 256);
        check("S6-SD-BLOCKLEN",
              "the CMD16 block length survives save/restore OBSERVABLY: the "
              "restored card's data field is 256 bytes and its CRC is the one "
              "over those 256, where a card that had fallen back to reset()'s "
              "512 would still be delivering data when the CRC was read",
              tok && crc_hi == static_cast<uint8_t>(want >> 8) &&
                  crc_lo == static_cast<uint8_t>(want & 0xFF));
    }

    // ── S6-SD-INFLIGHT-03: the term that mutation testing found untested ─
    //
    // `transfer_in_flight()` tests `multi_block_` INDEPENDENTLY of `state_`,
    // and dropping that term killed no row: every in-flight case the other
    // two rows reach also has `state_ != IDLE`. The case the term exists for
    // is an open CMD18 stream across a CS DEASSERT — SPI-mode cards pause on
    // CS high and only CMD12 or a new command ends the stream (row CMD18-05,
    // the 2026-07-10 NextZXOS-boot fix). NextZXOS's esxDOS driver holds a
    // stream open across driver calls exactly like this, so it is the
    // realistic mid-transfer instant, not a corner.
    {
        SdCardDevice sd;
        sd.mount(img);
        init_card(sd);
        (void)send_cmd_r1(sd, 18, 2);
        (void)wait_token(sd);
        for (int i = 0; i < 100; ++i) (void)spi_read(sd);
        sd.deselect();                   // CS high: the stream PAUSES
        check("S6-SD-INFLIGHT-03",
              "a paused-but-open CMD18 stream still reports the transfer in "
              "flight after a CS deassert — the case `multi_block_` is tested "
              "for independently of `state_`, and the one NextZXOS's esxDOS "
              "driver is in between driver calls",
              sd.transfer_in_flight());
    }

    // ── S6-SD-RESP-FORGED: a count from a FILE never sizes a write ───────
    //
    // `resp_count` is a u8, so a stream can claim 255 response bytes against
    // a 32-byte declared capacity. The restore CHECKS the count and never
    // obeys it; mutation testing showed no row noticed when it did, which is
    // the bug that has appeared four times in this issue.
    {
        SdCardDevice sd;
        sd.mount(img);
        init_card(sd);
        // CMD9 leaves the LONGEST response part-emitted (23 bytes, 3 of them
        // already clocked by send_cmd_r1), so the card is in RESPONDING with
        // a live cursor — the state in which the count actually decides how
        // long the card keeps handing bytes out.
        (void)send_cmd_r1(sd, 9, 0);

        StateWriter m;
        sd.save_state(m);
        std::vector<uint8_t> buf(m.position());
        StateWriter w(buf.data(), buf.size());
        sd.save_state(w);

        // The forged byte: `resp_count` sits after `state` (1) + `cmd_buf`
        // (6) + `cmd_idx` (1) in a standalone stream.
        buf[8] = 0xFF;
        StateReader r(buf.data(), buf.size());
        sd.load_state(r);

        // Clock the whole DECLARED capacity. A card that obeyed the forged
        // count would still be handing out buffer here, and for 222 bytes
        // after that.
        for (int i = 0; i < 32; ++i) (void)spi_read(sd);
        check("S6-SD-RESP-FORGED",
              "a stream claiming 255 response bytes restores at most the 32 "
              "the DECLARATION allows: the count is checked, never obeyed, so "
              "a file can neither size a write nor keep the card responding "
              "past the bytes the stream actually carried",
              !sd.transfer_in_flight());
    }

    // ── S6-SD-BLOCKLEN-FORGED: the field that SIZES A WRITE ─────────────
    //
    // `block_len_` is the one restored field that sizes a write:
    // `load_read_block()` passes it to `file_.read(data_block_, block_len_)`
    // and `data_block_` is `uint8_t[512]`. Restored unclamped, a forged
    // 0x00100000 wrote 3 584 bytes of real SD image past the array — through
    // `data_idx_`, the booleans, the overlay `std::function` and into the
    // `std::fstream` declared after it, whose locale then crashed the
    // destructor. `load_read_block`'s own `byte_addr + block_len_ >
    // file_size_` bound does essentially nothing against it, because a real
    // image is far larger than 512 bytes.
    //
    // The invariant is the class's own and predates this: CMD16 answers
    // `arg == 0 || arg > kBlockLen` with R1 PARAMETER_ERROR. The loader now
    // enforces what the command enforces.
    {
        // The offset is DERIVED from the declaration — state(1) + cmd_buf(6)
        // + cmd_idx(1) + resp_count(1) + resp_buf(32) + resp_idx(2) +
        // data_block(512) + data_idx(2) + data_crc_count(1) + data_crc(2) +
        // data_token_received(1) + initialized(1) + app_cmd(1) +
        // host_supports_sdhc(1) — and then CHECKED before it is used, so a
        // field added ahead of it makes this row fail rather than quietly
        // forge its neighbour.
        const std::size_t kBlockLenOffset =
            1 + 6 + 1 + 1 + 32 + 2 + 512 + 2 + 1 + 2 + 1 + 1 + 1 + 1;

        // 4 096 is the headline value, and the number matters: the overflow
        // needs `byte_addr + block_len_ <= file_size_` to get PAST
        // `load_read_block`'s own bound, and this fixture's image is 8 KB —
        // so 4 096 reaches `file_.read()` and writes 4 096 - 512 = 3 584
        // bytes of real image past the array. A larger forgery is refused by
        // that bound for THIS image and would sail past it against a 1 GB
        // card, which is the size every real user has.
        struct { uint32_t forged; const char* what; } cases[] = {
            { 4096u,       "4096"       },   // reaches file_.read(): +3584
            { 0x00100000u, "1 MiB"      },
            { 513u,        "513"        },   // one past the physical block
            { 0u,          "zero"       },   // CMD16's other rejected arm
        };
        bool all_ok = true;
        std::string detail;
        for (const auto& c : cases) {
            SdCardDevice sd;
            sd.mount(img);
            init_card(sd);

            StateWriter m;
            sd.save_state(m);
            std::vector<uint8_t> buf(m.position());
            StateWriter w(buf.data(), buf.size());
            sd.save_state(w);

            uint32_t at_offset = 0;
            std::memcpy(&at_offset, buf.data() + kBlockLenOffset, 4);
            if (at_offset != 512) {       // the legitimate value, in place
                all_ok = false;
                detail += "offset no longer holds block_len ";
                break;
            }
            std::memcpy(buf.data() + kBlockLenOffset, &c.forged, 4);

            SdCardDevice victim;
            victim.mount(img);
            StateReader r(buf.data(), buf.size());
            victim.load_state(r);

            // In range, and specifically the power-on length.
            if (victim.block_len_for_test() != 512) {
                all_ok = false;
                detail += std::string(c.what) + " -> " +
                          std::to_string(victim.block_len_for_test()) + " ";
            }

            // AND THEN DRIVE THE REAL PATH — deliberately NOT guarded by the
            // check above. Reading the invariant back would prove the clamp
            // and never reach `load_read_block()`, which is where the
            // overflow is; a row that avoids the faulting path is not a
            // regression test for it. With the clamp gone this CMD17 writes
            // 3 584 bytes past `data_block_`, through the overlay
            // `std::function` and into the `std::fstream` that follows it,
            // and the process dies in `~SdCardDevice`. A crash is a loud
            // failure of this suite, which is the correct outcome.
            uint8_t blk[512] = {};
            (void)send_cmd_r1(victim, 17, 5);
            const bool tok = wait_token(victim);
            read_block(victim, blk);
            if (!tok || blk[0] != 5) {
                all_ok = false;
                detail += std::string(c.what) + ": card did not serve "
                          "sector 5 ";
            }
        }
        check("S6-SD-BLOCKLEN-FORGED",
              "a forged block length is checked against the class's own CMD16 "
              "invariant (1..512) and restored to the power-on 512: the one "
              "field that SIZES A WRITE cannot be set out of range by a "
              "stream, and the card still serves its sectors afterwards",
              all_ok, detail);
    }

    // ── S6-SD-CMDIDX-FORGED: the write cursor, and an off-by-one ────────
    //
    // `receive()`'s RECEIVING_CMD arm does `cmd_buf_[cmd_idx_++] = tx` with
    // no bound of its own — unlike the `data_block_` write beside it, which
    // guards with `< kBlockLen`. The restore's clamp was `> sizeof(cmd_buf_)`
    // and therefore let a forged 6 through untouched, writing one byte past a
    // 6-byte array. A clamp that is off by one is worse than none: it reads
    // as covered.
    //
    // WHAT THIS ROW CAN AND CANNOT SEE, stated because the difference
    // matters: the fault is an out-of-bounds WRITE of one byte into padding,
    // and no behavioural assertion on this build can observe it — the card
    // dispatches the same command either way. So the row asserts the
    // INVARIANT directly, through an accessor that exists for that reason,
    // rather than a downstream symptom that does not differ.
    {
        const std::size_t kCmdIdxOffset = 1 + 6;
        const uint8_t forged[] = { 6, 7, 200, 255 };
        bool all_ok = true;
        std::string detail;
        for (uint8_t f : forged) {
            SdCardDevice sd;
            sd.mount(img);
            init_card(sd);

            StateWriter m;
            sd.save_state(m);
            std::vector<uint8_t> buf(m.position());
            StateWriter w(buf.data(), buf.size());
            sd.save_state(w);
            buf[kCmdIdxOffset] = f;

            SdCardDevice victim;
            victim.mount(img);
            StateReader r(buf.data(), buf.size());
            victim.load_state(r);

            // A WRITE cursor, so the largest legal value is the last
            // writable slot — one less than the size.
            if (victim.cmd_cursor_for_test() > 5) {
                all_ok = false;
                detail += std::to_string(f) + " -> " +
                          std::to_string(victim.cmd_cursor_for_test()) + " ";
            }
        }
        check("S6-SD-CMDIDX-FORGED",
              "a forged command cursor is clamped to the LAST WRITABLE SLOT "
              "(5), not to the array's size: `cmd_buf_[cmd_idx_++] = tx` has "
              "no bound of its own, so a restored 6 wrote one byte past a "
              "6-byte array through a clamp that was there and was off by one",
              all_ok, detail);
    }

    // ── S6-SD-SAVE-PURE: the write path does not disturb the card ───────
    //
    // `describe_state` marshals `resp_buf_` through a staging array and
    // rebuilds the vector from it on BOTH paths (the declaration must not
    // branch on `d.writing()`). That makes the write direction a container
    // REBUILD, which is `state_desc.h`'s write-back shape (c) — the one that
    // rests on an invariant rather than on construction, and therefore the
    // one that needs a row. Save twice and require the two streams to be
    // byte-identical AND the queued response to have survived intact.
    {
        SdCardDevice sd, oracle;
        sd.mount(img);
        oracle.mount(img);
        init_card(sd);
        init_card(oracle);
        (void)send_cmd_r1(sd, 9, 0);      // CMD9: the LONGEST response, 23 B
        (void)send_cmd_r1(oracle, 9, 0);

        StateWriter m;
        sd.save_state(m);
        std::vector<uint8_t> a(m.position()), b(m.position());
        StateWriter wa(a.data(), a.size());
        sd.save_state(wa);
        StateWriter wb(b.data(), b.size());
        sd.save_state(wb);

        // The oracle was never saved. Both must now emit the same tail.
        std::vector<uint8_t> got, want;
        for (int i = 0; i < 24; ++i) {
            got.push_back(spi_read(sd));
            want.push_back(spi_read(oracle));
        }
        check("S6-SD-SAVE-PURE",
              "saving twice emits byte-identical streams and leaves the "
              "queued CMD9 response advancing exactly as an unsaved card's "
              "does: the staging round-trip on the write path is a no-op",
              a == b && !a.empty() && got == want);
    }

    // ── S6-SD-DEFAULTS-01: §12.2's gate ─────────────────────────────────
    //
    // Every declared default in `describe_state` is a SECOND COPY of a
    // power-on value that also lives in `reset()`, and §12.2 requires the
    // two to be compared or the copy silently keeps a pre-audit value
    // (GH #246 in miniature). This is that comparison, field by field.
    {
        SdCardDevice sd;
        sd.mount(img);
        init_card(sd);
        (void)send_cmd_r1(sd, 18, 1);     // leave the FSM far from power-on
        sd.reset();

        jnext::save::DefaultCheckDesc d;
        sd.describe_state(d);

        std::string detail;
        for (const auto& m : d.mismatches())
            detail += m.field + " declared=" + m.declared + " reset=" +
                      m.actual + " ";
        check("S6-SD-DEFAULTS-01",
              "every declared default equals the value reset() leaves, per "
              "field (§12.2's gate on the second copy of a power-on value)",
              d.mismatches().empty(), detail);
        check("S6-SD-DEFAULTS-02",
              "…and the gate actually saw the fields, so a pass cannot mean "
              "it saw none: 19 scalars declare a default and exactly one "
              "(data_crc, which reset() does not establish) does not",
              d.defaulted() == 19 && d.undefaulted() == 1,
              "defaulted=" + std::to_string(d.defaulted()) +
                  " undefaulted=" + std::to_string(d.undefaulted()));
    }

    std::remove(img.c_str());
}

int main() {
    std::printf("SD card compliance tests\n");
    std::printf("====================================\n\n");

    // Small image: 16 sectors (8 KB) is plenty for the fixtures above.
    std::string img = make_image(16);
    SdCardDevice sd;
    if (!sd.mount(img)) {
        std::fprintf(stderr, "FATAL: failed to mount %s\n", img.c_str());
        std::remove(img.c_str());
        return 1;
    }

    test_init(sd);
    test_sd_loghot(sd);              // SD-LOGHOT-01/02 (GH #244)
    test_cmd17_read(sd);
    test_cmd18_stream(sd);
    test_nac_gap(sd);                // SD-NAC-01..05 (GH #84, GH #98)
    test_cmd18_end_of_image(sd);
    test_cmd18_cs_deassert_aborts(sd);
    test_cmd18_stream_survives_deselect(sd);
    test_cmd13_status(sd);
    test_cmd16_set_blocklen(sd);
    test_cmd23_block_count(sd);
    test_cmd24_write(sd);
    test_write_busy_window(sd);       // SD-BUSY-01..03 (GH #177)
    test_write_busy_not_after_reject();  // SD-BUSY-04 (GH #177)
    test_write_busy_cs_deassert(sd);      // SD-BUSY-05 (GH #177 review)
    test_readonly_mount();
    test_write_protected();          // SDWP-01 (GH #558)
    test_outside_change();           // SDCOH-07, SDCOH-09 (GH #558)
    test_readonly_guard();           // SD-RO-03..08 (GH #455)
    test_mmc_cmd1_init(sd);

    // TASK2-TESTCOV — retroactive regression coverage for DivMMC/SD/SPI
    // pass-3..pass-10 fixes. Each test cites the specific fix commit and
    // VHDL/SD-spec reference.
    test_sd_16_cmd16_idle_bit(sd);   // 24a1bc4 (pass-5)
    test_sd_17_cmd24_gap_bytes(sd);  // c7acf9e (pass-4)
    test_sd_18_unhandled_cmd(sd);    // 6ebfd2b (pass-8)
    test_sd_19_unknown_acmd(sd);     // 6ebfd2b (pass-8)
    test_sd_20_cmd55_fallthrough(sd); // ff84d3e (pass-9)
    test_sd_appcmd(sd);              // SD-APPCMD-01..05, 07, 08 (GH #628)
    test_sd_appcmd_pause();          // SD-APPCMD-06 (GH #628)

    // BOOT-SD-01 / BOOT-SD-02 / SD-15 use their own local SdCardDevice +
    // images so they don't disturb the shared `sd` and `img` above.
    test_boot_sd_01();
    test_boot_sd_02();

    // GH #27 S6 — the SD FSM travels in a snapshot (design §10.2 P1).
    test_s6_state_roundtrip();
    test_sd_15_mount_full_reset();   // 24a1bc4 (pass-5)
    test_sd_21_cmd24_past_eof();     // V12-DIVMMC-02 + V13-DIVMMC-01 (pass-13 verify-audit)
    test_sd_22_cmd8_r7_cmdver(sd);   // V12-DIVMMC-03 (pass-12 reviewer-promoted)
    test_sd_23_cmd17_past_eof_r1_paramerror();  // V12-DIVMMC-04 (pass-12 reviewer-promoted)
    test_sd_24_cmd24_pre_token_ignored();        // V12-DIVMMC-06 (pass-12 reviewer-promoted)
    test_sd_25_cmd24_past_eof_no_data_phase();   // V13-DIVMMC-01 (pass-13 verify-audit)
    test_sd_26_cmd18_midstream_past_eof_error_token();  // V14-DIVMMC-01 (pass-14 verify-audit)
    test_sd_27_cmd8_r7_r1_post_init();           // V14-DIVMMC-02 (pass-14 verify-audit)
    test_sd_28_cmd24_ro_image_write_error();     // V15-DIVMMC-01 (pass-15 verify-audit)
    test_sd_29_acmd41_hcs_reflected_in_ocr();    // V17-DIVMMC-01 (pass-17 verify-audit)
    test_sd_30_full_duplex_stream_advance();     // V18-DIVMMC-NIT-01 (pass-18 reviewer fix)
    test_sd_31_full_duplex_responding_state();   // V18-DIVMMC-NIT-01 (pass-18 reviewer fix)
    test_sd_33_cmd10_cid_mdt_year();             // V24-DIVMMC-01 (pass-24 convergence pressure-test)

    // ─── Task 26 SPI/SD conformance batch (2026-07-11) ────────────────
    test_task26_ncr_two_idle_bytes(sd);          // item 1 — Ncr = 2 idle bytes
    test_task26_cmd58_no_ff_payload(sd);         // item 2 — CMD58 no $FF payload
    test_task26_data_block_crc();                // item 3 — real data-block CRC-16

    // ─── GH #94 — SDSC (byte-addressed) card support ──────────────────
    test_sdsc_addressing(sd);   // SDSC-ADDR-01..04/07 + MMC-03
    test_sdsc_write(sd);        // SDSC-ADDR-05/06
    test_sdsc_cmd16(sd);        // SDSC-CMD16-01..06
    test_sdsc_overlay_guards(); // SDSC-OVL-01
    test_sdsc_recapacity_block_len();  // SDSC-CMD16-07
    test_sdsc_cmd0_restores_block_len();  // SDSC-CMD16-08
    test_sdsc_cmd0_clears_capacity_class();  // SDSC-ADDR-08
    test_sdsc_csd();            // SDSC-CSD-01..04

    // ─── WONT / RE-HOME rows (no skip()) ───────────────────────────────
    //
    // WONT SD-01 (G159) — CMD0 CRC validation + CMD59 CRC-toggle handler not
    //   modelled. SD spec § 4.5: card MUST validate CMD0 CRC; CMD59 toggles
    //   general CRC validation. Current behaviour: cmd_buf_[5] (CRC byte) is
    //   ignored on all commands; CMD59 falls through to illegal-command.
    //   Reason: TBBlue master + FatFs disk-io never toggle CRC validation;
    //   no observed firmware client validates CRC. User impact today: nil.
    //   Revisit if: third-party Z80 SD library or new TBBlue firmware version
    //   exercises CMD59 / depends on CRC enforcement.
    //
    // RE-HOME SD-10 (G40 CMD9 SEND_CSD) — NOT a WONT. CMD9 SEND_CSD IS
    //   modelled: `SdCardDevice::cmd9_send_csd()` (src/peripheral/sd_card.cpp)
    //   synthesises a full 16-byte CSD-V2 register (C_SIZE derived from
    //   `file_size_`, per SD spec § 5.3.3), required by enNxtmmc.rom /
    //   supervisor SD-init flow at $1925/$1F3D — without it the firmware
    //   reads $FF for all 16 CSD bytes and aborts the boot (see that
    //   function's own comment). Implemented 2026-05-06 (`5183d294`), fixed
    //   2026-05-11 (`0af78514`) and 2026-07-25 (`95f58ea8`, GH #98); this
    //   comment block was stale from before that work landed. Live coverage:
    //   `SD-NAC-04` above asserts the Nac-gap contract AND the CSD payload
    //   (csd0==0x40, CSD_STRUCTURE=01).
    //
    // RE-HOME SD-11 (G40 CMD10 SEND_CID) — NOT a WONT. CMD10 SEND_CID IS
    //   modelled: `SdCardDevice::cmd10_send_cid()` (src/peripheral/sd_card.cpp)
    //   synthesises a full 16-byte CID register (MID/OID/PNM/PSN/MDT per SD
    //   spec § 5.2). Same implementation history as SD-10 above. Live
    //   coverage: `SD-NAC-05` above asserts the Nac-gap contract AND the CID
    //   payload (cid0==0x03, manufacturer ID); `SD-33` (`V24-DIVMMC-01`,
    //   test_sd_33_cmd10_cid_mdt_year()) asserts the CID Manufacturing Date
    //   field decode.
    //
    // WONT SD-15 (G40 CMD25 WRITE_MULTIPLE_BLOCK) — multi-block write state
    //   machine not modelled. Spec: CMD25 starts a multi-write stream
    //   terminated by a 0xFD stop token; each block prefixed with 0xFC.
    //   Current behaviour: CMD25 falls through to default → R1 only; host
    //   would see protocol error.
    //   Reason: TBBlue master verified 2026-05-03d — `CMD25` is `#define`d in
    //   `loader/inc/mmc.h:59` and `app/src/ff/diskio.c:29` but **never
    //   invoked**. FatFs `disk_write()` at diskio.c:382 uses single-block CMD24
    //   in a loop. Loader (mmc.s) is read-only.
    //   Future re-implementation: if NextZXOS or a third-party SD library
    //   adopts CMD25 for write performance, parallel the existing CMD18
    //   multi-read path: new `multi_block_write_` flag, recognise 0xFC
    //   (continue) / 0xFD (stop) tokens in `RECEIVING_DATA`, emit data-response
    //   0x05 + busy bytes between blocks. Approx. 50 LOC + test, ~1h with
    //   reviewer. Symmetric with our CMD18 implementation.
    //
    // WONT MMC-02 (G41) — MMC-mode CMD8 illegal-command response not modelled.
    //   Reason: an MMC card rejects CMD8; jnext's card answers it with a
    //   proper R7 in both capacity classes, because CMD8 is what tells an SD
    //   host the card is SDv2 in the first place. Modelling the rejection
    //   needs a card-type switch the emulator does not have (CMD1 selects an
    //   init PATH, not a card type).
    //   Revisit if: an MMC-only emulation mode is ever requested.
    //
    // CLOSED MMC-03 (G41, GH #94, 2026-09-23) — byte-vs-block addressing
    //   duality IS modelled now, and MMC-03 is a live check() row in
    //   test_sdsc_addressing() above. The card follows the capacity class the
    //   host negotiated with ACMD41's HCS bit and reports back in CMD58's
    //   OCR CCS bit: byte addresses when CCS=0, 512-byte block addresses when
    //   CCS=1 (SD Phys Layer Simplified Spec § 4.7.4). Its planned-row entry
    //   was removed from test/traceability-exceptions.conf in the same
    //   change — a planned ID and an asserted ID may not coexist.

    sd.unmount();
    std::remove(img.c_str());

    std::printf("\n====================================\n");
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n",
                g_total + g_skip, g_pass, g_fail, g_skip);
    if (!g_skipped.empty()) {
        std::printf("\nSkipped rows:\n");
        for (const auto& s : g_skipped)
            std::printf("  SKIP %s: %s\n", s.id, s.reason);
    }
    return g_fail ? 1 : 0;
}
