#pragma once

#include "memory/mmu.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

class Emulator;

/// Parsed NEX file header (V1.0 / V1.1 / V1.2 / V1.3).
///
/// V1.3 is Ped7g's extension of the V1.2 layout, filling the reserved tail.
/// Spec: https://wiki.specnext.dev/Alternative_NEX_file_formats
/// Reference loader: ped7g/ZXSpectrumNextMisc `nexload2/nexload2.asm`
/// (the distro's own nexload.asm cannot load V1.3 at all).
struct NexHeader {
    char     magic[4];           // "Next"
    char     version[4];         // "V1.0", "V1.1", "V1.2", or "V1.3"
    // ram_required: NEX V1.1+ minimum-RAM hint at header offset 8.
    // Canonical spec (https://wiki.specnext.dev/NEX_file_format) defines
    // only values 0 = 768 KB and 1 = 1792 KB; value 2 = 2048 KB is in
    // working use (see KNOWN-FUNCTIONALITY-GAPS-AND-PLAN.md G155). Any
    // other value is treated as unknown by `NexLoader::ram_required_kb`.
    uint8_t  ram_required;
    uint8_t  num_banks;          // number of 16KB banks in file
    uint8_t  screen_flags;       // bit flags for screen data
    uint8_t  border_colour;      // 0-7
    uint16_t sp;                 // stack pointer
    uint16_t pc;                 // program counter (0 = don't execute)
    uint16_t extra_files;        // unused
    uint8_t  banks[112];         // banks[i]==1 means bank i is present
    uint8_t  loading_bar;        // 0=OFF, 1=ON
    uint8_t  loading_bar_colour;
    uint8_t  loading_delay;
    uint8_t  start_delay;
    uint8_t  preserve_regs;      // 0=reset, 1=preserve
    uint8_t  core_version[3];    // major, minor, subminor
    uint8_t  hires_colour;       // HiRes colour or L2 palette offset
    uint8_t  entry_bank;         // 16K bank mapped to 0xC000 at entry
    uint16_t file_handle;        // 0=close, 1..0x3FFF=handle in BC, >=0x4000=store handle there
    uint8_t  version_bcd;        // `version` packed as nexload.asm does: "V1.2" -> 0x12

    // ---- V1.3 additions (all zero / absent in V1.0-V1.2 files) ----------
    uint8_t  expansion_bus;      // 142: 0 = disable exp. bus (NR 0x80 top nibble := 0), 1 = leave alone
    uint8_t  checksum_flag;      // 143: 1 = CRC-32C present at offset 508
    uint32_t banks_offset;       // 144: file offset where the first bank's data starts
    uint16_t cli_buffer_addr;    // 148: buffer for the loader's argument line (0 = none)
    uint16_t cli_buffer_size;    // 150: buffer size, max 2048
    uint8_t  screen_flags2;      // 152: SCREEN2_* (EXT2 screen kind, bit 6); any non-zero value also skips the classic blocks (V1.3)
    uint8_t  copper_flag;        // 153: 1 = 2048-byte copper block follows the screen data
    uint8_t  tilemode_cfg[4];    // 154: NR 0x6B, 0x6C, 0x6E, 0x6F for the tilemode screen
    uint8_t  loading_bar_y;      // 158: loading-bar Y for the two big Layer 2 screens
    uint32_t crc32c;             // 508: optional CRC-32C, little-endian

    // Screen flag bit masks (header offset 10)
    static constexpr uint8_t SCREEN_LAYER2    = 0x01;
    static constexpr uint8_t SCREEN_ULA       = 0x02;
    static constexpr uint8_t SCREEN_LORES     = 0x04;
    static constexpr uint8_t SCREEN_HIRES     = 0x08;
    static constexpr uint8_t SCREEN_HICOLOUR  = 0x10;
    static constexpr uint8_t SCREEN_EXT2      = 0x40;  // V1.3: screen is described by screen_flags2
    static constexpr uint8_t SCREEN_NO_PAL    = 0x80;

    /// Every bit the format assigns a meaning to. Bit 5 (0x20) is the only
    /// unassigned one; a header that sets it declares a screen block whose
    /// size this loader cannot know, so load() refuses rather than guess.
    static constexpr uint8_t SCREEN_KNOWN_MASK =
        SCREEN_LAYER2 | SCREEN_ULA | SCREEN_LORES | SCREEN_HIRES |
        SCREEN_HICOLOUR | SCREEN_EXT2 | SCREEN_NO_PAL;

    // screen_flags2 (header offset 152) is an ENUMERATED value, not a bit
    // field, despite the spec's "flags 2" name (nexload2.asm:74-76).
    static constexpr uint8_t SCREEN2_NONE       = 0;
    static constexpr uint8_t SCREEN2_L2_320x256 = 1;  // 8bpp, [512B pal +] 81920B
    static constexpr uint8_t SCREEN2_L2_640x256 = 2;  // 4bpp, [512B pal +] 81920B
    static constexpr uint8_t SCREEN2_TILEMODE   = 3;  // [512B pal], tiles ride in bank 5
};

/// Outcome of the optional V1.3 CRC-32C check (header offset 143 / 508).
enum class NexChecksum {
    Absent,   ///< header declares no checksum
    Valid,    ///< declared and matched
    Invalid,  ///< declared and did NOT match
};

/// Highest NEX file-format version this loader understands, BCD-packed the
/// way nexload.asm packs it: "V1.2" -> 0x12. A file whose version exceeds
/// this is REFUSED by NexLoader::load() (nexload.asm:290-291; the reference
/// loader's own value is `LoaderVersion db $12` at nexload.asm:749).
///
/// Raised to 0x13 by issue #162, which decodes the V1.3 screen kinds
/// (LOADSCR bit 6 + the LOADSCR2 selector at offset 152). This constant must
/// only ever move in the SAME change that teaches nex_screen_bytes() the new
/// version's screen kinds — accepting a version whose layout the loader
/// cannot size mis-sizes the screen block and reads every bank from the
/// wrong offset, which is the failure issue #156 records.
///
/// Note jnext is deliberately AHEAD of the reference nexload.asm here, whose
/// own `LoaderVersion db $12` (nexload.asm:749) still refuses V1.3. That is
/// correct: V1.3 files are loaded on real hardware by ped7g's nexload2.asm,
/// a different loader, and jnext implements that format.
static constexpr uint8_t kNexLoaderVersionBcd = 0x13;

/// The core version jnext advertises through NR 0x01 (major.minor, BCD
/// 0x32 = 3.02) and NR 0x0E (subminor). Single source of truth lives in
/// `NextReg::reset()` — src/port/nextreg.cpp:226 sets regs_[0x01] = 0x32
/// and :293 sets regs_[0x0E] = 0x03. Mirrored here (not included) to keep
/// nex_loader.h free of the NextReg header; nex_loader_test pins the pair
/// against the live registers so the mirror cannot drift.
static constexpr uint8_t kJnextCoreMajor    = 3;
static constexpr uint8_t kJnextCoreMinor    = 2;
static constexpr uint8_t kJnextCoreSubminor = 3;

/// BCD-pack a NEX header version string the way nexload.asm:290 does:
///   major = (version[1] - '0') & 0x0F, placed in the high nibble
///   minor = version[3] & 0x0F,         placed in the low nibble
/// so "V1.2" -> 0x12 and "V9.9" -> 0x99. A malformed string packs to some
/// large value and is therefore refused, which is the safe direction.
inline uint8_t nex_version_bcd(const char version[4]) {
    const uint8_t major = static_cast<uint8_t>((version[1] - '0') & 0x0F);
    const uint8_t minor = static_cast<uint8_t>(version[3] & 0x0F);
    return static_cast<uint8_t>((major << 4) | minor);
}

/// GH #228 — NEX V1.3 is an EXPERIMENTAL format jnext does not officially
/// support. The user-facing entry points (`--load` and the GUI file dialog)
/// enforce V1.2 conformance: a header whose BCD-packed version exceeds 0x12
/// loads only behind an explicit opt-in (`--experimental-nex-v1.3`, or the
/// GUI's Proceed on its warning dialog). Returns true when this version_bcd
/// needs that opt-in.
///
/// Everything conforming to V1.2 (bcd <= 0x12, i.e. V1.0/V1.1/V1.2 and any
/// hypothetical lower version) passes unchanged. V1.3 needs the opt-in. A
/// malformed or unknown version string packs, via nex_version_bcd(), to some
/// value above 0x12 and is therefore ALSO gated — refuse-by-default is the
/// deliberate posture; note versions above V1.3 are refused by load() itself
/// regardless of the opt-in (kNexLoaderVersionBcd ceiling), so the opt-in
/// only ever admits exactly V1.3 among loadable files.
inline bool nex_version_needs_v13_optin(uint8_t version_bcd) {
    return version_bcd > 0x12;
}

/// True when the core version a NEX header requires is met by the version
/// jnext advertises. nexload.asm:314-316 compares major, then minor, then
/// subminor, and only demands an update when a field is strictly greater:
///   ld a,(CORE_MAJOR)   :cp l:jr z,.o1:jp nc,coreUpdate:jr .ok
///   ld a,(CORE_MINOR)   :cp h:jr z,.o2:jp nc,coreUpdate:jr .ok
///   ld a,(CORE_SUBMINOR):cp e:jr z,.ok :jp nc,coreUpdate
/// (`cp` sets NC when the header value >= the core value, so equal falls
/// through to the next field and greater fails.) NexLoader only WARNS on a
/// false result — see the call site for why.
inline bool nex_core_version_ok(uint8_t req_major, uint8_t req_minor, uint8_t req_subminor,
                                uint8_t major = kJnextCoreMajor,
                                uint8_t minor = kJnextCoreMinor,
                                uint8_t subminor = kJnextCoreSubminor) {
    if (req_major != major)       return req_major < major;
    if (req_minor != minor)       return req_minor < minor;
    return req_subminor <= subminor;
}

/// The NEX loading-screen kinds that nexload.asm makes visible after
/// ingesting their data (one `if` block each, nexload.asm:439-511).
enum class NexScreenKind : uint8_t { LAYER2, ULA, LORES, HIRES, HICOLOUR };

/// The three register/port writes that end every loading-screen block in
/// nexload.asm. Loading the pixels is only half the job — without these
/// the screen sits in RAM invisible, which is exactly what jnext did for
/// every non-ULA screen kind (issue #156: tmHiCol / tmHiRes / tmLoRes all
/// rendered black).
struct NexScreenDisplay {
    uint8_t port_123b;  ///< Layer 2 control port 0x123B (bit 1 = L2 visible)
    uint8_t nr_15;      ///< NR 0x15 sprite/layer control
    uint8_t port_ff;    ///< Timex video mode, port 0xFF
};

/// Oracle: tbblue/src/asm/nexload/nexload.asm — a FILE-FORMAT convention,
/// so the reference loader (not the VHDL) is the authority, exactly as for
/// the screen-block layout above. Relevant constants are nexload.asm:145
/// `LORES_ENABLE = %10000000` and the pair `GRAPHIC_PRIORITIES_SLU = 0` /
/// `GRAPHIC_SPRITES_VISIBLE = %1`, so `SLU + SPRITES_VISIBLE` = 0x01.
///
///   Layer 2  :444  ld bc,4667:ld a,2:out (c),a          ; $123B = 2
///            :445  NEXTREG_nn 21,SLU+SPRITES_VISIBLE    ; NR $15 = $01
///            :446  xor a:out (255),a                    ; port $FF = 0
///   ULA      :459  ld bc,4667:xor a:out (c),a           ; $123B = 0
///            :460  NEXTREG_nn 21,SLU+SPRITES_VISIBLE
///            :461  xor a:out (255),a
///   LoRes    :475  ld bc,4667:xor a:out (c),a
///            :476  NEXTREG_nn 21,SLU+SPRITES_VISIBLE+LORES_ENABLE ; $81
///            :477  ld a,3:out (255),a                   ; Timex mode 3
///   HiRes    :491  ld bc,4667:xor a:out (c),a
///            :492  NEXTREG_nn 21,SLU+SPRITES_VISIBLE
///            :493  ld a,(HIRESCOL):and %111000:or 6:out (255),a
///   HiColour :508  ld bc,4667:xor a:out (c),a
///            :509  NEXTREG_nn 21,SLU+SPRITES_VISIBLE
///            :510  ld a,2:out (255),a                   ; Timex mode 2
///
/// `hires_colour` is the NEX header's HIRESCOL byte (offset 138); it only
/// participates in the HiRes case, where port 0xFF bits 5:3 carry the
/// hi-res ink colour. Pure function so it is testable without an Emulator.
inline NexScreenDisplay nex_loading_screen_display(NexScreenKind kind, uint8_t hires_colour) {
    constexpr uint8_t SLU_SPRITES_VISIBLE = 0x01;  // SLU(0) + SPRITES_VISIBLE(1)
    constexpr uint8_t LORES_ENABLE        = 0x80;  // nexload.asm:145
    switch (kind) {
        case NexScreenKind::LAYER2:
            return {0x02, SLU_SPRITES_VISIBLE, 0x00};
        case NexScreenKind::ULA:
            return {0x00, SLU_SPRITES_VISIBLE, 0x00};
        case NexScreenKind::LORES:
            return {0x00, static_cast<uint8_t>(SLU_SPRITES_VISIBLE | LORES_ENABLE), 0x03};
        case NexScreenKind::HIRES:
            return {0x00, SLU_SPRITES_VISIBLE,
                    static_cast<uint8_t>((hires_colour & 0x38) | 0x06)};
        case NexScreenKind::HICOLOUR:
            return {0x00, SLU_SPRITES_VISIBLE, 0x02};
    }
    return {0x00, SLU_SPRITES_VISIBLE, 0x00};
}

/// The Z80 registers a NEX enters with (IFF1 = IFF2 = 0 by construction; R
/// and MEMPTR are not part of it). One source for `--load` (NexLoader::apply)
/// and for anything that starts the same program elsewhere.
struct NexEntryRegs {
    uint16_t pc = 0, sp = 0, af = 0, bc = 0, de = 0, hl = 0, ix = 0, iy = 0;
    uint16_t af2 = 0, bc2 = 0, de2 = 0, hl2 = 0;
    uint8_t  i = 0, im = 0;
};

/// The entry state of a loaded NEX. `slot_pages` are the MMU slots 0-7 (8K pages,
/// 0xFF = ROM) of a machine in the 128K layout (a reset machine, or NextZXOS
/// at its command line); a V1.3 file with DONTRESETNEXTREGS leaves slots 0-5
/// as they were, which on either is this table.
struct NexEntryState {
    bool                   has_entry = false;   // header PC != 0 (PC 0 = load only)
    NexEntryRegs           regs;
    std::array<uint8_t, 8> slot_pages{};        // not `slots`: a Qt keyword macro
};

/// NEX file loader for the ZX Spectrum Next emulator.
///
/// Usage:
///   NexLoader loader;
///   if (loader.load("game.nex")) {
///       loader.apply(emulator);
///   }
class NexLoader {
public:
    /// The core version this machine reports (NR 0x01 / NR 0x0E), for the
    /// core-version warning of load(). Default: the constants above (3.02.03);
    /// --experimental-core-30303 (GH #630) sets 3.03.03 before load().
    void set_advertised_core(uint8_t major, uint8_t minor, uint8_t subminor) {
        adv_major_ = major; adv_minor_ = minor; adv_subminor_ = subminor;
    }
    uint8_t advertised_core_major() const { return adv_major_; }
    uint8_t advertised_core_minor() const { return adv_minor_; }
    uint8_t advertised_core_subminor() const { return adv_subminor_; }

    /// Parse and validate a NEX file, reading only its header-described
    /// screen and bank region into memory. Appended self-streamed payloads
    /// remain in the host file and are exposed through payload_offset().
    /// Returns true on success.
    bool load(const std::string& path);

    /// Access the parsed header (valid after successful load()).
    const NexHeader& header() const { return header_; }

    /// First byte after the header-described screen/bank region.
    uint64_t payload_offset() const { return payload_offset_; }

    /// Total host-file size observed by load().
    uint64_t file_size() const { return file_size_; }

    /// True when bytes follow the header-described region.
    bool is_extended() const { return file_size_ > payload_offset_; }

    /// Whether the NEX header asks the loader to keep its file open: ANY
    /// non-zero file_handle does. Both loaders close only on 0 (nexload2.asm:
    /// 390-395, nexload.asm:547-551); the value then picks WHERE the handle
    /// goes — see delivers_handle_in_bc().
    bool keeps_file_open() const { return header_.file_handle != 0; }

    /// For a kept-open file: true when the handle is delivered in BC
    /// (file_handle 1..0x3FFF), false when it is written to memory at the
    /// file_handle address (0x4000 and above). nexload2.asm:397-407 (`cp $40`,
    /// then the handle byte into the low byte of `ld bc,255` or to (HL));
    /// nexload.asm:560-570 (compare with $4000, else `ld (hl),a`), :582-585
    /// and :606-609 (`.setRegHandle` patches `ld bc,$00nn`). Either way
    /// B=0, C=handle.
    bool delivers_handle_in_bc() const {
        return keeps_file_open() && header_.file_handle < 0x4000;
    }

    /// The registers and MMU slots the loaded program is entered with. `regs.bc`
    /// is the no-handle value (V1.3: $00FF, else $0000): a file handle, when
    /// delivered in BC (delivers_handle_in_bc()), replaces it. Valid after a
    /// successful load().
    NexEntryState entry_state() const;

    /// True when the header's version string is exactly "V1.3".
    bool is_v13() const { return std::memcmp(header_.version, "V1.3", 4) == 0; }

    /// GH #228 — pre-load version query for the user-facing entry points.
    /// Reads the version prologue of `path`. Returns true and fills
    /// `version_bcd` (BCD-packed as nex_version_bcd() does) and `version_str`
    /// (the raw 4 header chars, NUL-terminated) when the file holds a whole
    /// 512-byte header. The "Next" magic is not checked, as in the NEXLOAD
    /// NextZXOS ships (GH #556). Returns false when the file cannot be read
    /// or is shorter than a header — callers then fall through to the
    /// full load(), whose own error names the real problem, so a probe
    /// failure is never a reason to refuse here.
    static bool probe_version(const std::string& path, uint8_t& version_bcd,
                              char version_str[5]);

    /// GH #381 / #556 - what the GUI asks BEFORE it cold-boots for a file that
    /// would route to this loader, so a file the load cannot take is refused
    /// with the session untouched. Mirrors what load() refuses:
    ///   NotNex - unreadable, or shorter than the 512-byte header; or, when
    ///            `nex_extension` is false (an extension nothing owns), a file
    ///            whose first four bytes are not "Next" (nothing on the Next
    ///            runs NEXLOAD on such a file, so the bytes are the only
    ///            evidence it is one). A `.nex` is NOT magic-checked: the
    ///            NEXLOAD NextZXOS ships never reads them.
    ///   TooNew - a readable header whose version is above kNexLoaderVersionBcd
    ///            (load() refuses it).
    /// `version_bcd` / `version_str` are filled for Ok and TooNew.
    enum class PreBoot { Ok, NotNex, TooNew };
    static PreBoot preboot_check(const std::string& path, bool nex_extension,
                                 uint8_t& version_bcd, char version_str[5]);

    /// File offset at which the first 16K bank's data begins. Derived from
    /// the header-described blocks, or taken from the V1.3 `banks_offset`
    /// field when that is present and consistent (see load()).
    uint64_t bank_data_offset() const { return bank_data_offset_; }

    /// The 16 KB of `bank` (0..111) as the file stores them, or null: nothing loaded,
    /// `bank` out of range, the header does not list it, or the file is too short for it.
    /// Valid until the next load().
    const uint8_t* bank_data(int bank) const;

    /// The bank the loaders read at position `i` (0..111) of a NEX file's bank
    /// data: 5, 2, 0, 1, 3, 4, 6, 7, 8 ... 111.
    static int bank_order(int i) { return kBankOrder[i]; }

    /// Result of the optional V1.3 CRC-32C verification.
    NexChecksum checksum_status() const { return checksum_status_; }

    /// CRC-32C actually computed over the file (0 when no checksum was
    /// declared, so nothing was computed).
    uint32_t computed_crc32c() const { return computed_crc32c_; }

    /// CRC-32C (Castagnoli, poly 0x82F63B78, reflected) in sjasmplus's
    /// *append* formulation: `crc` chains across calls, so a whole-buffer
    /// checksum starts from 0 and the result of one call feeds the next.
    /// Internally that is the standard init/final XOR of 0xFFFFFFFF — the
    /// spec's phrase "initial value is zero" describes this chaining seed,
    /// NOT a raw zero CRC register (sjasmplus `crc32c/crc32c.cpp`
    /// `crc32c_append_sw`, which is what actually writes the field).
    static uint32_t crc32c_append(uint32_t crc, const uint8_t* data, size_t len);

    /// Apply the loaded NEX data to the emulator: load banks into RAM,
    /// set up screen data, configure CPU registers, border, and MMU.
    bool apply(Emulator& emu) const;

    /// Map the NEX header `ram_required` enum to its KB requirement.
    /// Returns 0 for unrecognised values (loader treats as warn+default).
    /// Spec mapping (https://wiki.specnext.dev/NEX_file_format):
    ///   0 = 768 KB, 1 = 1792 KB. Value 2 = 2048 KB is documented in
    ///   KNOWN-FUNCTIONALITY-GAPS-AND-PLAN.md G155 as in-use beyond the
    ///   canonical spec. Other values fall through to 0 (unknown).
    /// Inline so unit tests can link without pulling in jnext_core.
    static inline size_t ram_required_kb(uint8_t ram_required) {
        switch (ram_required) {
            case 0: return 768;
            case 1: return 1792;
            case 2: return 2048;
            default: return 0;
        }
    }

    /// Returns true iff the NEX header `ram_required` fits within the
    /// installed RAM byte count. Used by `apply()` to reject oversize NEX
    /// files before any bank load corrupts state. (G155)
    static inline bool ram_required_fits(uint8_t ram_required, size_t installed_bytes) {
        size_t required_kb = ram_required_kb(ram_required);
        if (required_kb == 0) return true;  // unknown → don't block load
        return required_kb <= (installed_bytes / 1024);
    }

    // -----------------------------------------------------------------
    // Loading-bar / delay fields (NEX header offsets 130-133; G156).
    // Semantics are taken directly from the reference loader,
    // tbblue/src/asm/nexload/nexload.asm (Jim Bagley / Robin
    // Verhagen-Guest, GPLv3), not from VHDL — this is a file-format
    // convention, not hardware. Local path referenced during this audit:
    // ~/src/spectrum/tbblue/src/asm/nexload/nexload.asm.
    // -----------------------------------------------------------------

    /// nexload.asm loads banks 5, 2, 0 directly (lines 520-533) before
    /// entering its main load loop, which then walks slot indices 3..111
    /// inclusive (lines 536-545, `ld a,3` .. `cp 112`) — 109 iterations,
    /// one per REMAINING bank slot, regardless of whether that bank is
    /// actually present in the file. `delay` (gated on screen presence)
    /// and `progress` (gated on loading_bar) are called on every one of
    /// those 109 iterations.
    static constexpr int kPostEarlyBankSlots = 109;

    /// Total bank "slots" the loader visits: the 3 early direct loads
    /// plus the 109-iteration loop = 112, matching kBankOrder's size
    /// (verified by static_assert below) and the range of `d` values
    /// `progress()` is called with (0..111).
    static constexpr int kTotalBankSlots = 112;

    /// nexload.asm:612-614 `delay`:
    ///   ld a,(LoadDel): or a: ret z: call rasterWait
    /// called once per post-early bank slot (kPostEarlyBankSlots total),
    /// each time waiting `loading_delay` frames — but ONLY when the NEX
    /// header's screen_flags is non-zero (nexload.asm:541 `ld
    /// a,(IsLoadingScr):or a:call nz,delay`). The delay fires for every
    /// slot, whether or not that particular bank is present in the file
    /// — this is the real (if slightly surprising) firmware behaviour,
    /// not an approximation. Pure function so it is testable without an
    /// Emulator/Mmu (BOOT-NEX-04).
    static inline uint32_t inter_bank_delay_frames(bool screen_present, uint8_t loading_delay) {
        if (!screen_present) return 0;
        return static_cast<uint32_t>(kPostEarlyBankSlots) * loading_delay;
    }

    /// nexload.asm:575-577:
    ///   ld a,(StartDel): call rasterWait
    /// a single, unconditional wait of `start_delay` frames after all
    /// banks are loaded and before jumping to the program entry point
    /// (not gated on screen presence, unlike the per-bank delay above).
    /// The sum of inter_bank_delay_frames() and start_delay is the total
    /// number of frames jnext holds the CPU idle before the loaded
    /// program starts — see Emulator::set_boot_hold_frames() (BOOT-NEX-05).
    static inline uint32_t boot_hold_frames(uint8_t start_delay, bool screen_present, uint8_t loading_delay) {
        return inter_bank_delay_frames(screen_present, loading_delay) +
               static_cast<uint32_t>(start_delay);
    }

    /// V1.3 uses a DIFFERENT delay model, because a different loader runs:
    /// the distro's nexload.asm cannot parse V1.3 at all, so V1.3 files are
    /// loaded by ped7g's nexload2.asm, which
    ///   - calls `bankLoadDelay` once per bank ACTUALLY LOADED
    ///     (nexload2.asm:1005, inside loadBankA — not once per bank *slot*),
    ///   - does NOT gate that delay on a loading screen being present
    ///     (nexload2.asm:1038-1053, `ld a,(LOADDELAY)` with no screen test),
    ///   - and then waits `start_delay` frames unconditionally
    ///     (nexload2.asm:372 `call startDelay`, :1057-1059).
    /// The difference is not cosmetic: the tbblue model charges 109 slots
    /// regardless of presence, so a 4-bank V1.3 file with loading_delay=100
    /// would idle 11100 frames (222 s) instead of 600 (12 s) — the file
    /// would look hung rather than slow.
    static inline uint32_t boot_hold_frames_v13(uint8_t start_delay, size_t banks_loaded,
                                                uint8_t loading_delay) {
        return static_cast<uint32_t>(banks_loaded) * loading_delay +
               static_cast<uint32_t>(start_delay);
    }

    /// nexload.asm:616-621 `progress`:
    ///   ld a,LAYER_2_PAGE_2*2:NEXTREG_A MMU_REGISTER_6:inc a:NEXTREG_A MMU_REGISTER_7
    ///   ld a,(LoadCol):ld e,a
    ///   ld h,$fe:ld a,d:add a,a:add a,24-6:ld l,a:ld (hl),e
    ///   inc h:ld (hl),e:inc l:ld (hl),e:dec h:ld (hl),e
    /// Draws one loading-bar mark: maps physical bank 11 (LAYER_2_PAGE_2,
    /// = MMU pages 22/23) into slots 6/7 ($C000-$FFFF), then writes the
    /// `colour` byte at 4 addresses derived from the bank-slot index `d`
    /// (0..111): (0xFE00|l), (0xFF00|l), (0xFF00|l+1), (0xFE00|l+1),
    /// where l = d*2+18. All four addresses land in the same physical
    /// page (23) for every d in range. The caller is responsible for the
    /// `loading_bar != 0` gate (nexload.asm's own `progress` does this
    /// internally via `ld a,(LoadBar):or a:ret z`; here NexLoader::apply()
    /// checks header_.loading_bar before calling, per bank slot, so the
    /// call itself is unconditional and independently testable — BOOT-NEX-03/06).
    /// Inline so unit tests can link without pulling in jnext_core
    /// (mirrors ram_required_kb above).
    static inline void render_progress_mark(Mmu& mmu, uint8_t d, uint8_t colour) {
        constexpr uint8_t PAGE_LO = 22;   // LAYER_2_PAGE_2 (bank 11) low 8K page
        constexpr uint8_t PAGE_HI = 23;   // LAYER_2_PAGE_2 (bank 11) high 8K page
        constexpr int SLOT_LO = 6;
        constexpr int SLOT_HI = 7;

        const uint8_t saved_lo = mmu.get_page(SLOT_LO);
        const uint8_t saved_hi = mmu.get_page(SLOT_HI);
        mmu.set_page(SLOT_LO, PAGE_LO);
        mmu.set_page(SLOT_HI, PAGE_HI);

        // nexload.asm:620: ld h,$fe:ld a,d:add a,a:add a,24-6:ld l,a
        const uint8_t l = static_cast<uint8_t>(d * 2 + 18);  // 24-6 = 18
        const uint16_t addr_fe_l  = static_cast<uint16_t>(0xFE00 | l);
        const uint16_t addr_ff_l  = static_cast<uint16_t>(0xFF00 | l);
        const uint8_t  l1         = static_cast<uint8_t>(l + 1);
        const uint16_t addr_ff_l1 = static_cast<uint16_t>(0xFF00 | l1);
        const uint16_t addr_fe_l1 = static_cast<uint16_t>(0xFE00 | l1);

        // nexload.asm:620: ld (hl),e:inc h:ld (hl),e:inc l:ld (hl),e:dec h:ld (hl),e
        mmu.write(addr_fe_l,  colour);
        mmu.write(addr_ff_l,  colour);
        mmu.write(addr_ff_l1, colour);
        mmu.write(addr_fe_l1, colour);

        mmu.set_page(SLOT_LO, saved_lo);
        mmu.set_page(SLOT_HI, saved_hi);
    }

private:
    uint8_t adv_major_    = kJnextCoreMajor;
    uint8_t adv_minor_    = kJnextCoreMinor;
    uint8_t adv_subminor_ = kJnextCoreSubminor;
    NexHeader header_{};
    std::vector<uint8_t> file_data_;  // header-described data after the 512-byte header
    uint64_t file_size_ = 0;
    uint64_t payload_offset_ = 0;
    uint64_t bank_data_offset_ = 0;   // file offset of the first bank's data
    NexChecksum checksum_status_ = NexChecksum::Absent;
    uint32_t computed_crc32c_ = 0;
    bool loaded_ = false;

    // Bank loading order as specified by the NEX format
    static constexpr int kBankOrder[] = {
        5, 2, 0, 1, 3, 4, 6, 7,
        8, 9, 10, 11, 12, 13, 14, 15,
        16, 17, 18, 19, 20, 21, 22, 23,
        24, 25, 26, 27, 28, 29, 30, 31,
        32, 33, 34, 35, 36, 37, 38, 39,
        40, 41, 42, 43, 44, 45, 46, 47,
        48, 49, 50, 51, 52, 53, 54, 55,
        56, 57, 58, 59, 60, 61, 62, 63,
        64, 65, 66, 67, 68, 69, 70, 71,
        72, 73, 74, 75, 76, 77, 78, 79,
        80, 81, 82, 83, 84, 85, 86, 87,
        88, 89, 90, 91, 92, 93, 94, 95,
        96, 97, 98, 99, 100, 101, 102, 103,
        104, 105, 106, 107, 108, 109, 110, 111
    };
    static_assert(sizeof(kBankOrder) / sizeof(kBankOrder[0]) == kTotalBankSlots,
                  "kBankOrder must have exactly kTotalBankSlots (112) entries - "
                  "loading-bar 'd' positions are kBankOrder indices (G156)");
};
