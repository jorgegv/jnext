#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "core/emulator_config.h"   // Board (GH #656)

/// Warm-start state cache — the on-disk half of GH #234 / GH #72.
///
/// `--load` skips the firmware (the boot ROM at 0x0000-0x1FFF would clobber
/// the program's own reset vector), so nextboot.rom, TBBLUE.FW and NextZXOS
/// never run and the loaded program meets a machine `Emulator::init()`
/// assembled rather than one the firmware produced. The warm start replaces
/// that machine with a RECORDING of a real boot: jnext boots natively once,
/// serialises the complete state through the same `Saveable` stream the
/// rewind buffer uses, and restores it on later loads.
///
/// This is the BEHAVIOUR of a `--load` of a `.nex` on a Next, not an option:
/// an emulator whose default is "start the program on a machine hardware
/// cannot produce" has the wrong default. `--warm-start-regenerate` remains,
/// as the lever for when the firmware or NextZXOS on the card changes.
///
/// This file owns only the recording's IDENTITY and its storage. Recording
/// and restoring are `Emulator::ensure_warm_start_state()` /
/// `Emulator::load_nex()`.
///
/// GENERATED LOCALLY, NEVER VENDORED. A post-NextZXOS snapshot holds
/// NextZXOS and DivMMC ROM content in RAM, so committing one would
/// redistribute copyrighted firmware — the same rule that keeps `roms/` down
/// to `nextboot.rom` and makes jnext download the SD image instead of
/// shipping it. A shipped snapshot would also stop corresponding to the image
/// the user actually mounts, which is a subtler version of the very problem
/// this mechanism exists to remove. Deriving it from the mounted image makes
/// the correspondence structural rather than promised. Compressing it (below)
/// does not change that one inch: a smaller file holding firmware is still a
/// file holding firmware.
namespace warm_start {

/// State-stream format version.
///
/// BUMP THIS whenever `Emulator::save_state` changes shape. It is the one
/// part of the key that cannot be derived from the environment: the byte
/// stream's meaning lives in the code, and a cache recorded by an older jnext
/// would otherwise be deserialised by a newer one field-for-field wrong.
///
/// The stream length is ALSO part of the identity below, which catches most
/// layout changes on its own (anything that adds, removes or resizes a
/// field). This version exists for the rest: a change that keeps the width
/// and alters the meaning — a field repurposed, two adjacent slots swapped,
/// an enum renumbered. Those are invisible to a length check and are exactly
/// the ones that corrupt silently.
///
/// It is NOT the file-layout version. That is the magic's trailing digit
/// (`warm_start_cache.cpp`), and the two are deliberately separate: the file
/// gained a compressed payload without the state stream inside it changing a
/// single byte, so exactly one of the two moved. Bumping this one as well
/// would have been a claim about `save_state` that is not true, and would
/// leave the next reader unable to tell which mechanism answers which
/// question.
///
/// **2 — GH #27 S5b (2026-09-24).** `Emulator::save_state` stopped writing the
/// DivMMC 128 KB window and, on the Next, the Multiface private array: both
/// are references into `Ram` now (design §17.0). The length check alone would
/// already have discarded a pre-S5b cache — the stream shrank by 139 264
/// bytes — so this bump is belt-and-braces rather than the only guard. It is
/// made because the rule above says to make it: `save_state` changed shape,
/// and a version that is bumped only when nothing else would catch the change
/// is a version nobody can reason about.
/// **3 — GH #27 S6 (2026-09-24).** `Emulator::save_state` grew two fields it
/// had never carried: `Multiface::mf_type_` (1 byte, design §10.2 P13) and
/// the SD card's whole SPI FSM (589 bytes + its sentinel, §10.2 P1). The
/// stream went 2 153 701 -> 2 154 295 on the Next, so the length check would
/// again have discarded a pre-S6 cache on its own; the bump is made because
/// the rule above says to make it whenever `save_state` changes shape.
/// **4 — GH #290 (2026-09-29).** The tail block grew `cvc_offset_delta`
/// (1 byte): the offset `cvc` counts from became state of its own instead of
/// a mirror of NR 0x64. 2 154 295 -> 2 154 296 on the Next; the length check
/// alone would catch it, and the bump is made for the same reason as 3's.
///
/// **5 - GH #505 (2026-11-18).** `Emulator::save_state` appends the second SD
/// card's SPI FSM (and its sentinel) after card 0's; the stream grew by the
/// size of one card FSM. The length check alone would catch it; the bump is
/// made for the same reason as 3's.
///
/// **6 - GH #587 (2026-11-29).** `Mmu::describe_state` appends `sram_a_dat`
/// (1 byte), the SRAM port-A data latch a floating read returns. The length
/// check alone would catch it; the bump is made for the same reason as 3's.
///
/// **7 - GH #635 (2026-12-19).** `SpiMaster::describe_state` appends `rx_prev`
/// and `since_begin` (2 bytes), the previous `miso_dat` and the age of the last
/// begin. The length check alone would catch it; the bump is made for the same
/// reason as 3's.
constexpr uint32_t kFormatVersion = 7;

/// Recording-procedure version: what the recorder DOES to reach the state it
/// captures, which neither the stream's shape nor the card's key can show.
/// BUMP IT whenever the recipe changes the recorded machine (the keys it
/// presses, the capture point, the criterion). A cache from an older procedure
/// has the same stream length and format version, so without this it would be
/// served for ever.
///
/// **1 - 2026-11-08.** The recording stopped being taken at the welcome
/// program (K and S channels at a RAM stub that hangs ROM printing, the
/// welcome's BASIC program and screen resident) and is taken at the NextZXOS
/// Command Line executing `PRINT ;: PAUSE 0`. Every cache written before has 0.
constexpr uint32_t kRecordingVersion = 1;

/// The same, for the boot recording of instant boot (`boot-m<N>.jwss`): what its recorder DOES
/// (the capture point, the criterion, the read set). BUMP IT when that changes.
///
/// **1 - 2026-12-22.** Captured at the first frame boundary after the firmware's soft reset
/// into NextZXOS (NR 0x02 bit 0 with NR 0x03 config mode clear).
constexpr uint32_t kBootRecordingVersion = 1;

/// Everything a cached recording must agree with before it may be restored.
///
/// A mismatch on ANY field discards the file and re-boots. That is what keeps
/// this a recording rather than a hand-maintained fixture (design doc §4): a
/// fixture is a file somebody keeps correct; a recording is one nothing can
/// keep incorrect.
struct Identity {
    /// The mounted SD image's size and modification time (raw `file_clock`
    /// ticks, compared exactly), read AFTER the recording so the key matches
    /// the card the recording leaves behind.
    ///
    /// GH #396 (owner, 2026-10-22) replaced the whole-image SHA-256 that used
    /// to sit here: it cost 0.6-1.2 s per GB on the UI thread at every cold
    /// boot that loads a program. jnext's own writes are tracked outside this
    /// struct, by `SdCardDevice::host_write_generation()` (see
    /// `Emulator::ensure_warm_start_state`). ACCEPTED RESIDUAL: an image
    /// replaced or edited from outside with the SAME size and the SAME mtime
    /// (`cp -p`, `touch -r`) serves the stale recording; `--warm-start-
    /// regenerate` is the escape hatch.
    ///
    /// The BROWSER build keys on a digest instead (`--sdcard-sha256`): its
    /// page rewrites the card into memory on every visit, so the mtime is
    /// the time of the visit, and the page has already checked the hash. In
    /// that mode `sd_image_sha256` is the page's digest and `sd_image_mtime`
    /// is 0. All zero means "no digest" (the desktop key). The digest sits
    /// in the same refusal branch as size and mtime.
    uint64_t sd_image_bytes = 0;
    int64_t  sd_image_mtime = 0;
    std::array<uint8_t, 32> sd_image_sha256{};

    /// The SECOND SD card's size and mtime (GH #505); both 0 = no second card.
    /// The recording boots with it mounted (the resident NextZXOS knows D:), so
    /// it is part of the machine's identity. Same refusal branch as card 0's.
    uint64_t sd2_image_bytes = 0;
    int64_t  sd2_image_mtime = 0;
    /// The second card's write journal (`--sdcard2-writes`), folded as card 0's
    /// is: SHA-256(zero digest || SHA-256(journaled sectors)); all zero = no
    /// journal or an empty one. Its image never changes, the card the guest sees
    /// does, so size and mtime alone would serve a stale recording.
    std::array<uint8_t, 32> sd2_journal_sha256{};
    bool has_sha256() const {
        for (uint8_t b : sd_image_sha256) if (b) return true;
        return false;
    }

    /// `MachineType` ordinal. Only the Next has firmware to record; the field
    /// is here so a cache can never be served to the machine it was not taken
    /// on, which is the failure mode with no symptom.
    uint8_t machine_type = 0;

    /// `--experimental-core-30303` (GH #630): the recording is of a core 3.03.03
    /// machine, whose state stream is longer and whose firmware sees another
    /// core. It selects the cache FILE (`cache_path(const Identity&)`) and is not
    /// in the on-disk header, so a default run and an option run each keep their
    /// own recording instead of overwriting one another's.
    bool experimental_core_30303 = false;

    /// The board (GH #656): a recording holds NextREG and RAM made on one board.
    /// Like the flag above it selects the cache FILE and is not in the header;
    /// issue 2 keeps the names it had.
    Board board = Board::Issue2;

    /// The BOOT recording of instant boot, not a NEX recording: selects the file
    /// (`boot-m<N>.jwss`), and the key is the firmware's read set (`sd_image_sha256`
    /// holds `boot_digest()`, `sd_image_mtime` and the sd2 fields are 0). Not in the on-disk
    /// header: the run block's presence (offset 76) says it.
    bool boot = false;

    /// `kFormatVersion` at the time of recording.
    uint32_t format_version = kFormatVersion;

    /// `kRecordingVersion` at the time of recording; header offset 72.
    uint32_t recording_version = kRecordingVersion;

    /// Exact length of the serialised state stream BEFORE compression — the
    /// number of bytes `Emulator::save_state` writes and `load_state` will
    /// read back.
    ///
    /// Load-bearing, not a convenience: `Ram::load_state` reads a
    /// count-prefixed blob straight into the live RAM buffer, so a stream
    /// recorded against a differently-sized RAM would write past it. Refusing
    /// any file whose plain length is not EXACTLY what this build's
    /// `Emulator::save_state` produces makes that unreachable.
    ///
    /// Named `plain_bytes`, not `state_bytes`, since the file gained a
    /// compressed payload: there are now TWO lengths in play and confusing
    /// them is the one way this guard could be defeated. The rename is the
    /// mechanism — every former use site had to be revisited by the compiler
    /// rather than silently keeping a name whose meaning had moved. The
    /// compressed length is NOT in this struct at all, because it is not part
    /// of the identity: it is a property of the zlib build that wrote the
    /// file, not of the machine the recording is of. It lives in the header
    /// (where it describes the bytes on disk) and nowhere else.
    uint64_t plain_bytes = 0;
};

/// Parse 64 hex digits (any case) into 32 bytes. False for any other input
/// (wrong length, a non-hex character, empty); `out` is then untouched.
bool parse_sha256_hex(const std::string& hex, std::array<uint8_t, 32>& out);

/// `<config-dir>/warm-start`, where `<config-dir>` is `$JNEXT_CONFIG_DIR` when
/// set and non-empty, else `$HOME/.jnext` — i.e. beside the SD image, and
/// following the same override, because it is derived from
/// `sdcard::default_sdcard_dir()` rather than re-resolved.
std::string cache_dir();

/// Full path of the cache file for a machine type. One file per machine
/// type, overwritten in place: the identity check in the header is what
/// invalidates, so a changed SD image REPLACES the recording instead of
/// leaving an orphan beside it.
std::string cache_path(uint8_t machine_type);

/// The cache file of an identity: `cache_path(machine_type)`, or
/// `warm-start-m<N>[-issue4|-issue5][-x30303].jwss`; a boot recording
/// (`boot`) is `boot-m<N>...` with the same suffixes. The ONE place
/// that picks the file name; load(), store() and the log lines go through it.
std::string cache_path(const Identity& id);

/// Read the cached state for `want`, inflating the payload. Returns false —
/// with a one-line human reason in `why` — when the file is absent,
/// unreadable, disagrees with `want` in any field, or does not inflate to
/// exactly `want.plain_bytes`. `out` is only written on success, and on
/// success holds the UNCOMPRESSED stream.
bool load(const Identity& want, std::vector<uint8_t>& out, std::string& why);

/// Write `state` (uncompressed) with `id` as its header, deflating the
/// payload. Returns false and fills `why` on any I/O or compression failure;
/// a failed store is never fatal to the caller, it only costs the next run
/// another boot.
bool store(const Identity& id, const std::vector<uint8_t>& state, std::string& why);

/// A run of consecutive sectors: (first sector, count).
using Run = std::pair<uint32_t, uint32_t>;

/// Bounds on a boot recording's run list; a file declaring more is refused unread.
constexpr uint32_t kMaxBootRuns = 4096;
constexpr uint32_t kMaxBootSectors = 65536;

/// Is `runs` a usable read set on a card of `card_bytes`: at most kMaxBootRuns runs and
/// kMaxBootSectors sectors, each run of at least one sector, strictly ascending and not
/// overlapping, and all inside the card. On false `why` says which.
bool valid_runs(const std::vector<Run>& runs, uint64_t card_bytes, std::string& why);

/// The sector reader the digest takes: the 512 bytes of `sector` as the guest reads them.
using SectorReader = std::function<bool(uint32_t sector, uint8_t* out512)>;

/// The boot recording's key: SHA-256(`power_on` || the run list (u32 LE first, u32 LE count
/// each) || every sector of the runs, in order). False (with `why`) when a sector cannot be read.
bool boot_digest(const std::array<uint8_t, 32>& power_on, const std::vector<Run>& runs,
                 const SectorReader& read, std::array<uint8_t, 32>& out, std::string& why);

/// Computes the digest of a file's run list against the live card (it reads the sectors).
using BootDigestFn = std::function<bool(const std::vector<Run>&, std::array<uint8_t, 32>&, std::string&)>;

/// `load()` for a boot recording (`want.boot`): the run list is read from the file and handed to
/// `digest`, whose result must equal the file's key. Structure first, then the digest, then
/// the payload is inflated; any refusal is a miss with a reason in `why`.
bool load_boot(const Identity& want, const BootDigestFn& digest, std::vector<uint8_t>& out,
               std::string& why);

/// `store()` for a boot recording: `id.boot`, `id.sd_image_sha256` = boot_digest() of `runs`.
bool store_boot(const Identity& id, const std::vector<Run>& runs,
                const std::vector<uint8_t>& state, std::string& why);

/// Called once after every SUCCESSFUL store(), when set. The browser build
/// installs one that flushes its IndexedDB-backed warm-start directory, so the
/// one place a recording is written is the one place it is made durable. A
/// store() that is refused or fails never calls it.
using PersistHook = void (*)();
void set_persist_hook(PersistHook hook);

/// Byte length of the on-disk header that precedes the compressed payload.
/// PLAIN — never compressed. See the file-layout comment in the .cpp for why
/// the header is the one part that cannot be.
constexpr size_t kHeaderBytes = 144;

}  // namespace warm_start
