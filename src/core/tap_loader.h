#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <tuple>
#include <vector>

#include "core/tape_block_info.h"

class Emulator;

/// A single block from a TAP file.
struct TapBlock {
    uint8_t flag;                    // 0x00 = header, 0xFF = data
    std::vector<uint8_t> data;       // payload (excluding flag and checksum)
    uint8_t checksum;                // XOR checksum from file

    /// Verify the XOR checksum (flag ^ data[0] ^ data[1] ^ ... == checksum).
    /// Inline (not in tap_loader.cpp) so suites that cannot link
    /// jnext_core — mmu_test, which round-trips TapSaver output through
    /// this loader (BOOT-TAPESAVE-03) — can call it. Same precedent as
    /// z80_loader.h.
    bool verify_checksum() const {
        uint8_t xor_val = flag;
        for (uint8_t b : data) xor_val ^= b;
        xor_val ^= checksum;
        return xor_val == 0;
    }
};

/// TAP file loader for the ZX Spectrum emulator.
///
/// Parses a standard .TAP file into a sequence of blocks and provides
/// fast-load support via ROM trap interception at LD-BREAK (0x056B, see tape_trap.h).
///
/// Usage:
///   TapLoader loader;
///   if (loader.load("game.tap")) {
///       // Attach to emulator — it will intercept ROM load calls
///       emulator.attach_tape(std::move(loader));
///   }
class TapLoader {
public:
    /// Parse a TAP file into blocks.  Returns true on success.
    bool load(const std::string& path);

    /// Parse raw TAP file bytes into blocks — the exact loop load() runs
    /// on the file contents. Defined inline here (not in tap_loader.cpp)
    /// so suites that cannot link jnext_core (mmu_test — BOOT-TAPESAVE-03
    /// round-trips TapSaver output through the real loader parse path)
    /// can call it. Same precedent as z80_loader.h. Non-fatal anomalies
    /// (zero-length block, checksum mismatch) are reported through the
    /// optional `warn` callback — load() routes them to Log::emulator()
    /// (this header cannot include core/log.h: spdlog's `namespace fmt`
    /// collides with test-local fmt() helpers in TUs including emulator.h).
    ///
    /// Returns false — `blocks` emptied, the reason in `*error` — when the
    /// bytes are not a well-formed TAP container, i.e. not a sequence of
    /// [2-byte LE length][that many bytes]: a block whose declared length
    /// runs past the end of the data, or a 1-byte fragment left where a
    /// length field should start. Oracle: libspectrum's TAP reader (the one
    /// FUSE loads tapes with), which rejects exactly those two cases with
    /// LIBSPECTRUM_ERROR_CORRUPT, "not enough data in buffer", and discards
    /// the whole tape. A bad checksum or flag byte inside a complete block is
    /// NOT a container error — libspectrum loads such a tape, and the ROM
    /// reports "R Tape loading error" when it reads that block.
    /// Most anomaly warnings parse_blocks() reports before it only counts them.
    static constexpr size_t kMaxWarnings = 20;

    /// Most blocks a tape may hold. A TapBlock costs 40 bytes before its payload,
    /// so a file of 4-byte blocks takes ~10x its size in memory (64 MiB -> 751 MB,
    /// and a 256 MiB zip member 3 GB). Real tapes hold a few thousand blocks;
    /// 1 Mi blocks bounds the structures at ~40 MB and is refused above that.
    static constexpr size_t kMaxBlocks = 1024 * 1024;

    static bool parse_blocks(const std::vector<uint8_t>& file_data,
                             std::vector<TapBlock>& blocks,
                             const std::function<void(const std::string&)>& warn = {},
                             std::string* error = nullptr) {
        char msg[128];
        // A hostile or damaged tape can have one anomaly per 2 bytes (a 256 MiB
        // file of zeros is 134 million zero-length blocks): report the first
        // kMaxWarnings and a count of the rest, not every one.
        size_t suppressed = 0, reported = 0;
        auto note = [&](const char* text) {
            if (reported < kMaxWarnings) { ++reported; warn(text); }
            else ++suppressed;
        };
        // Parse TAP blocks: each block is [2-byte LE length][length bytes of data]
        // The data bytes are: [flag][payload...][checksum]
        size_t pos = 0;
        blocks.clear();

        while (pos + 2 <= file_data.size()) {
            uint16_t block_len = static_cast<uint16_t>(
                file_data[pos] | (static_cast<uint16_t>(file_data[pos + 1]) << 8));
            pos += 2;

            if (block_len == 0) {
                if (warn) {
                    snprintf(msg, sizeof(msg), "TAP: zero-length block at offset %zu", pos - 2);
                    note(msg);
                }
                continue;
            }

            if (pos + block_len > file_data.size()) {
                snprintf(msg, sizeof(msg),
                         "block %zu at offset %zu declares %u bytes but only %zu remain",
                         blocks.size(), pos - 2, block_len, file_data.size() - pos);
                if (error) *error = msg;
                blocks.clear();
                return false;
            }

            if (blocks.size() >= kMaxBlocks) {
                snprintf(msg, sizeof(msg), "the tape has more than %zu blocks", kMaxBlocks);
                if (error) *error = msg;
                blocks.clear();
                return false;
            }

            TapBlock block;
            block.flag = file_data[pos];

            // Data is everything between flag and checksum
            if (block_len >= 2) {
                block.data.assign(&file_data[pos + 1], &file_data[pos + block_len - 1]);
                block.checksum = file_data[pos + block_len - 1];
            } else {
                // Block with only flag byte (unusual but valid — checksum is flag itself)
                block.checksum = block.flag;
            }

            if (!block.verify_checksum() && warn) {
                snprintf(msg, sizeof(msg), "TAP: checksum mismatch in block %zu (flag=0x%02x)",
                         blocks.size(), block.flag);
                note(msg);
            }

            blocks.push_back(std::move(block));
            pos += block_len;
        }
        if (suppressed && warn) {
            snprintf(msg, sizeof(msg), "TAP: %zu more warnings suppressed (first %zu shown)",
                     suppressed, static_cast<size_t>(kMaxWarnings));
            warn(msg);
        }

        if (pos != file_data.size()) {
            snprintf(msg, sizeof(msg),
                     "1 stray byte at offset %zu, too short for a block length",
                     pos);
            if (error) *error = msg;
            blocks.clear();
            return false;
        }
        return true;
    }

    /// Number of blocks in the tape.
    size_t block_count() const { return blocks_.size(); }

    /// Current block index (0-based).
    size_t current_block() const { return current_block_; }

    /// True if all blocks have been consumed. For BOTH modes this is "the last block has
    /// been delivered": the fast trap serves a block and advances, and the real-time player
    /// calls next_block() when the last bit of a block completes, before its trailing pause.
    bool at_end() const { return current_block_ >= blocks_.size(); }

    /// GH #548: can the tape carry machine code? True when some data block is NOT the
    /// data of a Program or array header (types 0, 1, 2) and is not the SCREEN$ a type 3
    /// header of start 16384 and length 6912 announces: a CODE block, a headerless block.
    /// A tape that cannot has nothing to run from RAM after its last block.
    bool holds_code_block() const {
        int prev_type = -1;
        unsigned prev_len = 0, prev_start = 0;
        for (const TapBlock& b : blocks_) {
            if (b.flag == 0x00 && b.data.size() == 17) {   // a header: type, name, length, params
                prev_type  = b.data[0];
                prev_len   = static_cast<unsigned>(b.data[11] | (b.data[12] << 8));
                prev_start = static_cast<unsigned>(b.data[13] | (b.data[14] << 8));
                continue;
            }
            const bool basic = prev_type >= 0 && prev_type <= 2;
            const bool screen = prev_type == 3 && prev_start == 16384 && prev_len == 6912;
            if (!basic && !screen) return true;
            prev_type = -1;
        }
        return false;
    }

    /// Get the next block and advance the position.
    /// Returns nullptr if at end of tape.
    const TapBlock* next_block();

    /// Peek at the current block without advancing.
    const TapBlock* peek_block() const;

    /// GH #617: what the tape browser lists for block `i` (kind "Standard data");
    /// empty strings when `i` is out of range.
    TapeBlockInfo block_info(size_t i) const;

    /// GH #617: position the tape at block `i`, so the next block served (fast
    /// trap) or played (real time) is block `i`. False, with nothing touched,
    /// when no tape is loaded or `i` is past the last block. The deck stops
    /// wherever it was; then, in real time, `play` starts block `i`'s leader at
    /// once, else the deck is held there (auto play resumes it); in fast mode
    /// only `play` starts it. A pending handover to fast loading completes: the
    /// deck is not playing, so it turns fast at block `i`.
    bool select_block(size_t i, bool play);

    /// Check if a tape is loaded.
    bool is_loaded() const { return loaded_; }

    /// Eject the tape (clear all blocks).
    void eject();

    /// Fast-load mode: intercept ROM LD-BYTES and feed data directly.
    /// When false, real-time loading is used (EAR bit simulation).
    bool fast_load() const { return fast_load_; }
    void set_fast_load(bool enabled) { fast_load_ = enabled; }

    /// Handle the ROM trap at LD-BREAK (0x056B).
    /// Reads CPU registers (A'=flag, F' carry=LOAD/VERIFY, IX=dest, DE=length),
    /// feeds the next TAP block through tape_trap::rom_ld_bytes and leaves
    /// the CPU at the routine's RET (0x05E2).
    /// Returns true if the trap was handled (block available), false if tape ended.
    bool handle_ld_bytes_trap(Emulator& emu);

    // -----------------------------------------------------------------------
    // Real-time tape playback (EAR bit simulation)
    // -----------------------------------------------------------------------

    /// Start real-time playback of the current block.
    void start_realtime_playback();

    /// Advance the real-time playback state machine by one T-state.
    /// Returns the current EAR bit value (0 or 1).
    uint8_t tick_realtime(uint64_t tstates);

    /// T-states since the EAR level last changed, derived from the deck's
    /// position (GH #550): the length of the pulse or pause in progress minus
    /// what is left of it. Every pulse starts at an edge, so this is exact for
    /// each phase, and it needs nothing saved: a restored deck carries the phase,
    /// the byte and bit and `pulse_left`. One exception: the very first pilot
    /// pulse of a tape started from idle has no edge (the level stays at the 0
    /// the stopped deck had), so inside it the age is "since the start", which
    /// the continuous run does not count; it matters only on issue 2 with MIC
    /// set, for a restore within 2168 T-states of the start. 0 when the deck
    /// is not playing.
    uint32_t ticks_since_edge() const;

    /// True if real-time playback is in progress.
    bool is_playing() const { return playing_ && !stopped_; }

    // -----------------------------------------------------------------------
    // Manual Play/Stop (GH #619)
    // -----------------------------------------------------------------------

    /// The Stop key is down: the deck's own state is frozen underneath and the
    /// loader reports itself neither playing nor held, so the fast trap, the EAR
    /// feed and auto play all see a deck at rest. Invariant: a stopped loader
    /// never begins playing; every start path leaves the deck at rest at its new
    /// position and play() starts it from there. No-op with no tape.
    void stop();
    /// Release Stop. Real time: a deck that was playing continues exactly where
    /// it was; a deck at rest or held starts the current block from its leader
    /// (manual Play overrides an auto-play hold). Fast mode: only the flag.
    void play();
    bool stopped() const { return stopped_; }

    // -----------------------------------------------------------------------
    // Automatic play/stop (GH #395)
    // -----------------------------------------------------------------------

    /// The host's policy, set before each tick: stop at the next gap boundary
    /// (a block and its pause done, the next block about to start).
    void set_gap_hold(bool hold) { gap_hold_ = hold; }

    /// True when the deck is stopped at a gap boundary; resume() continues it
    /// at the next block, from its first pilot pulse.
    bool is_held() const { return held_ && !stopped_; }
    void resume() { start_realtime_playback(); }

    /// Get the tape filename (for UI display).
    const std::string& filename() const { return filename_; }

    /// The absolute UTF-8 host path the tape was loaded from (GH #401);
    /// empty when nothing is loaded. filename() stays the display name.
    const std::string& path() const { return path_; }

    /// SHA-256 of the exact bytes load() parsed (GH #402); empty when nothing
    /// is loaded. The `.jns` records THIS digest, so it describes the deck's
    /// content and not a file edited after it was attached.
    const std::string& sha256() const { return sha256_; }

    // -----------------------------------------------------------------------
    // The deck's position, for a `.jns` (GH #402)
    // -----------------------------------------------------------------------

    /// Everything the real-time player and the fast-load cursor hold. Host
    /// policy (gap_hold) and the unused play_tstates_ are not part of it.
    /// `phase`: leader sync1 sync2 data pause done.
    struct DeckState {
        uint32_t    block = 0;           ///< current_block_
        bool        playing = false;
        bool        held = false;
        std::string phase = "done";
        uint32_t    pulse_left = 0;      ///< T-states left in the current pulse
        uint32_t    leader_left = 0;     ///< pilot pulses left
        uint32_t    byte = 0;            ///< index in flag + data + checksum
        uint32_t    bit = 0;             ///< 7..0
        uint32_t    half = 0;            ///< 0 or 1: which half of the bit
        uint32_t    ear = 0;
        bool operator==(const DeckState& o) const {
            return std::tie(block, playing, held, phase, pulse_left, leader_left,
                            byte, bit, half, ear) ==
                   std::tie(o.block, o.playing, o.held, o.phase, o.pulse_left,
                            o.leader_left, o.byte, o.bit, o.half, o.ear);
        }
    };
    DeckState deck_state() const;

    /// Put the deck back where `d` says. False, with the reason in `why` and
    /// the loader untouched, when `d` is not a position this tape can be in
    /// (no tape loaded, a block or byte past the tape, an unknown phase...).
    bool restore_deck(const DeckState& d, std::string& why);

    /// Convert a real-time deck to fast loading without cutting a block (GH
    /// #402): a deck at a block boundary (not playing: held, ended) turns fast
    /// at once and returns true; a deck mid-block keeps playing and turns fast,
    /// stopped, at the next gap boundary (the block, its pause done), the
    /// way auto play holds there. `current_block()` is then the next block.
    bool handover_to_fast_at_gap();
    bool handover_pending() const { return handover_pending_; }
    /// Drop a pending handover: the deck stays real time (an RZX recording runs
    /// with the tape traps off, so a deck that turned fast would never load).
    void cancel_handover() { handover_pending_ = false; }

    /// Convert a fast deck (always at a block boundary) to real time at
    /// `current_block()`: held there when `held` (auto play resumes it when the
    /// program polls the tape), else playing its pilot at once.
    void start_realtime_from_fast(bool held);

private:
    std::vector<TapBlock> blocks_;
    size_t current_block_ = 0;
    bool loaded_ = false;
    bool fast_load_ = true;
    bool gap_hold_ = false;
    bool handover_pending_ = false;   ///< not serialised: re-derived on restore
    bool held_ = false;
    bool stopped_ = false;            ///< GH #619: manual Stop; not part of DeckState
    std::string filename_;
    std::string path_;
    std::string sha256_;

    // Real-time playback state
    bool     playing_ = false;
    uint64_t play_tstates_ = 0;       // T-states elapsed since playback started
    size_t   play_byte_idx_ = 0;      // current byte index in block data
    int      play_bit_idx_ = 0;       // current bit index (7..0) in current byte
    int      play_pulse_count_ = 0;   // pulse counter within current phase
    uint8_t  ear_bit_ = 0;            // current EAR output (0 or 1)

    // Playback phases
    enum class PlayPhase {
        LEADER,       // pilot tone (leader pulses)
        SYNC1,        // first sync pulse
        SYNC2,        // second sync pulse
        DATA,         // data bits
        PAUSE,        // inter-block pause
        DONE          // block complete
    };
    PlayPhase play_phase_ = PlayPhase::DONE;
    uint64_t  phase_tstates_ = 0;     // T-states remaining in current pulse
    int       leader_pulses_ = 0;     // leader pulses remaining

    // Spectrum tape timing constants (T-states at 3.5 MHz)
    static constexpr int PILOT_PULSE   = 2168;  // pilot tone half-period
    static constexpr int SYNC1_PULSE   = 667;   // first sync pulse
    static constexpr int SYNC2_PULSE   = 735;   // second sync pulse
    static constexpr int ZERO_PULSE    = 855;   // zero bit half-period
    static constexpr int ONE_PULSE     = 1710;  // one bit half-period
    static constexpr int HEADER_LEADER = 8063;  // pilot pulses for header block
    static constexpr int DATA_LEADER   = 3223;  // pilot pulses for data block
    static constexpr int PAUSE_TSTATES = 3500000; // 1 second pause between blocks
};
