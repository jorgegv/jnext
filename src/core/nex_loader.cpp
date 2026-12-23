#include "core/nex_loader.h"
#include "core/emulator.h"
#include "core/log.h"
#include "video/palette.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <string>

/// Read a little-endian uint16_t from a byte buffer.
static uint16_t read_u16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

/// Read a little-endian uint32_t from a byte buffer.
static uint32_t read_u32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

/// Two-digit uppercase hex, for diagnostics built as std::string.
static std::string hex2(uint8_t v) {
    static const char* kDigits = "0123456789ABCDEF";
    return std::string{kDigits[v >> 4], kDigits[v & 0x0F]};
}

/// V1.3 big Layer 2 screen block: 81920 bytes = 5 banks (nexload2.asm:623-624
/// loads 10 MMU pages of $2000 each, starting at LAYER2_BANK*2 = page 18).
static constexpr size_t L2_BIG_SIZE = 81920;
/// V1.3 copper code block (nexload2.asm:757 `ld bc,$800`).
static constexpr size_t COPPER_BLOCK_SIZE = 2048;

/// True when the NEX file carries a 512-byte palette block ahead of the
/// screen data. tbblue/src/asm/nexload/nexload.asm:426-427:
///
///   ld a,(IsLoadingScr):and 128:jr nz,.skppal      ; bit 7 NO_PAL  → no palette
///   ld a,(IsLoadingScr):and %11010:jr nz,.skppal   ; ULA|HIRES|HICOL → no palette
///   ld ix,$c200:ld bc,$200:call fread              ; else: read 512 bytes
///
/// So the palette belongs to the two paletted screen kinds — Layer 2 (bit 0)
/// AND **LoRes** (bit 2) — not to Layer 2 alone, which is what jnext used to
/// assume. The file sizes of ped7g's nexload2 conformance pair are the
/// discriminating evidence (issue #156):
///
///   tmLoRes.nex      29696 = 512 hdr + **512 pal** + 12288 LoRes + 16384 bank
///   tmLoResNoPal.nex 29184 = 512 hdr +       0     + 12288 LoRes + 16384 bank
///
/// Without the LoRes palette counted, the 512 bytes were reported as
/// "trailing padding" and every following block was read 512 bytes early.
///
/// V1.3's LOADSCR bit 6 (EXT2) is paletted too — nexload2.asm:72 HASPAL =
/// LAYER2|LORES|EXT2 — and issue #162 now decodes those screen kinds, so bit 6
/// is included below. All three V1.3 screens (Layer 2 320x256, Layer 2
/// 640x256, tilemode) carry the same optional 512-byte block under the same
/// +128 rule (nexload2.asm:130-132).
///
/// The ULA / HiRes / HiColour exclusion belongs to nexload.asm, so it applies
/// only to headers nexload.asm can parse — i.e. V1.0-V1.2. A V1.3 header can
/// ONLY be parsed by nexload2.asm (the distro loader refuses the version
/// outright, `LoaderVersion db $12` at nexload.asm:749), and nexload2's test
/// has no exclusion at all (nexload2.asm:296-:300):
///
///   ld a,(nexHeader.LOADSCR)
///   and NEXLOAD_LOADSCR_HASPAL|NEXLOAD_LOADSCR_NOPAL
///   jr z,.NoPalLoad                ; neither layer2 or lores screen
///   call p,LoadFilePalette         ; do this only when "no pal" bit is zero
///
/// With HASPAL = LAYER2|LORES|EXT2 (:72), that routine looks at bit 6 only as
/// one of three "has a palette" bits — never as the thing that decides whether
/// the exclusion applies, because it has no exclusion to apply. So the gate is
/// the header's VERSION, not bit 6 (issue #178). Keying it on bit 6 — as this
/// predicate did after issue #169 — got the reported ULA|EXT2 case right but
/// left the narrower one wrong: a V1.3 file mixing an old screen bit with
/// LAYER2 or LORES and NO bit 6 (say LAYER2|ULA) carries its palette on real
/// hardware, while jnext followed nexload.asm:426-:427 and omitted it, sizing
/// the file 512 bytes short and shifting the start of every following block —
/// the "wrong sizing loads garbage" failure mode of issue #156.
///
/// `v13` is the caller's `is_v13()` / "version is V1.3" answer. Note this is
/// the one V1.3 decision in this file NOT keyed on bit 6; that is the point.
static bool nex_has_palette_block(uint8_t sf, bool v13) {
    if (sf & NexHeader::SCREEN_NO_PAL) return false;
    if (!v13 &&
        (sf & (NexHeader::SCREEN_ULA | NexHeader::SCREEN_HIRES | NexHeader::SCREEN_HICOLOUR)))
        return false;
    return (sf & (NexHeader::SCREEN_LAYER2 | NexHeader::SCREEN_LORES |
                  NexHeader::SCREEN_EXT2)) != 0;
}

/// The classic screen-block bits (Layer 2, ULA, LoRes, HiRes, HiColour) of
/// `sf` whose data block a loader really consumes. nexload2.asm's
/// LoadScreenBlock (:628-:632) is entered for every block whose trigger bit is
/// set (:304-:310), but its first act is
///
///   ld a,(nexHeader.LOADSCR2) : inc hl : cp (hl) : ret nz
///
/// and all five classic definitions carry LOADSCR2_NONE = 0 (:618-:622). So
/// with ANY non-zero byte at offset 152 -- bit 6 set or not -- the call
/// returns at once: nothing is read, the file position does not move, and no
/// NextREG, port or border write happens (those follow at :634-:635). The
/// screen is skipped, not seeked over; the bytes it would have held are read
/// as whatever block comes next. V1.0-V1.2 files are modelled on the distro
/// nexload.asm, which has no field 152; nexload2 also accepts them
/// (:566-:567) but it is not the loader jnext follows for them, so the skip
/// applies to V1.3 headers only.
static uint8_t nex_classic_blocks(uint8_t sf, uint8_t sf2, bool v13) {
    constexpr uint8_t kClassic =
        NexHeader::SCREEN_LAYER2 | NexHeader::SCREEN_ULA | NexHeader::SCREEN_LORES |
        NexHeader::SCREEN_HIRES | NexHeader::SCREEN_HICOLOUR;
    return (v13 && sf2 != NexHeader::SCREEN2_NONE) ? static_cast<uint8_t>(sf & ~kClassic) : sf;
}

/// Bytes of optional screen data (palette + screen blocks) a NEX header
/// declares, in the exact order and sizes NexLoader::apply() consumes them.
/// Lets load() compute the header-described region (header + screens +
/// [copper] + banks). Bytes after that boundary remain host-backed for
/// self-streaming NEX files (issues #29/#84).
///
/// Returns false — with `why` filled in — when the header declares a screen
/// this loader cannot size. That refusal is the point: the previous code
/// silently returned 0 for an unrecognised flag, so the header-described
/// region came out short and EVERY subsequent bank was then read from the
/// wrong file offset, loading garbage without a single diagnostic
/// (issue #156 Scope, issue #162).
static bool nex_screen_bytes(const NexHeader& h, size_t& out, std::string& why) {
    const uint8_t sf = h.screen_flags;
    // Same test as NexLoader::is_v13(); this helper is a free function and
    // sees only the header. load() calls it after parsing the version string.
    const bool v13 = std::memcmp(h.version, "V1.3", 4) == 0;
    out = 0;

    if (sf & ~NexHeader::SCREEN_KNOWN_MASK) {
        why = "screen_flags has unassigned bit(s) set (0x" +
              hex2(static_cast<uint8_t>(sf & ~NexHeader::SCREEN_KNOWN_MASK)) +
              "); the size of the screen block they declare is unknown";
        return false;
    }

    // Palette block — shared rule, see nex_has_palette_block() above.
    if (nex_has_palette_block(sf, v13)) out += 512;

    // Screen data blocks, in file order (nexload2.asm:614-625 — "order of
    // block definitions must be same as block order in file"). A V1.3 header
    // with a non-zero field 152 carries no classic block: see
    // nex_classic_blocks().
    const uint8_t blk = nex_classic_blocks(sf, h.screen_flags2, v13);
    if (blk & NexHeader::SCREEN_LAYER2)   out += 49152;
    if (blk & NexHeader::SCREEN_ULA)      out += 6912;
    if (blk & NexHeader::SCREEN_LORES)    out += 12288;
    if (blk & NexHeader::SCREEN_HIRES)    out += 12288;
    if (blk & NexHeader::SCREEN_HICOLOUR) out += 12288;

    // Bit 6 and field 152 belong to V1.3 alone. nexload.asm (V1.0-V1.2) tests
    // only bits 7 and 0-4 (:424-:510): bit 6 is ignored, no block is read for
    // it, and byte 152 is never read, so such a header declares no V1.3 screen
    // (the palette rule above still applies, :426-:428).
    if (v13 && (sf & NexHeader::SCREEN_EXT2)) {
        switch (h.screen_flags2) {
            case NexHeader::SCREEN2_L2_320x256:
            case NexHeader::SCREEN2_L2_640x256:
                out += L2_BIG_SIZE;
                break;
            case NexHeader::SCREEN2_TILEMODE:
                // No data block at all: "Tilemap data are stored in regular
                // (!) bank 5 - no specialized data block is used"
                // (nexload2.asm:133; block def :625 loads 0 pages).
                break;
            default:
                // nexload2.asm:623-:625 define exactly three EXT2 blocks, and
                // LoadScreenBlock (:630-:632) returns at `cp (hl) : ret nz`
                // for every other byte 152 (0, 4, 255, ...): no block is
                // read, nothing is written, the loader carries on with the
                // next block. No header check refuses it (checkHeader,
                // :544-:570). So for a V1.3 header the value declares no
                // data block.
                break;
        }
    }

    return true;
}

// ram_required_kb / ram_required_fits — defined inline in nex_loader.h
// (G155). Inline keeps unit tests linkable without jnext_core.

/// Write `len` bytes from `src` into a physical 8K RAM page via the MMU.
/// Temporarily maps the page into slot 7 (0xE000-0xFFFF), writes, then restores.
static void write_to_page(Mmu& mmu, uint8_t page, const uint8_t* src, size_t page_offset, size_t len)
{
    constexpr int TEMP_SLOT = 7;
    constexpr uint16_t SLOT_BASE = 0xE000;

    uint8_t saved = mmu.get_page(TEMP_SLOT);
    mmu.set_page(TEMP_SLOT, page);

    for (size_t i = 0; i < len; ++i) {
        mmu.write(static_cast<uint16_t>(SLOT_BASE + page_offset + i), src[i]);
    }

    mmu.set_page(TEMP_SLOT, saved);
}

/// Write `len` bytes into RAM starting at the given 8K page and offset within that page.
/// Handles crossing page boundaries.
static void write_to_ram(Mmu& mmu, uint16_t start_page, size_t start_offset,
                         const uint8_t* src, size_t len)
{
    size_t remaining = len;
    size_t src_pos = 0;
    uint16_t page = start_page;
    size_t page_off = start_offset;

    while (remaining > 0) {
        size_t chunk = std::min(remaining, static_cast<size_t>(0x2000) - page_off);
        write_to_page(mmu, static_cast<uint8_t>(page), src + src_pos, page_off, chunk);
        src_pos += chunk;
        remaining -= chunk;
        ++page;
        page_off = 0;
    }
}

/// Fill `len` bytes of bank 5 from bank-5 offset `off` (< 0x2000) with `value`.
static void clear_bank5(Mmu& mmu, size_t off, size_t len, uint8_t value)
{
    const std::vector<uint8_t> fill(len, value);
    write_to_ram(mmu, 10, off, fill.data(), len);
}

/// Ingest one 12288-byte NEX LoRes / HiRes / HiColour screen block into
/// bank 5 the way the reference loader does: TWO 6144-byte reads separated
/// by a 2048-byte hole — NOT one contiguous 12288-byte run (issue #68).
///
/// tbblue/src/asm/nexload/nexload.asm, shipped `ELSE` path of each block
/// (the `IFDEF testing` / `IFDEF testing8000` branches are debug-only and
/// are not assembled into the released loader):
///
///   LoRes    :472  ld ix,$4000 : ld bc,$1800 : call fread
///            :474  ld ix,$6000 : ld bc,$1800 : call fread
///   HiRes    :488  ld ix,$4000 : ld bc,$1800 : call fread
///            :490  ld ix,$6000 : ld bc,$1800 : call fread
///   HiColour :505  ld ix,$4000 : ld bc,$1800 : call fread
///            :507  ld ix,$6000 : ld bc,$1800 : call fread
///
/// nexload runs with bank 5 at $4000-$7FFF (it never remaps MMU slots 2/3
/// — only MMU_REGISTER_6/7 are touched, nexload.asm:441-443,:514 — and it
/// loads bank 5 itself with `ld ix,$4000 : ld bc,$4000`, nexload.asm:525).
/// So $4000 is bank-5 offset 0x0000 (page 10 offset 0) and $6000 is
/// bank-5 offset 0x2000 (page 11 offset 0) — the second half does NOT
/// follow the first at offset 0x1800.
///
/// The 2048 untouched bytes at $5800-$5FFF (bank-5 offset 0x1800-0x1FFF)
/// are the classic ULA attribute area, which none of these three modes
/// use: `video/lores.vhd:93-94` adds 1 to lores_addr bits 13:11 (i.e.
/// +0x800) for y >= 96, so the bottom 48 LoRes rows are read from
/// 0x2000-0x37FF and 0x1800-0x1FFF is skipped entirely. HiRes / HiColour
/// (Timex modes) likewise place their second half at 0x2000.
static void write_split_screen_block(Mmu& mmu, const uint8_t* src)
{
    constexpr size_t HALF = 6144;  // $1800 — one fread
    write_to_ram(mmu, 10, 0, src,        HALF);  // $4000 → bank-5 0x0000
    write_to_ram(mmu, 11, 0, src + HALF, HALF);  // $6000 → bank-5 0x2000
}

// render_progress_mark — defined inline in nex_loader.h (G156). Inline
// keeps unit tests linkable without jnext_core, same rationale as
// ram_required_kb above.

/// Apply the three writes that end a loading-screen block in nexload.asm,
/// making the just-ingested screen actually visible. The values come from
/// nex_loading_screen_display() (nex_loader.h) — see its citation block.
///
/// Port addressing matches what the Z80 puts on the bus in the reference
/// loader: `ld bc,4667 : out (c),a` drives the full 16-bit 0x123B, while
/// `out (255),a` drives 0xFF in the low byte and a copy of A in the high
/// byte (jnext's port 0xFF handler matches on the low byte only, but the
/// full address is passed so the call is bus-accurate).
static void set_loading_screen_display(Emulator& emu, NexScreenKind kind, uint8_t hires_colour)
{
    const NexScreenDisplay d = nex_loading_screen_display(kind, hires_colour);
    emu.port().out(0x123B, d.port_123b);
    emu.nextreg().write(0x15, d.nr_15);
    emu.port().out(static_cast<uint16_t>((static_cast<uint16_t>(d.port_ff) << 8) | 0x00FF),
                   d.port_ff);
    Log::emulator()->debug("NEX: loading screen displayed - $123B={:#04x} NR$15={:#04x} $FF={:#04x}",
                           d.port_123b, d.nr_15, d.port_ff);
}

/// CRC-32C (Castagnoli), reflected, polynomial 0x82F63B78.
///
/// This mirrors sjasmplus's `crc32c_append_sw` (crc32c/crc32c.cpp), which is
/// the code that actually writes the field: it XORs the incoming value with
/// 0xFFFFFFFF on entry and the result with 0xFFFFFFFF on exit, so successive
/// calls chain to the same value a single call over the concatenated buffers
/// would give. Seeding a whole-file checksum with 0 therefore runs the
/// STANDARD CRC-32C (init 0xFFFFFFFF, final XOR 0xFFFFFFFF) — the wiki's
/// "initial value is zero" describes this chaining seed, not the CRC register.
uint32_t NexLoader::crc32c_append(uint32_t crc, const uint8_t* data, size_t len)
{
    static uint32_t table[256];
    static bool table_ready = false;
    if (!table_ready) {
        constexpr uint32_t POLY = 0x82F63B78u;
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t res = i;
            for (int k = 0; k < 8; ++k) {
                res = (res & 1u) ? (POLY ^ (res >> 1)) : (res >> 1);
            }
            table[i] = res;
        }
        table_ready = true;
    }

    crc ^= 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

/// Compute the V1.3 CRC-32C of an already-open NEX file: file content from
/// offset 512 to EOF (including any appended custom binary), then the first
/// 508 bytes of the header, stopping ahead of the checksum field itself
/// (wiki "Alternative NEX file formats" offset 508; sjasmplus io_nex.cpp
/// SNexFile::calculateCrc32C).
static bool compute_nex_crc32c(std::ifstream& f, uint64_t file_size, uint32_t& out)
{
    constexpr size_t CHUNK = 64 * 1024;
    std::vector<uint8_t> buf(CHUNK);
    uint32_t crc = 0;

    f.clear();
    f.seekg(512);
    uint64_t remaining = file_size - 512;
    while (remaining > 0) {
        const size_t want = static_cast<size_t>(std::min<uint64_t>(remaining, CHUNK));
        f.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(want));
        if (f.gcount() != static_cast<std::streamsize>(want)) return false;
        crc = NexLoader::crc32c_append(crc, buf.data(), want);
        remaining -= want;
    }

    f.clear();
    f.seekg(0);
    f.read(reinterpret_cast<char*>(buf.data()), 508);
    if (f.gcount() != 508) return false;
    out = NexLoader::crc32c_append(crc, buf.data(), 508);
    return true;
}

bool NexLoader::probe_version(const std::string& path, uint8_t& version_bcd,
                              char version_str[5])
{
    // GH #228 — see the header doc-comment. Reads the version prologue only,
    // but applies the one check load() applies: the file must hold a whole
    // 512-byte header. The "Next" bytes are NOT checked (GH #556): the NEXLOAD
    // that NextZXOS ships reads 512 bytes and gates on the version digits alone
    // (v18, 0x20E4-0x2106; nexload.asm:289-291), so a file it runs must not be
    // refused here either.
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    char prologue[512];
    f.read(prologue, sizeof(prologue));
    if (!f) return false;
    std::memcpy(version_str, prologue + 4, 4);
    version_str[4] = '\0';
    version_bcd = nex_version_bcd(prologue + 4);
    return true;
}

NexLoader::PreBoot NexLoader::preboot_check(const std::string& path, bool nex_extension,
                                            uint8_t& version_bcd, char version_str[5])
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return PreBoot::NotNex;
    char head[512];
    f.read(head, sizeof(head));
    if (!f) return PreBoot::NotNex;                       // shorter than a header
    if (!nex_extension && std::memcmp(head, "Next", 4) != 0) return PreBoot::NotNex;
    std::memcpy(version_str, head + 4, 4);
    version_str[4] = '\0';
    version_bcd = nex_version_bcd(head + 4);
    return version_bcd > kNexLoaderVersionBcd ? PreBoot::TooNew : PreBoot::Ok;
}

const uint8_t* NexLoader::bank_data(int bank) const
{
    constexpr size_t kBankSize = 16384;
    if (!loaded_ || bank < 0 || bank >= 112 || !header_.banks[bank]) return nullptr;
    if (bank_data_offset_ < 512) return nullptr;
    size_t offset = static_cast<size_t>(bank_data_offset_ - 512);
    for (const int b : kBankOrder) {
        if (b >= 112 || !header_.banks[b]) continue;
        if (offset + kBankSize > file_data_.size()) return nullptr;
        if (b == bank) return file_data_.data() + offset;
        offset += kBankSize;
    }
    return nullptr;
}

bool NexLoader::load(const std::string& path)
{
    loaded_ = false;
    file_data_.clear();
    file_size_ = 0;
    payload_offset_ = 0;

    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) {
        Log::emulator()->error("NEX: cannot open '{}'", path);
        return false;
    }

    const auto end_pos = f.tellg();
    if (end_pos < 0) {
        Log::emulator()->error("NEX: cannot determine size of '{}'", path);
        return false;
    }
    const uint64_t file_size = static_cast<uint64_t>(end_pos);
    file_size_ = file_size;
    if (file_size < 512) {
        Log::emulator()->error("NEX: file '{}' too small ({} bytes, need >= 512)", path, file_size);
        return false;
    }

    // Read raw header bytes
    uint8_t raw[512];
    f.seekg(0);
    f.read(reinterpret_cast<char*>(raw), 512);

    // The first four bytes are not validated (GH #556): the NEXLOAD that
    // NextZXOS ships (v18, header check at 0x20E4-0x2106; source ancestor
    // nexload.asm:289-291) never reads them, it gates on the version digits
    // alone, and a file it runs must run here. Say so, but go on.
    if (std::memcmp(raw, "Next", 4) != 0) {
        Log::emulator()->warn("NEX: '{}' starts with {:02X} {:02X} {:02X} {:02X}, not 'Next'; "
                              "NextZXOS's .nexload does not check those bytes either, loading on",
                              path, raw[0], raw[1], raw[2], raw[3]);
    }

    // Parse header fields
    std::memcpy(header_.magic, raw + 0, 4);
    std::memcpy(header_.version, raw + 4, 4);
    header_.ram_required      = raw[8];
    header_.num_banks         = raw[9];
    header_.screen_flags      = raw[10];
    header_.border_colour     = raw[11];
    header_.sp                = read_u16(raw + 12);
    header_.pc                = read_u16(raw + 14);
    header_.extra_files       = read_u16(raw + 16);
    std::memcpy(header_.banks, raw + 18, 112);
    header_.loading_bar       = raw[130];
    header_.loading_bar_colour = raw[131];
    header_.loading_delay     = raw[132];
    header_.start_delay       = raw[133];
    header_.preserve_regs     = raw[134];
    header_.core_version[0]   = raw[135];
    header_.core_version[1]   = raw[136];
    header_.core_version[2]   = raw[137];
    header_.hires_colour      = raw[138];
    header_.entry_bank        = raw[139];
    header_.file_handle       = read_u16(raw + 140);

    // V1.3 fields (offsets 142-158 + 508). In a V1.0-V1.2 file these bytes
    // are the zeroed reserved area, so parsing them unconditionally is safe;
    // every *use* below is gated on the version being V1.3.
    header_.expansion_bus     = raw[142];
    header_.checksum_flag     = raw[143];
    header_.banks_offset      = read_u32(raw + 144);
    header_.cli_buffer_addr   = read_u16(raw + 148);
    header_.cli_buffer_size   = read_u16(raw + 150);
    header_.screen_flags2     = raw[152];
    header_.copper_flag       = raw[153];
    std::memcpy(header_.tilemode_cfg, raw + 154, 4);
    header_.loading_bar_y     = raw[158];
    header_.crc32c            = read_u32(raw + 508);

    // Loader-version gate (nexload.asm:290-291):
    //
    //   ld a,(V_MAJOR):sub '0':and %1111:SWAPNIB:ld b,a
    //   ld a,(V_MINOR):and %1111:or b:ld b,a       ; B = BCD, "V1.2" -> $12
    //   ld a,(LoaderVersion):cp b:jp c,loaderUpdate
    //
    // `jp c` fires when the LOADER's version is below the FILE's, i.e. only a
    // file from the future is refused; an older file always loads. jnext used
    // to warn and load anyway, which silently mis-parses a newer layout — the
    // exact failure issue #156 records for V1.3, where undecoded screen bits
    // made nex_screen_bytes() undercount and every bank was then read from the
    // wrong offset. Refusing loudly beats loading garbage.
    //
    // The ceiling is 0x13 as of issue #162: the V1.3 screen kinds ARE decoded
    // now (nex_screen_bytes handles all three and refuses anything it cannot
    // size), so V1.3 files load. ped7g's `nexload2/s p a c e.nex` — a V1.3
    // file with screen_flags=0x00 and zero banks, briefly an expected casualty
    // while the ceiling was 0x12 — loads again. Rows NEXVER-05 (V1.3 loads)
    // and NEXVER-06 (V9.9 still refused) pin both sides of the gate.
    //
    // Raising this constant is not a formality: it must move in the SAME
    // change that teaches nex_screen_bytes() the new version's screen kinds,
    // or the loader accepts a layout it cannot size.
    header_.version_bcd = nex_version_bcd(header_.version);
    if (kNexLoaderVersionBcd < header_.version_bcd) {
        Log::emulator()->error(
            "NEX: '{}' is version '{:.4s}' but this loader supports up to V{:x}.{:x}; "
            "refusing to load (a newer layout would be mis-parsed)",
            path, header_.version,
            (kNexLoaderVersionBcd >> 4) & 0x0F, kNexLoaderVersionBcd & 0x0F);
        return false;
    }

    // Core-version requirement (nexload.asm:308-316). Reported, NOT enforced:
    // the reference loader reads NR 0x00 first and SKIPS the whole check when
    // it reads 8 ("emulator") — `cp 8:jp z,.ok` at nexload.asm:311. jnext
    // reports 0x0A (real hardware) because NextZXOS's ROM1 machine-ID branch
    // needs it (src/port/nextreg.cpp:220-225, test MID-01), so the faithful
    // reading is not "enforce the check" but "the check does not apply to us".
    // jnext's own NR 0x01/NR 0x0E core version is a nominal 3.02.03 that does
    // not track feature-for-feature with any real core, so enforcing it would
    // refuse working files for a number that means little here. Warn instead,
    // naming both versions, so an unsupported-core failure is diagnosable.
    if (!nex_core_version_ok(header_.core_version[0], header_.core_version[1],
                             header_.core_version[2],
                             adv_major_, adv_minor_, adv_subminor_)) {
        Log::emulator()->warn(
            "NEX: '{}' asks for core {}.{:02}.{:02}, above the {}.{:02}.{:02} jnext reports; "
            "loading anyway (nexload.asm:311 skips this check on emulators)",
            path, header_.core_version[0], header_.core_version[1], header_.core_version[2],
            adv_major_, adv_minor_, adv_subminor_);
    }

    // Locate the end of the fixed machine-state image. Count the banks the
    // presence bitmap actually declares — apply() loads
    // exactly these (header_.banks[bank] != 0). The header's num_banks scalar
    // (offset 9) is decorative: the reference nexload.asm never reads it and
    // jnext's apply() never has either, so trusting it here would false-reject
    // a well-formed NEX whose num_banks disagrees with the bitmap. (issue #10)
    size_t declared_banks = 0;
    for (int b = 0; b < 112; ++b) {
        if (header_.banks[b]) ++declared_banks;
    }
    // A well-formed NEX has num_banks (offset 9) equal to the bitmap count. A
    // mismatch means the file is technically malformed; the bitmap is what
    // apply() loads, so warn and proceed with the bitmap rather than reject.
    if (header_.num_banks != declared_banks) {
        Log::emulator()->warn(
            "NEX: '{}' header num_banks={} disagrees with the bank bitmap ({} bank(s) present); "
            "num_banks is decorative - loading the banks the bitmap declares and hoping for the best.",
            path, header_.num_banks, declared_banks);
    }
    size_t screen_bytes = 0;
    std::string why;
    if (!nex_screen_bytes(header_, screen_bytes, why)) {
        // Refuse rather than mis-size. A wrong screen-region size shifts the
        // start of EVERY bank, so the file would "load" into garbage with no
        // diagnostic at all (issue #156 Scope, issue #162).
        Log::emulator()->error("NEX: '{}' declares a screen this loader cannot size: {}",
                               path, why);
        return false;
    }

    const bool v13 = is_v13();

    // V1.3 copper code block: 2048 bytes after the last screen data block
    // (wiki offset 153; nexload2.asm:315-317, :755-758).
    const size_t copper_bytes =
        (v13 && header_.copper_flag) ? COPPER_BLOCK_SIZE : 0;

    // Where the first bank's data starts. V1.3 states it outright at offset
    // 144; V1.0-V1.2 files leave it 0 and it must be derived.
    const uint64_t derived_bank_offset = 512 + screen_bytes + copper_bytes;
    uint64_t bank_offset = derived_bank_offset;

    if (v13 && header_.banks_offset != 0 &&
        header_.banks_offset != derived_bank_offset) {
        // The spec's stated purpose for this field is to let a loader skip
        // blocks it does not understand, so the header — not our derivation
        // — is the authority on where banks begin. Going BACKWARDS is the
        // one case that cannot be a future block: it would overlap data we
        // already parsed, so the header is self-inconsistent and we refuse.
        if (header_.banks_offset < derived_bank_offset) {
            Log::emulator()->error(
                "NEX: '{}' header banks_offset={} is before the end of the blocks its own "
                "header describes ({}); the header is inconsistent",
                path, header_.banks_offset, derived_bank_offset);
            return false;
        }
        Log::emulator()->warn(
            "NEX: '{}' header banks_offset={} disagrees with the {} bytes of blocks its header "
            "describes; trusting the header and skipping the {} intervening byte(s) - they are "
            "presumably a block type this loader does not know",
            path, header_.banks_offset, derived_bank_offset,
            header_.banks_offset - derived_bank_offset);
        bank_offset = header_.banks_offset;
    }
    bank_data_offset_ = bank_offset;

    const uint64_t expected_size = bank_offset + declared_banks * 16384;
    payload_offset_ = expected_size;
    if (file_size < expected_size) {
        Log::emulator()->error(
            "NEX: '{}' is truncated - file is {} bytes, header describes {} bytes",
            path, file_size, expected_size);
        return false;
    }

    // Optional V1.3 checksum. Verified and reported, but NOT load-blocking:
    // the reference loader does not check it at all ("intended for PC tools
    // ... not for regular loading of NEX files", wiki offset 508), so
    // refusing here would reject files real hardware runs.
    if (v13 && header_.checksum_flag) {
        uint32_t computed = 0;
        if (!compute_nex_crc32c(f, file_size, computed)) {
            Log::emulator()->error("NEX: '{}' declares a CRC-32C but could not be re-read to "
                                   "verify it", path);
        } else {
            computed_crc32c_ = computed;
            if (computed == header_.crc32c) {
                checksum_status_ = NexChecksum::Valid;
                Log::emulator()->debug("NEX: '{}' CRC-32C {:#010x} verified", path, computed);
            } else {
                checksum_status_ = NexChecksum::Invalid;
                Log::emulator()->error(
                    "NEX: '{}' CRC-32C MISMATCH - header says {:#010x}, file computes {:#010x}; "
                    "the file is corrupt or was modified. Loading anyway (the reference loader "
                    "does not check this field).",
                    path, header_.crc32c, computed);
            }
        }
    }

    // Large trailing regions are self-streamed payloads. They are useful only
    // when the NEX header asks nexload to keep the file open and deliver its
    // handle (any non-zero file_handle); valid self-streamers are loaded
    // without slurping their potentially-huge payload into host RAM. With
    // file_handle=0 the real loaders read the declared banks, close the file
    // and run the program, with no file-size check and nothing ever reading
    // the trailing bytes (nexload2.asm:390-395 `call fclose`,
    // nexload.asm:547-551). jnext does the same, with a warning (GH #250 —
    // Spectron2084 carries 293120 such bytes and runs; this replaces issue
    // #10's refusal).
    const bool keep_open = keeps_file_open();   // any non-zero file_handle
    const bool ignored_payload = file_size > expected_size + 16384 && !keep_open;
    if (ignored_payload) {
        Log::emulator()->warn(
            "NEX: '{}' is an extended NEX file - {} bytes follow the {} bank(s) its header "
            "describes (file {} bytes, expected {}), but its file_handle is 0, so the file is "
            "closed after loading. Loading only the declared banks and ignoring the trailing "
            "bytes, as nexload does.",
            path, file_size - expected_size, declared_banks, file_size, expected_size);
    }

    // Read only the region apply() consumes. Any appended payload stays in the
    // host file; when keep_open, Emulator's extended-NEX bridge serves it lazily.
    const size_t data_size = static_cast<size_t>(expected_size - 512);
    file_data_.resize(data_size);
    f.seekg(512);
    f.read(reinterpret_cast<char*>(file_data_.data()), static_cast<std::streamsize>(data_size));
    if (!f) {
        Log::emulator()->error("NEX: failed reading {} declared data bytes from '{}'",
                              data_size, path);
        return false;
    }

    if (file_size > expected_size && keep_open) {
        Log::emulator()->info(
            "NEX: '{}' carries {} appended payload bytes; keeping them host-backed",
            path, file_size - expected_size);
    } else if (file_size > expected_size && !ignored_payload) {
        Log::emulator()->info(
            "NEX: '{}' carries {} trailing padding bytes; ignoring them",
            path, file_size - expected_size);
    }

    Log::emulator()->info("NEX: loaded '{}' - version={:.4s} banks={} screen_flags={:#04x} "
                          "pc={:#06x} sp={:#06x} entry_bank={} border={}",
                          path, header_.version, header_.num_banks, header_.screen_flags,
                          header_.pc, header_.sp, header_.entry_bank, header_.border_colour);

    loaded_ = true;
    return true;
}

NexEntryState NexLoader::entry_state() const
{
    NexEntryState st;
    st.has_entry = header_.pc != 0;

    NexEntryRegs& r = st.regs;
    r.pc  = header_.pc;
    r.hl  = header_.pc;
    r.sp  = header_.sp;
    r.af  = 0x0044;
    r.iy  = 0x5C3A;
    r.i   = 0x09;
    r.im  = 1;
    r.af2 = 0x0149;
    r.bc2 = 0x0B00;
    r.de2 = 0x369B;
    r.hl2 = 0x339B;
    // BC when no handle travels in it (file_handle 0, or 0x4000 and above):
    // see Emulator::load_nex() for the loader sources behind the two values.
    r.bc  = is_v13() ? 0x00FF : 0x0000;

    if (is_v13()) {
        // nexload2.asm:379-388 — `ld de,(CLIBUFFER)`, and only when both
        // the address and the size are non-zero `ld hl,innerBuffer :
        // ldir`, which leaves DE one past the copied block: DE = address
        // + size, NOT the address its header comment (:126) promises.
        // Measured: address $A000, size 16 enters with DE=$A010.
        const uint16_t addr = header_.cli_buffer_addr;
        const uint16_t size = header_.cli_buffer_size;
        r.de = (addr != 0 && size != 0) ? static_cast<uint16_t>(addr + size) : addr;
        // IX = HL of the last ESXDOS macro call (`push hl : pop ix`,
        // nexload2.asm:227): with file_handle 0 that is the F_CLOSE of
        // the `call fclose` at :395 (:1074), with HL = FILEHANDLERET = 0
        // (:391); otherwise the last bank's F_READ (every bank is read at
        // $C000, :1002-1004); with no bank, the V1.3 position check's
        // F_SEEK (:337-341, HL=1).
        bool any_bank = false;
        for (int b = 0; b < 112; ++b) any_bank = any_bank || header_.banks[b];
        r.ix = header_.file_handle == 0 ? 0x0000 : (any_bank ? 0xC000 : 0x0001);
    } else {
        // nexload.asm:537-545 — the bank loop pushes AF with A = slot
        // index and F = the flags of `cp 112`, and pops it into DE: the
        // last pass leaves D=111 ($6F), E=$A3 (S,5,N,C of 111-112).
        // progress (:616-621) replaces E with the loading-bar colour when
        // the bar is on, and the start delay's rasterWait (:575-577,
        // :623-631) counts E down to 0.
        const uint8_t e = header_.start_delay != 0 ? 0x00
                        : header_.loading_bar     ? header_.loading_bar_colour
                                                  : 0xA3;
        r.de = static_cast<uint16_t>(0x6F00 | e);
        // IX = the target of the last fread (:647-651 `push ix : pop hl`
        // leaves IX alone): the header at $C000 (:288), then — in load
        // order — the palette at $C200 (:426-428: any screen but one with
        // the ULA/HiRes/HiColour bits or NOPAL), Layer 2 at $C000 (:441),
        // ULA at $4000 (:457), LoRes/HiRes/HiColour ending at $6000
        // (:474, :490, :507), then the banks: 5 at $4000, 2 at $8000,
        // every other at $C000 (:520-539; loaded 5, 2, 0, 1, 3, 4, 6, 7,
        // 8...).
        const uint8_t sf = header_.screen_flags;
        uint16_t ix = 0xC000;
        if (sf != 0) {
            if ((sf & 0x80) == 0 && (sf & 0x1A) == 0) ix = 0xC200;
            if (sf & 0x01) ix = 0xC000;
            if (sf & 0x02) ix = 0x4000;
            if (sf & 0x1C) ix = 0x6000;   // LoRes, HiRes, HiColour
        }
        for (int d = 0; d < kTotalBankSlots; ++d) {
            const int bank = kBankOrder[d];
            if (bank < 112 && header_.banks[bank])
                ix = bank == 5 ? 0x4000 : bank == 2 ? 0x8000 : 0xC000;
        }
        r.ix = ix;
    }

    // Slots 2-5 are what both loaders' prologue sets (bank 5 at $4000, bank 2
    // at $8000); 0/1 are ROM; 6/7 the entry bank (uint8_t arithmetic).
    st.slot_pages = {0xFF, 0xFF, 5 * 2, 5 * 2 + 1, 2 * 2, 2 * 2 + 1,
                     static_cast<uint8_t>(header_.entry_bank * 2),
                     static_cast<uint8_t>(header_.entry_bank * 2 + 1)};
    return st;
}

bool NexLoader::apply(Emulator& emu) const
{
    if (!loaded_) {
        Log::emulator()->error("NEX: apply() called without successful load()");
        return false;
    }

    const NexEntryState entry = entry_state();

    // Validate ram_required (NEX V1.1+ field at header offset 8) against the
    // installed Ram size. tbblue's official nexload aborts when ram_required
    // exceeds installed RAM. jnext's previous behaviour was a silent proceed
    // → corrupted bank loads on under-installed RAM. (G155)
    if (!ram_required_fits(header_.ram_required, emu.ram().size())) {
        Log::emulator()->error(
            "NEX: ram_required={} ({} KB) exceeds installed RAM ({} KB); aborting load",
            header_.ram_required, ram_required_kb(header_.ram_required),
            emu.ram().size() / 1024);
        return false;
    }

    Mmu& mmu = emu.mmu();
    Z80Cpu& cpu = emu.cpu();

    size_t offset = 0;  // current read position in file_data_

    // ---------------------------------------------------------------
    // 1. NextREG initialization (replicates official nexload.asm)
    //
    // The official NextZXOS NEX loader sets up a standard machine
    // state before launching the program. We replicate the key
    // register writes here. Source: nexload.asm from tbblue gitlab.
    //
    // ORDER MATTERS, and it is nexload.asm's: this whole reset block
    // runs FIRST (nexload.asm:323-409, gated by DONTRESETNEXTREGS at :323
    // and falling through to the `.dontresetregs` label at :422),
    // and only then does the loading-screen block run (:424-511). The
    // screen block therefore has the LAST word on NR 0x15, NR 0x43 and
    // the ULA palette. jnext used to run them the other way round, which
    // silently clobbered a LoRes screen's NR 0x15 bit 7 (LoRes enable)
    // and one entry of its ULA palette (issue #156).
    //
    // HEADER_DONTRESETNEXTREGS (offset 134) gates only PART of this
    // (GH #166). nexload.asm:323 tests the flag and, when it is
    // non-zero, jumps straight to the `.dontresetregs` label at :422 —
    // so the RESET BLOCK it skips is exactly :324-:408 ("Reset All
    // registers" … NEXTREG_nn MMU_REGISTER_1,255).
    //
    // Four NR writes below have their oracle ABOVE that gate, in
    // nexload.asm's unconditional prologue at :266-:274, and therefore
    // happen regardless of the flag — for every NEX THAT LOADER LOADS:
    //
    //   :266  NEXTREG_nn 66,15                   → NR 0x42 = 0x0F
    //   :267  NEXTREG_nn PALETTE_CONTROL,0       → NR 0x43 = 0x00
    //   :269  NEXTREG_nn PALETTE_INDEX,$18       → NR 0x40 = 0x18
    //   :270  NEXTREG_nn PALETTE_VALUE,$e3       → NR 0x41 = 0xE3
    //   :274  NEXTREG_nn SPRITE_CONTROL,SLU+VIS  → NR 0x15 = 0x01
    //
    // (NR 0x42, 0x43 and 0x15 are written a second time INSIDE the
    // gated block, at :395, :394 and :370 — but the prologue copy is
    // unconditional, so the net effect of both is unconditional.)
    //
    // WHICH LOADER LOADS THE FILE DECIDES (GH #171, extending the same
    // reasoning GH #166 applied to NR 0x07): a V1.3 file can only be
    // parsed by nexload2.asm, and nexload2 has NO unconditional prologue
    // at all. Everything it sets up lives in `setupBeforeBlockLoading`,
    // BELOW the `ret nz` at :781-783 that :777 exempts NR 0x07 — and
    // only NR 0x07 — from. So on the V1.3 path these four registers are
    // preserve-gated too, with their own oracle:
    //
    //   NR 0x15  nexload2.asm:886-:888  nextRegResetData, $12 +3 → 0x01
    //   NR 0x42  nexload2.asm:907-:908  nextRegResetData, $42    → 0x0F
    //   NR 0x43  nexload2.asm:847       ends at 0 (ULA first palette)
    //
    // The ULA palette 0x18 pair at :269-:270 is different in kind: it has
    // NO nexload2 oracle on EITHER branch, so it is nexload.asm-only.
    // See the pal[0x18] note at the write itself.
    //
    // The gate is applied WITHOUT reordering any write: the always-run
    // ones keep their position and the rest are wrapped in place, so
    // the block still runs BEFORE the screen ingest, as the NEXORD
    // rows require.
    //
    // NOT modelled either way (pre-existing, unrelated to the gate):
    // nexload.asm's :397-:403 DefaultPalette / 256-entry palette sweeps
    // and its :406-:407 NR 0x50/0x51 writes.
    // ---------------------------------------------------------------

    auto& nr = emu.nextreg();

    // nexload.asm:323 — `or a : jp nz,.dontresetregs`.
    const bool reset_nextregs = (header_.preserve_regs == 0);

    // True when nexload.asm's unconditional :266-:274 prologue applies at
    // all, i.e. when the file is one nexload.asm can parse (<= V1.2).
    // A V1.3 file is nexload2's, and nexload2 has no prologue (GH #171).
    const bool nexload_prologue = !is_v13();

    // ---------------------------------------------------------------
    // MMU — the Spectrum-compatible memory map the entry code runs in.
    //
    // BOTH loaders establish it explicitly, and jnext did not model it at all:
    // it relied on `Emulator::init()`'s reset defaults happening to hold
    // bank 5 at $4000 and bank 2 at $8000. They do — on a machine init()
    // assembled. They do NOT on a machine NextZXOS has been running in
    // (GH #234): a warm-started load measured MMU3 = page 17 (Layer 2's
    // bank 8, which NextZXOS's welcome screen had paged in), so every write
    // a program made to $6000-$7FFF landed in the wrong bank. Symptom:
    // tilemap-demo, stencil-demo and odemo rendered a BLACK frame, and
    // lores-demo lost the bottom half of its picture — the half that lives
    // in bank 5's second 8 KB.
    //
    // The oracles, and they disagree about the GATE exactly as they do for
    // NR 0x07/0x15/0x42/0x43 (GH #166/#171):
    //
    //   nexload.asm:280-284 — UNCONDITIONAL prologue, above the
    //     DONTRESETNEXTREGS gate at :323:
    //       ld a,5*2 : NEXTREG_A MMU_REGISTER_2
    //       inc a    : NEXTREG_A MMU_REGISTER_3
    //       ld a,2*2 : NEXTREG_A MMU_REGISTER_4
    //       inc a    : NEXTREG_A MMU_REGISTER_5
    //     with its own comment saying why it is defensive: "warning if this
    //     16K bank isn't 5 on loading this then it will crash on testing but
    //     5 is default so should be ok".
    //   nexload.asm:406-407 — MMU0/1 := 255 (ROM), INSIDE the gated block.
    //   nexload2.asm:913-918 — the `nextRegResetData` table, inside its own
    //     PRESERVENEXTREG gate, sets all eight at once:
    //       db MMU0_NR50, 8
    //       db $FF, $FF, 10, 11, 4, 5, 0, 1
    //
    // So MMU2-5 follow `nexload_prologue || reset_nextregs` (always for
    // <= V1.2, gated for V1.3) and MMU0/1 follow `reset_nextregs` (gated in
    // both loaders).
    //
    // MMU6/7 are DELIBERATELY NOT modelled although both tables set them to
    // 0,1. Step 6 below overwrites them with the entry bank on every path,
    // and the only path that ever reads the pre-entry value back is the
    // load-only one (header PC = 0), which restores what it found — on
    // hardware `.returnToBasicTidy` restores BANKM ($5B5C), i.e. the OS's own
    // $C000 bank, which under a warm start is exactly what was found. Writing
    // 0,1 here would replace that with the loader's scratch value and make
    // the load-only path LESS faithful, not more.
    if (nexload_prologue || reset_nextregs) {
        nr.write(0x52, entry.slot_pages[2]);   // $4000-$5FFF = bank 5 low
        nr.write(0x53, entry.slot_pages[3]);   // $6000-$7FFF = bank 5 high
        nr.write(0x54, entry.slot_pages[4]);   // $8000-$9FFF = bank 2 low
        nr.write(0x55, entry.slot_pages[5]);   // $A000-$BFFF = bank 2 high
    }
    if (reset_nextregs) {
        nr.write(0x50, entry.slot_pages[0]);   // $0000-$1FFF = ROM
        nr.write(0x51, entry.slot_pages[1]);   // $2000-$3FFF = ROM
    }

    if (reset_nextregs) {
        // tbblue nexload.asm bundle (Task 3) — six NR writes the official
        // nexload.asm performs that we previously omitted. Source:
        // /tbblue/src/asm/nexload/nexload.asm:326-365.
        //
        // Stop copper before reset:
        nr.write(0x62, 0x00);   // copper-control HI byte: stop
        nr.write(0x61, 0x00);   // copper-control LO byte: stop
        // Peripherals 2 and 3 are read-modify-write in both loaders, with
        // different masks, so each follows its own loader (measured under
        // NextZXOS for both: the result is the formula applied to the value
        // found, and after load_nex()'s init() that is NR 0x06=$A0, NR 0x08=$90
        // — bit 7 "not locked", bit 4 the internal speaker's hard-reset 1).
        const uint8_t nr06 = nr.read(0x06);
        const uint8_t nr08 = nr.read(0x08);
        if (is_v13()) {
            // nexload2.asm:793-794 `or %00001001 : and %10101101`.
            nr.write(0x06, static_cast<uint8_t>((nr06 | 0x09) & 0xAD));
            // nexload2.asm:798-799 `or %11011110 : and %11111110` — keeps only
            // bit 5 (ABC/ACB stereo) and forces the internal speaker on.
            nr.write(0x08, static_cast<uint8_t>((nr08 | 0xDE) & 0xFE));
        } else {
            // nexload.asm:333-347 — res 4 (DivMMC NMI), set 3 (Multiface NMI);
            // the AY-hold write in between (:345) is restored at :347.
            nr.write(0x06, static_cast<uint8_t>((nr06 & ~0x10) | 0x08));
            // nexload.asm:351-361 — set 7,6,3,2,1, res 5,0; bit 4, the internal
            // speaker, is "a user preference setting, not a game setting"
            // (its v17 changelog) and is kept.
            nr.write(0x08, static_cast<uint8_t>((nr08 & 0x10) | 0xCE));
        }
    }

    // Turbo 28 MHz (matches tbblue nexload — assumes loader-issued
    // turbo is honoured by the CPU model; vblank-flush fix in commit
    // 346b53b is the prerequisite that prevents tilemap_demo from
    // black-screening at this speed).
    //
    // THE TWO LOADERS DISAGREE ON THIS ONE REGISTER, so it follows the
    // loader that would really handle the file (GH #166):
    //   - <= V1.2 is loaded by nexload.asm, which sets 14 MHz first thing,
    //     unconditionally (`Set14mhz`, :260), and 28 MHz at :365, INSIDE the
    //     gated block → 28 MHz, or 14 MHz with DONTRESETNEXTREGS set
    //     (measured: NR 0x07 reads $22 at entry with the flag set).
    //   - V1.3 can only be loaded by nexload2.asm (the distro loader
    //     cannot parse it), and there the write is at :777, ABOVE the
    //     PRESERVENEXTREG early-return at :781-783, whose own comment
    //     says it: "next regs should be preserved, only 28MHz is set,
    //     keep others" → unconditional.
    nr.write(0x07, (reset_nextregs || is_v13()) ? 0x03 : 0x02);

    // ULANext format: 0x0F (allow flashing). Overrides Emulator init's
    // 0x07 — nexload.asm:266 writes this ABOVE the DONTRESETNEXTREGS gate
    // (repeated inside it at :395), so every <= V1.2 load gets it; on the
    // V1.3 path the only oracle is nexload2.asm:907-:908, INSIDE its gate.
    if (reset_nextregs || nexload_prologue) {
        nr.write(0x42, 0x0F);
    }

    // Sprite/layer system: sprites visible, SLU priority.
    // nexload.asm:274 — ABOVE the gate (repeated inside it at :370); on the
    // V1.3 path the only oracle is nexload2.asm:886-:888 (nextRegResetData
    // sets ten registers from $12, the fourth being $15), INSIDE its gate.
    if (reset_nextregs || nexload_prologue) {
        nr.write(0x15, 0x01);
    }

    if (reset_nextregs) {
        // Transparency: global colour = 0xE3, fallback = 0x00
        nr.write(0x14, 0xE3);
        nr.write(0x4A, 0x00);

        // Sprite transparency index = 0xE3
        nr.write(0x4B, 0xE3);

        // Layer 2 active bank = 9, shadow bank = 12
        nr.write(0x12, 0x09);
        nr.write(0x13, 0x0C);

        // Reset all clip window indices
        nr.write(0x1C, 0x0F);

        // Layer 2 clip: 0, 255, 0, 191 — both loaders (nexload.asm:373-376,
        // :389 `NEXTREG_nn 24,191`; nexload2.asm nextRegResetData's Y2 row
        // `191, 191, 191, 255`), the VHDL reset value too. Measured under
        // NextZXOS: Layer 2 and sprite Y2 read 191 at entry. (jnext used to
        // write 255 here, which a 320x256 program got away with; on hardware
        // it is clipped below row 191 unless it sets NR 0x18 itself.)
        nr.write(0x18, 0x00); nr.write(0x18, 0xFF);
        nr.write(0x18, 0x00); nr.write(0x18, 0xBF);
        // Sprite clip: 0, 255, 0, 191 (nexload.asm:377-380, :390; same row)
        nr.write(0x19, 0x00); nr.write(0x19, 0xFF);
        nr.write(0x19, 0x00); nr.write(0x19, 0xBF);
        // ULA clip: 0, 255, 0, 191
        nr.write(0x1A, 0x00); nr.write(0x1A, 0xFF);
        nr.write(0x1A, 0x00); nr.write(0x1A, 0xBF);
        // Tilemap clip: 0, 159, 0, 255
        nr.write(0x1B, 0x00); nr.write(0x1B, 0x9F);
        nr.write(0x1B, 0x00); nr.write(0x1B, 0xFF);

        // Layer 2 scroll = 0,0
        nr.write(0x16, 0x00);
        nr.write(0x17, 0x00);
    }

    // Palette control: select the ULA first palette (bits 6:4 = 000). Bit 7
    // is DISABLE auto-increment-on-write (src/video/palette.h:69), so a zero
    // here leaves auto-increment ENABLED — which is what both loaders want,
    // since each then walks a palette with repeated NR 0x41/0x44 writes.
    // nexload.asm:267-268 — ABOVE the gate (repeated inside it at :394);
    // on the V1.3 path the only oracle is nexload2.asm:847, which leaves
    // NR 0x43 at 0 at the END of the palette resets, INSIDE its gate.
    if (reset_nextregs || nexload_prologue) {
        nr.write(0x43, 0x00);
    }

    // ULA palette entry 24 (border ink 0) = 0xE3 (standard transparent).
    // nexload.asm:269-270 — ABOVE the gate, and written nowhere else in
    // THAT loader. It is nexload.asm-only, so it follows the loader, not
    // the flag: nexload2 never writes 0xE3 at ULA index 0x18 on either of
    // its branches, so a V1.3 file must not get it at all (GH #171).
    //
    // The DefaultPalette-sweep interaction GH #171 asks about, branch by
    // branch, because it decides the shape of this gate. Every branch
    // names the row that backs it, and the one row that records jnext's
    // value rather than hardware's says so:
    //
    //  - <= V1.2, flag SET: the write stands on real hardware (the sweep
    //    is inside the block the flag skips). jnext matches exactly.
    //    Row NEXPR-ALWAYS-04.
    //  - <= V1.2, flag CLEAR: nexload.asm:396-:399 repaints all 256 ULA
    //    entries with the 16-entry DefaultPalette, so entry 0x18 ends at
    //    DefaultPalette[0x18 % 16] = DefaultPalette[8] = 0x00
    //    (nexload.asm:730), NOT 0xE3. jnext models no sweep and so leaves
    //    0xE3 — a pre-existing divergence of the UNMODELLED SWEEP, not of
    //    this gate. UNCHANGED here, and NEXPR-ALWAYS-08 pins the diverging
    //    value: that row records what jnext does, not what hardware does.
    //  - V1.3, PRESERVENEXTREG set: nexload2 returns at :783 before
    //    touching any palette, so the entry must survive untouched.
    //    Row NEXPR-V13-07.
    //  - V1.3, PRESERVENEXTREG clear: nexload2 repaints all 256 ULA
    //    entries with ulaClassicPalette (nexload2.asm:832-:836, data
    //    :930-:933), whose entry 8 is $00 — it never writes 0xE3 there.
    //    jnext models no sweep here either, and does not need to at this
    //    entry: $00 is already what PaletteManager::reset() seeds ULA
    //    0x18 with (palette.cpp kDefaultUlaRrrgggbb[8], bright black), and
    //    Emulator::load_nex() re-runs init() before apply(). So leaving
    //    the entry alone lands on the oracle's value for a machine whose
    //    guest has not repainted it. Row NEXPR-V13R-03.
    //
    // Hence the loader term alone: 0xE3 at ULA index 0x18 has no nexload2
    // oracle on EITHER V1.3 branch, and both of those branches are pinned.
    if (nexload_prologue) {
        nr.write(0x40, 0x18);
        nr.write(0x41, 0xE3);
    }

    if (reset_nextregs) {
        // Reset palette index to 0 (programs assume this after NEX load).
        // Its oracle is inside the gated block in BOTH loaders: the index
        // is left at 0 by nexload.asm:396 + the :411 `.pa` sweeps, and by
        // nexload2.asm:832 + its wrapping palette loops. Skipping the
        // block leaves the index where :269-:270 put it on the <= V1.2
        // path, and untouched on the V1.3 one — as on hardware for each.
        nr.write(0x40, 0x00);

        if (nexload_prologue) {
            // nexload.asm's reset block selects each palette in turn to sweep
            // it and leaves the LAST one selected: `NEXTREG_nn 67,32`, the
            // sprite first palette (:402). A palette block, if the file has
            // one, sets NR 0x43 again in step 2. (nexload2 ends at 0, :847.)
            // Measured: NR 0x43 reads $20 at entry.
            nr.write(0x43, 0x20);
        } else {
            // nexload2.asm:924-925 (nextRegResetData) zeroes the tilemap
            // base and pattern addresses, whose reset values are $2C/$0C
            // (measured: both read 0 at entry). Every other register that
            // table sets already holds its value after load_nex()'s init()
            // (measured: no other NextREG differs), so only these two are
            // written. A tilemode loading screen sets them again in step 2.
            nr.write(0x6E, 0x00);
            nr.write(0x6F, 0x00);
        }
    }

    // What NextZXOS leaves that jnext does not reproduce. A probe NEX that
    // reads all 256 NextREGs at entry, under NextZXOS and under `--load`,
    // differs after this step only in registers neither loader writes:
    // firmware / config.ini settings (NR 0x02, 0x05, 0x0A, 0x11, 0x28, 0xB8,
    // 0xB9, 0xBB, 0xD8), NextZXOS's stackless-NMI enable (NR 0xC0 bit 3, for
    // its own NMI handler, absent here), its 48K-ROM paging (NR 0x8E: ROM 3;
    // under `--load` the Next machine's only ROM is that same 48K ROM, in
    // slot 0), the user settings both loaders keep in NR 0x08 (bit 5 here;
    // bit 4 too for nexload.asm), and — with DONTRESETNEXTREGS set — whatever
    // NextZXOS had in the registers the flag keeps. jnext has no NextZXOS
    // behind a directly loaded program, so it leaves all of these at its own
    // reset values.

    Log::emulator()->debug("NEX: machine state initialized (nexload.asm compatible, "
                           "NextREG reset {})",
                           reset_nextregs ? "applied" : "skipped (DONTRESETNEXTREGS)");

    // ---------------------------------------------------------------
    // 2. Screen data
    // ---------------------------------------------------------------

    const uint8_t sf = header_.screen_flags;
    const bool    v13 = is_v13();
    // Header field 152 has TWO consumers in nexload2.asm, and they are gated
    // DIFFERENTLY. jnext applied one gate to both, which was wrong for the
    // second (GH #185).
    //
    // sf2 — the SCREEN BLOCK selector, gated on bit 6. The block dispatch
    // loop tests each definition's TRIGGER_BIT, not the flags-2 byte
    // (nexload2.asm:304-:311):
    //
    //   .screenBlocksLoop:
    //           add     hl,SCREEN_BLOCK_DEF
    //           ld      a,(nexHeader.LOADSCR)
    //           push    hl
    //           and     (hl)                    ; (hl) = TRIGGER_BIT
    //           call    nz,LoadScreenBlock
    //
    // and all three V1.3 definitions carry TRIGGER_BIT = EXT2 (:623-:625). So
    // with bit 6 clear the call never happens and LoadScreenBlock — the only
    // place field 152 picks a block (:628-:633) — is never reached. No data
    // block is sized or read, and none of the mode's NextREG writes fire.
    // A value other than the three known kinds matches no definition (and a
    // V1.0-V1.2 header is refused in load() when bit 6 is set), so no block runs.
    const uint8_t sf2 = (v13 && (sf & NexHeader::SCREEN_EXT2)) ? header_.screen_flags2
                                                               : NexHeader::SCREEN2_NONE;
    // sf2_raw — the PALETTE DESTINATION selector, NOT gated. LoadFilePalette
    // reads the byte with no bit-6 test at all (nexload2.asm:732), and
    // checkHeader (:544-:570) never sanitises it, so the raw file byte is
    // what selects NR 0x43 — reached from :296-:300 whenever
    // LOADSCR & (LAYER2|LORES|EXT2) is non-zero with NOPAL clear, i.e.
    // including headers with bit 6 clear. Used ONLY on the V1.3 branch of the
    // destination selector below; nexload.asm has no equivalent field (zero
    // references in all 778 of its lines), so the V1.0-V1.2 branch never
    // looks at it.
    const uint8_t sf2_raw = header_.screen_flags2;
    // The classic screen blocks nexload2 really ingests: none when field 152
    // is non-zero (nex_classic_blocks(), nexload2.asm:628-:632). The palette
    // block and its destination above still follow LOADSCR as written
    // (LoadFilePalette runs on the header bits alone, :296-:300).
    const uint8_t blk = nex_classic_blocks(sf, sf2_raw, v13);

    // The loaders' own screen clear, and nothing more. The old G16
    // pre-zero wrote all 16 KB of bank 5, which neither loader does: on a
    // warm start it wiped the NextZXOS system variables ($5B00-$5CBF) and
    // the rest of bank 5 that the recorded machine holds. What each loader
    // really writes, and the border with it:
    //
    //   V1.0-V1.2, nexload.asm:319-320, above the DONTRESETNEXTREGS gate
    //   (:323), so on every load:
    //       xor a:out (254),a
    //       ld hl,$5800:ld de,$5801:ld bc,$2ff:ld (hl),0:ldir
    //     = border 0 and the attributes $5800-$5AFF set to 0. Pixels and
    //     $5B00-$7FFF are not touched.
    //   V1.3, nexload2.asm clsWithBordercol (:1114-:1126), reached from
    //   setupBeforeBlockLoading (:828) only AFTER the `ret nz` of
    //   PRESERVENEXTREG (:781-:783):
    //       out ($FE),BORDERCOL ; $4000-$57FF = 0 ; $5800-$5AFF = BORDERCOL*8
    //     A file with PRESERVENEXTREG set gets no clear at all.
    //
    // Bank 5 is MMU pages 10/11; write_to_ram() reaches it through the
    // temp slot, which routes to the bank-5 BRAM in Next mode.
    if (!v13) {
        emu.port().out(0x00FE, 0x00);                          // nexload.asm:319
        clear_bank5(mmu, 0x1800, 0x0300, 0x00);                // :320
    } else if (header_.preserve_regs == 0) {
        emu.port().out(0x00FE, header_.border_colour);         // nexload2.asm:1115-1116
        clear_bank5(mmu, 0x0000, 0x1800, 0x00);                // :1117-1122
        clear_bank5(mmu, 0x1800, 0x0300,                       // :1123-1126
                    static_cast<uint8_t>(header_.border_colour << 3));
    }

    // Seed the tilemap palette with the ULA classic palette.
    //
    // nexload2.asm calls setupBeforeBlockLoading ONCE, unconditionally, at
    // :293-294 — before it has even looked at which screen kind the file
    // declares. That routine resets the ULA classic palette and then
    // re-points NR 0x43 at the tilemap palette ($30) and writes the SAME
    // classic 16-colour table again (:830-836, "set ULA classic palette also
    // to tiles palette"), 16 times over to fill all 256 entries (:849-857,
    // `ld b,16` around a 16-entry table). So EVERY V1.3 load gets this, not
    // just the tilemode screens — a program that later switches to the
    // tilemap layer without loading its own palette finds the classic one,
    // whatever screen the file used.
    //
    // The one gate is PRESERVENEXTREG: setupBeforeBlockLoading returns early
    // at :781-783 (`ld a,(nexHeader.PRESERVENEXTREG): or a: ret nz`) before
    // reaching any of the palette resets, so a register-preserving load must
    // leave the tilemap palette alone.
    //
    // Without this a +128 (no-palette) tilemode NEX renders solid black: the
    // tilemap palette's power-on state really is all-zero (the FPGA's palette
    // dpram2 takes the default init_file_g, dpram2.vhd:44,:63-78, and has no
    // reset port), and unlike the ULA/Layer 2/Sprite palettes jnext does not
    // seed the tilemap one at reset. Routed through the real NextREG path so
    // it goes through the same write/auto-increment machinery the loader's
    // own `nextreg` writes would.
    //
    // Done BEFORE the palette-block ingest below, so a file that DOES carry a
    // palette overwrites all 256 entries and is unaffected — matching
    // nexload2, which likewise seeds first and loads the file palette after.
    if (v13 && header_.preserve_regs == 0) {
        // nexload2.asm:929-933 ulaClassicPalette, as NR 0x41 (8-bit
        // RRRGGGBB) values: the 8 normal then 8 bright Spectrum colours.
        static constexpr uint8_t kUlaClassicPalette[16] = {
            0x00, 0x02, 0xA0, 0xA2, 0x14, 0x16, 0xB4, 0xB6,
            0x00, 0x03, 0xE0, 0xE7, 0x1C, 0x1F, 0xFC, 0xFF,
        };
        nr.write(0x43, 0x30);   // tilemap first palette, auto-increment on
        nr.write(0x40, 0x00);   // index 0
        for (int rep = 0; rep < 16; ++rep) {
            for (uint8_t v : kUlaClassicPalette) nr.write(0x41, v);
        }
        // Put NR 0x43 back where setupBeforeBlockLoading leaves it. The $30
        // above is a WORKING value, not the end state: the routine goes on to
        // repaint the Layer 2 and Sprite palettes (:839-:842) and closes with
        //
        //   .resetSequentialPalLoop:
        //           nextreg PALETTE_VALUE_NR41,a
        //           inc     a
        //           jr      nz,.resetSequentialPalLoop
        //           nextreg PALETTE_CONTROL_NR43,a   ; NR43=ULA first palette
        //
        // (:843-:847) — the loop exits with A wrapped back to 0, so the final
        // write settles NR 0x43 at 0. nextRegResetData says the same thing a
        // second time at :907-:908 ($42/$43 <- $0F, 0). Those two sequential
        // 256-entry repaints are not modelled here (jnext's own reset already
        // seeds the Layer 2 and Sprite palettes), but their side effect on
        // NR 0x43 is observable and was being left at $30 (issue #173).
        nr.write(0x43, 0x00);
        Log::emulator()->debug("NEX: V1.3 - seeded tilemap palette with the ULA classic "
                               "palette (nexload2.asm:830-836), NR 0x43 back to 0 "
                               "(nexload2.asm:847)");
    }

    // Loading-screen palette (512 bytes) — carried by Layer 2 AND LoRes
    // screens unless NO_PAL is set (nexload.asm:426-427; see
    // nex_has_palette_block above for the file-size evidence, issue #156).
    //
    // The palette goes to a DIFFERENT destination depending on the screen
    // kind, and THE TWO LOADERS DISAGREE ON THE DESTINATION SELECTOR, so it
    // follows the loader that would really parse the file — the same
    // per-loader reasoning GH #166/#171 applied to the prologue registers,
    // here reaching an observable register (GH #179).
    //
    // nexload.asm:429-432 — the V1.0-V1.2 loader, two destinations:
    //
    //   ld a,(IsLoadingScr):and 4:jr z,.nlores
    //   NEXTREG_nn PALETTE_CONTROL_REGISTER,%00000001 : jr .nl2  ; LoRes
    // .nlores
    //   NEXTREG_nn PALETTE_CONTROL_REGISTER,%00010000            ; Layer 2
    //
    // i.e. a LoRes screen's palette is the ULA-first palette (bits 6:4 = 000)
    // because LoRes reads the ULA palette — but with bit 0 ALSO set, which is
    // "enable ULANext mode" (src/video/palette.h:69). Only a Layer 2 screen
    // gets the Layer2-first palette (bits 6:4 = 001).
    //
    // nexload2.asm:731-:741 — the V1.3 loader, three destinations, and NO
    // ULANext bit anywhere:
    //
    //   nextreg NR43,%0'011'000'0        ; tilemap first palette
    //   ld a,(nexHeader.LOADSCR2) : cp TILEMODE : jr z,.setPalette
    //   nextreg NR43,%0'001'000'0        ; Layer2 first palette
    //   or a : jr nz,.setPalette         ; L2 320x256 / 640x256
    //   ld a,(nexHeader.LOADSCR) : test LAYER2 : jr nz,.setPalette
    //   nextreg NR43,0                   ; ULA first palette (LoRes mode)
    //
    // Two differences from nexload.asm, both taken here:
    //   - the LoRes selector is plain 0, NOT 0x01: a V1.3 LoRes load does not
    //     enable ULANext (:741, the reported bug);
    //   - LAYER2 WINS over LORES (:738-:740, "L2+LoRes=fail"), where
    //     nexload.asm's `and 4` lets LORES win.
    if (nex_has_palette_block(sf, v13)) {
        if (offset + 512 > file_data_.size()) {
            Log::emulator()->error("NEX: truncated loading-screen palette data");
            return false;
        }
        constexpr uint8_t kLayer2First =
            static_cast<uint8_t>(static_cast<uint8_t>(PaletteId::LAYER2_FIRST) << 4);
        constexpr uint8_t kTilemapFirst = 0x30;
        // sf2_raw, NOT sf2: :732 reads field 152 with no bit-6 test, so a
        // header with bit 6 CLEAR and a non-zero byte at 152 still steers the
        // palette here — the one place the EXT2 gate must not apply (GH #185).
        // Reading it raw is also faithful for bytes outside 1..3, which load()
        // only validates when bit 6 is set: `cp 3` then `or a` sends any other
        // non-zero value to the Layer2-first palette, exactly as :733-:737 do.
        const bool tile_pal = (sf2_raw == NexHeader::SCREEN2_TILEMODE);

        uint8_t pal_ctrl;
        const char* pal_name;
        if (v13) {
            if (tile_pal) {                                  // :731-:734
                pal_ctrl = kTilemapFirst; pal_name = "Tilemap";
            } else if (sf2_raw != NexHeader::SCREEN2_NONE || // :735-:737
                       (sf & NexHeader::SCREEN_LAYER2)) {     // :738-:740
                pal_ctrl = kLayer2First;  pal_name = "Layer2";
            } else {                                          // :741
                pal_ctrl = 0x00;          pal_name = "LoRes/ULA";
            }
        } else {
            // nexload.asm:429-:432. Field 152 does not exist for this loader
            // at all (zero references in its 778 lines), so neither sf2 nor
            // sf2_raw is consulted and there is no tilemap branch here.
            if (sf & NexHeader::SCREEN_LORES) {
                pal_ctrl = 0x01;          pal_name = "LoRes/ULA+ULANext";
            } else {
                pal_ctrl = kLayer2First;  pal_name = "Layer2";
            }
        }
        Log::emulator()->debug("NEX: loading {} palette (512 bytes), NR 0x43 = {:#04x}",
                               pal_name, pal_ctrl);
        // nexload.asm:430 / :432, nexload2.asm:731 / :735 / :741 — NR 0x43
        // selects the write target.
        nr.write(0x43, pal_ctrl);
        auto& pal = emu.palette();
        pal.set_index(0);                        // nexload.asm:434 NR 0x40 = 0
        for (int i = 0; i < 256; ++i) {
            uint8_t lo = file_data_[offset + i * 2];
            uint8_t hi = file_data_[offset + i * 2 + 1];
            // nexload.asm:436-437 — two consecutive NR 0x44 writes per entry
            // (first = RRRGGGBB, second = 9th colour bit in bit 0).
            pal.write_9bit(lo);
            pal.write_9bit(hi & 0x01);
        }
        offset += 512;
    }

    // Layer 2 screen (48K = 256x192x8bpp, loaded into banks 9,10,11)
    if (blk & NexHeader::SCREEN_LAYER2) {
        constexpr size_t L2_SIZE = 49152;
        if (offset + L2_SIZE > file_data_.size()) {
            Log::emulator()->error("NEX: truncated Layer2 screen data");
            return false;
        }
        Log::emulator()->debug("NEX: loading Layer2 screen ({} bytes into banks 9,10,11)", L2_SIZE);
        // Banks 9,10,11 → pages 18..23: nexload.asm:100-103 (LAYER_2_PAGE_0/1/2 = 9/10/11)
        // + :441-443, nexload2.asm:147 + :618 (LAYER2_BANK*2). NR 0x12 = 9 is set above.
        write_to_ram(mmu, 18, 0, file_data_.data() + offset, L2_SIZE);
        offset += L2_SIZE;
        // nexload.asm:444-446 — make the freshly-loaded screen VISIBLE.
        //   ld bc,4667:ld a,2:out (c),a   ; port $123B bit 1 = Layer 2 on
        //   NEXTREG_nn 21,SLU+SPRITES_VISIBLE
        //   xor a:out (255),a             ; Timex mode 0
        set_loading_screen_display(emu, NexScreenKind::LAYER2, header_.hires_colour);
    }

    // ULA screen (6912 bytes → bank 5 offset 0 = page 10, offset 0)
    if (blk & NexHeader::SCREEN_ULA) {
        constexpr size_t ULA_SIZE = 6912;
        if (offset + ULA_SIZE > file_data_.size()) {
            Log::emulator()->error("NEX: truncated ULA screen data");
            return false;
        }
        Log::emulator()->debug("NEX: loading ULA screen ({} bytes into bank 5)", ULA_SIZE);
        write_to_ram(mmu, 10, 0, file_data_.data() + offset, ULA_SIZE);
        offset += ULA_SIZE;
        // nexload.asm:459-461 — Layer 2 off, SLU priority, Timex mode 0.
        set_loading_screen_display(emu, NexScreenKind::ULA, header_.hires_colour);
    }

    // LoRes screen (12288 bytes)
    if (blk & NexHeader::SCREEN_LORES) {
        constexpr size_t LORES_SIZE = 12288;
        if (offset + LORES_SIZE > file_data_.size()) {
            Log::emulator()->error("NEX: truncated LoRes screen data");
            return false;
        }
        Log::emulator()->debug("NEX: loading LoRes screen ({} bytes into bank 5)", LORES_SIZE);
        // Two 6144-byte halves at bank-5 0x0000 / 0x2000 (nexload.asm:472,:474).
        write_split_screen_block(mmu, file_data_.data() + offset);
        offset += LORES_SIZE;
        // nexload.asm:475-477 — NR 0x15 bit 7 (LoRes enable) + Timex mode 3.
        //   NEXTREG_nn 21,SLU+SPRITES_VISIBLE+LORES_ENABLE
        //   ld a,3:out (255),a
        set_loading_screen_display(emu, NexScreenKind::LORES, header_.hires_colour);
    }

    // HiRes screen (12288 bytes)
    if (blk & NexHeader::SCREEN_HIRES) {
        constexpr size_t HIRES_SIZE = 12288;
        if (offset + HIRES_SIZE > file_data_.size()) {
            Log::emulator()->error("NEX: truncated HiRes screen data");
            return false;
        }
        Log::emulator()->debug("NEX: loading HiRes screen ({} bytes into bank 5)", HIRES_SIZE);
        // Two 6144-byte halves at bank-5 0x0000 / 0x2000 (nexload.asm:488,:490).
        write_split_screen_block(mmu, file_data_.data() + offset);
        offset += HIRES_SIZE;
        // nexload.asm:491-493 — Timex hi-res mode 6, ink colour from the
        // header's HIRESCOL field: `ld a,(HIRESCOL):and %111000:or 6`.
        set_loading_screen_display(emu, NexScreenKind::HIRES, header_.hires_colour);
    }

    // HiColour screen (12288 bytes)
    if (blk & NexHeader::SCREEN_HICOLOUR) {
        constexpr size_t HICOL_SIZE = 12288;
        if (offset + HICOL_SIZE > file_data_.size()) {
            Log::emulator()->error("NEX: truncated HiColour screen data");
            return false;
        }
        Log::emulator()->debug("NEX: loading HiColour screen ({} bytes into bank 5)", HICOL_SIZE);
        // Two 6144-byte halves at bank-5 0x0000 / 0x2000 (nexload.asm:505,:507).
        write_split_screen_block(mmu, file_data_.data() + offset);
        offset += HICOL_SIZE;
        // nexload.asm:508-510 — Timex hi-colour mode 2.
        set_loading_screen_display(emu, NexScreenKind::HICOLOUR, header_.hires_colour);
    }

    // V1.3 big Layer 2 screens (320x256x8bpp / 640x256x4bpp), 81920 bytes.
    // nexload2.asm:623-624 loads 10 consecutive $2000 MMU pages starting at
    // LAYER2_BANK*2 = page 18, i.e. banks 9,10,11,12,13; the classic 256x192 screen starts at the same
    // page, it is just 6 pages long.
    if (sf2 == NexHeader::SCREEN2_L2_320x256 || sf2 == NexHeader::SCREEN2_L2_640x256) {
        const bool is320 = (sf2 == NexHeader::SCREEN2_L2_320x256);
        if (offset + L2_BIG_SIZE > file_data_.size()) {
            Log::emulator()->error("NEX: truncated Layer2 {} screen data",
                                   is320 ? "320x256" : "640x256");
            return false;
        }
        Log::emulator()->debug("NEX: loading Layer2 {} screen ({} bytes into banks 9-13)",
                               is320 ? "320x256" : "640x256", L2_BIG_SIZE);
        write_to_ram(mmu, 18, 0, file_data_.data() + offset, L2_BIG_SIZE);
        offset += L2_BIG_SIZE;

        // Make it visible (nexload2.asm:699-718). The Layer 2 clip window is
        // 0,159,0,255 — the X pair is in the 320-mode's own half-resolution
        // units, so 159 IS full width, not a narrower window (:708-715).
        nr.write(0x1C, 0x01);   // reset the Layer 2 clip-window index
        nr.write(0x18, 0x00);
        nr.write(0x18, 0x9F);   // 159
        nr.write(0x18, 0x00);
        nr.write(0x18, 0xFF);
        // NR 0x70 = resolution | palette offset, the offset being the
        // HiRes-colour byte's low nibble ("HiRes color value 0..15 is used as
        // L2 palette offset", :716-718).
        const uint8_t nr70 =
            static_cast<uint8_t>((header_.hires_colour & 0x0F) | (is320 ? 0x10 : 0x20));
        nr.write(0x70, nr70);
        nr.write(0x12, 9);      // LAYER2_BANK (:679)
        nr.write(0x69, 0x80);   // Layer 2 visible; NR69 is SET, not OR'd (:680-686)
        Log::emulator()->debug("NEX: V1.3 Layer2 {} screen shown (NR70={:#04x})",
                               is320 ? "320x256" : "640x256", nr70);
    } else if (sf2 == NexHeader::SCREEN2_TILEMODE) {
        // No data block of its own — the tilemap and tile definitions arrive
        // as ordinary bank 5 content (nexload2.asm:133). Only the four
        // configuration bytes are applied, in header order = NR 0x6B, 0x6C,
        // 0x6E, 0x6F (:688-697).
        nr.write(0x6B, header_.tilemode_cfg[0]);
        nr.write(0x6C, header_.tilemode_cfg[1]);
        nr.write(0x6E, header_.tilemode_cfg[2]);
        nr.write(0x6F, header_.tilemode_cfg[3]);
        nr.write(0x69, 0x00);
        Log::emulator()->debug("NEX: V1.3 tilemode screen shown (NR 6B={:#04x} 6C={:#04x} "
                               "6E={:#04x} 6F={:#04x})",
                               header_.tilemode_cfg[0], header_.tilemode_cfg[1],
                               header_.tilemode_cfg[2], header_.tilemode_cfg[3]);
    }

    // V1.3 copper code block: 2048 bytes immediately after the last screen
    // data block. nexload2.asm:755-768 streams every byte through NR 0x63
    // (which auto-increments the copper write address, left at 0 by the
    // NR 0x62/0x61 zero writes in the NextREG reset above) and then starts
    // the copper with control code %01 = reset CPC to 0 and run.
    if (v13 && header_.copper_flag) {
        if (offset + COPPER_BLOCK_SIZE > file_data_.size()) {
            Log::emulator()->error("NEX: truncated copper code block");
            return false;
        }
        const uint8_t* copper_block = file_data_.data() + offset;
        for (size_t i = 0; i < COPPER_BLOCK_SIZE; ++i) {
            nr.write(0x63, copper_block[i]);
        }
        nr.write(0x62, 0x40);
        offset += COPPER_BLOCK_SIZE;
        Log::emulator()->debug("NEX: V1.3 copper block loaded ({} bytes) and started",
                               COPPER_BLOCK_SIZE);
    }

    // Expansion bus (header offset 142): 0 = disable it by clearing the top
    // four bits of NR 0x80, 1 = leave it alone. Both loaders do it, whatever
    // the file's version and whatever DONTRESETNEXTREGS says: nexload2.asm:
    // 778-780 (then :936-948), and the distro nexload.asm:294-298, which
    // since its v14 reads offset 142 of every file it loads — so the zero a
    // V1.0-V1.2 file carries there DOES disable the bus (measured: NR 0x80
    // $F5 -> $05 for a V1.2 file with 0 there, left at $F5 with 1). Both skip
    // it on a core older than 3.00.05; jnext reports 3.02.03.
    if (header_.expansion_bus == 0) {
        const uint8_t nr80 = nr.read(0x80);
        nr.write(0x80, static_cast<uint8_t>(nr80 & 0x0F));
        Log::emulator()->debug("NEX: expansion bus disabled (NR80 {:#04x} -> {:#04x})",
                               nr80, nr80 & 0x0F);
    }

    // ---------------------------------------------------------------
    // 3. Bank data (16K each, in kBankOrder) + loading bar (G156)
    //
    // `d` is the bank-slot index nexload.asm calls `progress` with
    // (nexload.asm:534-545) — kBankOrder[d] is present-or-not, but the
    // mark is drawn on EVERY slot when loading_bar != 0, matching the
    // reference loader exactly (see nex_loader.h citations).
    // ---------------------------------------------------------------

    // load() resolved where bank data actually begins — normally right after
    // the blocks walked above, but a V1.3 header may state an offset past
    // block types this loader does not know (header field 144). Re-seat the
    // read cursor on it so any such gap is skipped rather than mis-read.
    if (bank_data_offset_ < 512 || bank_data_offset_ - 512 > file_data_.size()) {
        Log::emulator()->error("NEX: bank data offset {} is outside the loaded region",
                               bank_data_offset_);
        return false;
    }
    offset = static_cast<size_t>(bank_data_offset_ - 512);

    // The loading bar is drawn by the LOADER, and V1.3 files are not loaded
    // by the firmware nexload.asm that render_progress_mark() models — that
    // loader cannot parse V1.3 at all. ped7g's nexload2.asm draws a different
    // bar in a different place (nexload2.asm:489-509, BIGL2BARPOSY), which
    // jnext does not model. Drawing the tbblue one anyway would be actively
    // wrong: it scribbles into physical bank 11, which for the two big
    // Layer 2 screens is the MIDDLE OF THE VISIBLE PICTURE. So V1.3 gets no
    // bar rather than the wrong bar.
    const bool draw_loading_bar = header_.loading_bar && !v13;

    int banks_loaded = 0;
    for (size_t d = 0; d < static_cast<size_t>(kTotalBankSlots); ++d) {
        const int bank = kBankOrder[d];

        if (bank < 112 && header_.banks[bank]) {
            constexpr size_t BANK_SIZE = 16384;
            if (offset + BANK_SIZE > file_data_.size()) {
                Log::emulator()->error("NEX: truncated bank {} data (offset {} + {} > {})",
                                       bank, offset, BANK_SIZE, file_data_.size());
                return false;
            }

            // Bank N → 8K pages N*2 and N*2+1
            uint16_t page_lo = static_cast<uint16_t>(bank * 2);
            write_to_ram(mmu, page_lo, 0, file_data_.data() + offset, BANK_SIZE);

            Log::emulator()->debug("NEX: loaded bank {} (pages {}, {})", bank, page_lo, page_lo + 1);
            offset += BANK_SIZE;
            ++banks_loaded;
        }

        // nexload.asm draws the progress mark AFTER (any) bank data for
        // this slot has been loaded — including the case where `bank`
        // IS 11 itself (LAYER_2_PAGE_2), whose freshly-loaded tail bytes
        // get overwritten by its own mark. That is real firmware
        // behaviour, not a jnext bug; faithfully reproduced by ordering
        // this call after the bank-data write above.
        if (draw_loading_bar) {
            render_progress_mark(mmu, static_cast<uint8_t>(d), header_.loading_bar_colour);
        }
    }

    Log::emulator()->debug("NEX: loaded {} banks ({} KB)", banks_loaded, banks_loaded * 16);

    // G156 — total frames to hold the CPU idle before the loaded program
    // starts (inter-bank loading_delay total, gated on screen presence,
    // plus the unconditional start_delay). See nex_loader.h citations.
    {
        const bool screen_present = (sf != 0);
        // V1.3 is loaded by nexload2.asm, not nexload.asm, and that loader
        // charges the per-bank delay once per bank ACTUALLY LOADED and
        // without the screen-present gate. See boot_hold_frames_v13().
        const uint32_t hold_frames =
            v13 ? boot_hold_frames_v13(header_.start_delay,
                                       static_cast<size_t>(banks_loaded),
                                       header_.loading_delay)
                : boot_hold_frames(header_.start_delay, screen_present, header_.loading_delay);
        // GH #164 — a load-only file (header PC = 0) parks the CPU in step 8,
        // which pre-empts this hold permanently. Setting it would leave a
        // countdown ticking towards an entry that never happens; skip it so
        // the state says what is actually true.
        if (hold_frames > 0 && header_.pc != 0) {
            emu.set_boot_hold_frames(hold_frames);
            Log::emulator()->info(
                "NEX: holding CPU for {} frames before entry (loading_delay={} "
                "screen_present={} start_delay={} banks_loaded={} v13={})",
                hold_frames, header_.loading_delay, screen_present, header_.start_delay,
                banks_loaded, v13);
        }
    }

    // ---------------------------------------------------------------
    // 4. CPU setup
    //
    // GH #164 — a header PC of 0 is the NEX format's "load only, do not
    // execute" encoding, NOT an entry point of $0000. It is the launch
    // decision in both reference loaders, and is not version-specific:
    //
    //   nexload.asm:580-581
    //       ld hl,(PCReg):ld sp,(SPReg)
    //       ld a,h:or l:jr z,.returnToBasic
    //   nexload2.asm:408-413
    //       ld hl,(nexHeader.PC)
    //       ld a,h : or l : jr z,returnToBasic
    //       ld sp,(nexHeader.SP)
    //
    // Neither ever jumps to address 0. Note also that the header SP has NO
    // effect on this path: nexload.asm loads it one instruction before the
    // branch and `.returnToBasic` immediately replaces it with
    // `ld sp,(oldStack)` (nexload.asm:597-600), and nexload2.asm does not
    // load it at all (the `ld sp` is AFTER the branch) before its own
    // `ld sp,(oldStack)` (nexload2.asm:436-438). So this block — which
    // exists to establish the register state the loaded program starts
    // with — has nothing to establish and is skipped wholesale, leaving
    // the registers the load found.
    //
    // The REST of the load-only path (the $C000 remap and parking the CPU)
    // is in step 8, because that is where the oracle does it: both loaders
    // reach the launch decision only AFTER the entry bank is paged in and
    // the CLI buffer copied. Only the register write belongs here.
    //
    // THE ENTRY STATE. Both loaders end the same way: HL = PC, then `rst $20`
    // with SP already at the header SP (nexload.asm:580-590 `ld hl,(PCReg) :
    // ld sp,(SPReg) ... ld hl,(PCReg) : rst $20`; nexload2.asm:407-414). RST
    // $20 is the NextZXOS DivMMC ROM's (enNxtmmc.rom, the one on the SD
    // image): `inc sp : inc sp` drops the return address, then after a call
    // into NextZXOS `push hl : xor a : ld ($32FF),a : jp $1FF9`, whose `ret`
    // at $1FF9 pages the DivMMC ROM out and jumps to HL ($0020-$0025,
    // $0071-$0076). What reaches the program:
    //
    //   PC, HL   header PC           both loaders' `ld hl,(PC)`, then `ret`
    //   MEMPTR   header PC           set by that `ret`
    //   SP       header SP           the handler's `push hl` leaves PC in
    //                                the 2 bytes below SP: written by
    //                                Emulator::load_nex(), after the handle
    //   AF       $0044               the handler's `xor a` (A=0, Z and P/V):
    //                                it replaces the loaders' `ld a,h : or l`
    //   IFF1/2   0                   both loaders `di`, nothing re-enables
    //   BC       per loader          Emulator::load_nex(), after the file
    //                                handle is placed
    //   DE, IX   per loader          below: what each loader's own last
    //                                instructions leave (no F_READ / F_CLOSE
    //                                call changes them)
    //   IY, I, IM, AF' BC' DE' HL'   the environment: neither loader touches
    //                                them, so they are NextZXOS's at the
    //                                command line. Measured, see below.
    //
    // Measured by booting the distro SD image's NextZXOS in jnext and running
    // a probe NEX whose first instruction saves every register: IY=$5C3A,
    // I=$09, IM 1, AF'=$0149 BC'=$0B00 DE'=$369B HL'=$339B, identical for
    // `.nexload` and `.nexload2`, from the command line and from the Browser,
    // after PRINT, CLS or a prior `.nexload`, and for every header variant
    // tried. They are that NextZXOS release's values, not the format's: jnext
    // uses them because `--load` stands in for exactly that NextZXOS, and
    // IY=$5C3A is what the ROM's own IM 1 handler needs. R is left as it is.
    //
    // None of this depends on DONTRESETNEXTREGS (offset 134): that flag gates
    // NextREG writes only, and neither loader has a Z80-register-preserving
    // mode (measured: identical registers with the flag set).
    // ---------------------------------------------------------------

    if (!entry.has_entry) {
        Log::emulator()->debug(
            "NEX: PC=0 (load-only) - entry register state not established");
    } else {
        const NexEntryRegs& e = entry.regs;
        auto regs = cpu.get_registers();
        regs.PC     = e.pc;
        regs.HL     = e.hl;
        regs.MEMPTR = e.pc;
        regs.SP     = e.sp;
        regs.AF     = e.af;
        regs.IFF1   = 0;
        regs.IFF2   = 0;
        regs.IY     = e.iy;
        regs.I      = e.i;
        regs.IM     = e.im;
        regs.AF2    = e.af2;
        regs.BC2    = e.bc2;
        regs.DE2    = e.de2;
        regs.HL2    = e.hl2;
        regs.halted = false;
        regs.DE     = e.de;
        regs.IX     = e.ix;

        cpu.set_registers(regs);
        // The IM latch NR 0xC0 bits 2:1 read is fed by the IM instructions
        // the CPU executes, and none executed here.
        emu.im2().set_im_mode(1);
        Log::emulator()->debug("NEX: entry state PC=HL={:#06x} SP={:#06x} DE={:#06x} IX={:#06x}",
                               header_.pc, header_.sp, regs.DE, regs.IX);
    }

    // ---------------------------------------------------------------
    // 5. Border colour (via ULA port 0xFE)
    // ---------------------------------------------------------------

    // Both loaders write the raw header byte, and only when a loading
    // screen is shown. V1.0-V1.2: BorderCol is read and written only past
    // `or a:jp z,.skpbmp` on LOADSCR (nexload.asm:424-425, :512), so a file
    // with no screen keeps the border 0 set at :319. V1.3: LoadScreenBlock
    // writes BORDERCOL once per block that loads (nexload2.asm:634-635); a
    // block loads for a classic LOADSCR bit that survives the LOADSCR2 test
    // (`cp (hl) : ret nz`, :630-632, comes BEFORE the border write, so a
    // skipped classic block writes no border either: `blk`, not `sf`) or for
    // one of the three EXT2 kinds (:623-:625), the same decode the ingest
    // above uses. The preserve=0 border was already written by the clear.
    const bool v13_block = (blk & 0x1F) != 0 ||
        sf2 == NexHeader::SCREEN2_L2_320x256 ||
        sf2 == NexHeader::SCREEN2_L2_640x256 ||
        sf2 == NexHeader::SCREEN2_TILEMODE;
    if (v13 ? v13_block : sf != 0) {
        emu.port().out(0x00FE, header_.border_colour);
        Log::emulator()->debug("NEX: border colour set to {}", header_.border_colour);
    }

    // ---------------------------------------------------------------
    // 6. Map entry_bank to MMU slots 6+7 (0xC000-0xFFFF)
    // ---------------------------------------------------------------

    // GH #164 — what $C000 held before the entry bank displaced it. The
    // load-only path in step 8 puts it back, exactly as the oracle does.
    const uint8_t pre_entry_slot6 = mmu.get_page(6);
    const uint8_t pre_entry_slot7 = mmu.get_page(7);

    const uint8_t page_slot6 = entry.slot_pages[6];
    const uint8_t page_slot7 = entry.slot_pages[7];
    mmu.set_page(6, page_slot6);
    mmu.set_page(7, page_slot7);
    Log::emulator()->debug("NEX: entry_bank {} mapped to slots 6,7 (pages {}, {})",
                          header_.entry_bank, page_slot6, page_slot7);

    // ---------------------------------------------------------------
    // 7. V1.3 CLI buffer (header offsets 148/150)
    //
    // "when address and size are provided, the original argument line passed
    // to NEX loader will be copied to defined buffer ... and register DE is
    // set to the buffer address". nexload2.asm:376-389 does this AFTER the
    // entry bank is paged in, which is why it lives here at the end. (What it
    // really leaves in DE is address + size — see step 4, which sets DE.)
    //
    // The line jnext delivers comes from --nex-args (GH #172); with no such
    // option it is the empty line, which is what every V1.3 file got before.
    //
    // WHAT the line contains is the one place jnext cannot be literal. The
    // oracle's line is the dot command's own tail (nexload2.asm:246 `ld
    // (start.HL),hl ; remember pointer to original argument data`, copied at
    // :319-323 before any parsing), so it still begins with the NEX filename
    // the user typed. jnext has no command tail at all — no NextZXOS, no
    // `.nexload2`, and `--load` is not a BASIC line — so there is nothing to
    // quote from. `--nex-args` is therefore the WHOLE line, verbatim: what the
    // user writes is what the guest reads at DE. A program that wants a
    // filename first can be given one (`--nex-args "game.nex 2"`); inventing
    // one here would put bytes in the buffer the user never asked for.
    //
    // TERMINATION is the oracle's, and it is asymmetric. nexload2.asm:379-388
    // does `ld bc,(nexHeader.CLIBUFFERSIZE)` + `ldir` — a fixed-length copy of
    // the whole declared size — and the header field's own comment spells out
    // what that means for the string inside it (nexload2.asm:125):
    //
    //   CLIBUFFERSIZE   DW      0       ; buffer size - the string is
    //                                     zero/enter/colon terminated if
    //                                     smaller, else truncated (no terminator)
    //
    // So: a line SHORTER than the buffer arrives terminated (jnext writes the
    // zero form of the three the spec allows); a line that fills or overflows
    // it arrives truncated to exactly `size` bytes with NO terminator. A
    // caller that reads the full declared size therefore sees the same bytes
    // the real loader would give it, and truncation never costs a data byte to
    // make room for a terminator the oracle does not write.
    //
    // Only the bytes of the line (plus its terminator) are written. The oracle
    // copies the full `size` bytes from its own 2 KB innerBuffer, so what
    // follows a short line there is whatever trailed the command line in
    // bank 5 — indeterminate content jnext cannot reproduce and no program can
    // rely on. Leaving the tail alone keeps the load-only path's "leave RAM as
    // the file left it" property intact past the terminator.
    // ---------------------------------------------------------------

    const std::string& cli_args = emu.config().nex_cli_args;

    if (v13 && header_.cli_buffer_addr != 0 && header_.cli_buffer_size != 0) {
        // The spec caps the buffer at 2048 bytes; honour that cap rather
        // than trusting an over-large header value.
        constexpr uint16_t CLI_BUFFER_MAX = 2048;
        uint16_t size = header_.cli_buffer_size;
        if (size > CLI_BUFFER_MAX) {
            Log::emulator()->warn("NEX: V1.3 cli_buffer_size={} exceeds the 2048-byte maximum; "
                                  "clamping", size);
            size = CLI_BUFFER_MAX;
        }

        const bool truncated = cli_args.size() >= size;
        const size_t copied  = truncated ? size : cli_args.size();
        for (size_t i = 0; i < copied; ++i) {
            mmu.write(static_cast<uint16_t>(header_.cli_buffer_addr + i),
                      static_cast<uint8_t>(cli_args[i]));
        }
        if (!truncated) {
            mmu.write(static_cast<uint16_t>(header_.cli_buffer_addr + copied), 0x00);
        }

        if (truncated) {
            Log::emulator()->warn("NEX: --nex-args is {} bytes but the V1.3 CLI buffer at {:#06x} "
                                  "holds {}; truncated to {} bytes with no terminator, as the "
                                  "reference loader does",
                                  cli_args.size(), header_.cli_buffer_addr, size, copied);
        }
        Log::emulator()->info("NEX: V1.3 CLI buffer at {:#06x} ({} bytes); {} bytes of "
                              "argument line written{}",
                              header_.cli_buffer_addr, size, copied,
                              truncated ? "" : " + zero terminator");
    } else if (!cli_args.empty()) {
        // An argument line was supplied that cannot be delivered. Warn rather
        // than refuse the load: the file is otherwise perfectly runnable, and
        // failing it would turn a mistyped option into "the program is
        // broken". Warn rather than stay silent for the converse reason — a
        // program silently reading an empty line looks like a program bug.
        if (!v13) {
            Log::emulator()->warn("NEX: --nex-args ignored - only V1.3 declares a CLI buffer, and "
                                  "this file is '{}' (offsets 148/150 are reserved space there)",
                                  std::string(header_.version, 4));
        } else {
            Log::emulator()->warn("NEX: --nex-args ignored - this V1.3 file declares no CLI buffer "
                                  "(header address {:#06x}, size {})",
                                  header_.cli_buffer_addr, header_.cli_buffer_size);
        }
    }

    // ---------------------------------------------------------------
    // 8. GH #164 — load-only tidy-up (header PC = 0)
    //
    // This is where the oracle's `.returnToBasic` runs, and the position
    // is deliberate: BOTH loaders reach the launch decision only after the
    // entry bank is paged in and the CLI buffer copied (nexload.asm:555-558
    // then :580; nexload2.asm:376-377, :378-388 then :412). So steps 6 and
    // 7 above run for a load-only file exactly as for any other — the CLI
    // bytes in particular must land in the entry bank, which is only true
    // while it is still mapped. What the load-only path then does is undo
    // the $C000 mapping:
    //
    //   nexload.asm:602-604   .returnToBasicTidy — ld a,($5b5c):and 7 ...
    //                         NEXTREG_A MMU_REGISTER_6 / _7
    //   nexload2.asm:529-535  cleanupBeforeBasic — "map C000..FFFF region
    //                         back to BASIC bank", same BANKM read
    //
    // BANKM is the caller's own $C000 bank, so the net effect is "leave
    // $C000 as the loader found it". Under `--load` no OS ever ran to own
    // a BANKM, so what the loader found is what the reset left, captured
    // above as pre_entry_slot6/7.
    //
    // (Step 4 establishes no register on this path, so DE keeps the value the
    // load found; the oracle's DE here is whatever its tidy routine leaves,
    // and no program runs to read it.)
    //
    // Finally park the CPU. jnext's `--load` has no OS to return to: it
    // resets and applies the NEX before a single instruction runs, so the
    // only way to honour "keep the state the load produced" is to run
    // nothing at all. See Emulator::set_cpu_parked() for what that does
    // and does not claim. Without it, PC=0 entered the ROM reset vector
    // and cold-booted, destroying the load (measured: 16330 of
    // tmNoStart.nex's 16384 bank-2 bytes gone within 5 frames).
    // ---------------------------------------------------------------

    if (header_.pc == 0) {
        mmu.set_page(6, pre_entry_slot6);
        mmu.set_page(7, pre_entry_slot7);
        emu.set_cpu_parked(true);
        Log::emulator()->info(
            "NEX: header PC=0 - load-only file, not executing "
            "(nexload.asm:581 .returnToBasic); $C000 restored to pages {},{} and "
            "the CPU parked with the loaded state",
            pre_entry_slot6, pre_entry_slot7);
    }

    return true;
}
