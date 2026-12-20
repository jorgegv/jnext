#pragma once

#include <cstdint>
#include <string>
#include <vector>

class Emulator;

/// WAV file loader for the ZX Spectrum emulator.
///
/// Parses PCM WAV files (8-bit unsigned or 16-bit signed LE) and provides
/// real-time EAR-bit playback by converting audio samples to a binary
/// signal via threshold comparison.
///
/// WAV loading is always real-time (no fast-load shortcut possible since
/// we have raw audio data, not structured tape blocks).
class WavLoader {
public:
    /// Load a WAV file from disk.  Returns true on success.
    /// Only PCM format (audio_format == 1) is supported.
    bool load(const std::string& path);

    /// Apply to emulator (reserved for future use).
    bool apply(Emulator& emu);

    // -----------------------------------------------------------------------
    // Real-time playback
    // -----------------------------------------------------------------------

    /// Start playback, recording the CPU T-state at which playback begins.
    void start_playback(uint64_t start_tstates);

    /// Stop playback.
    void stop_playback();

    /// True if currently playing back.
    bool is_playing() const { return playing_ && !stopped_; }

    /// Manual Play/Stop (GH #619). Stop freezes the position (the distance from
    /// the start, clamped at 0) and the loader reports itself not playing; Play
    /// re-bases the start so playback continues from that position. While
    /// stopped, start_playback() leaves the deck frozen at sample 0 (Rewind),
    /// and Play plays it from there. `now` is the monotonic T-state clock.
    void stop(uint64_t now);
    void play(uint64_t now);
    bool stopped() const { return stopped_; }

    /// Get the current EAR bit (0 or 1) for the given absolute T-state.
    /// Returns 0 if past end of data or not playing.
    uint8_t get_ear_bit(uint64_t current_tstates) const;

    /// T-states since the EAR level last changed at `now`, looking back along
    /// the recording (GH #550); `cap` when it has not changed within `cap`.
    /// A WAV is random access, so nothing needs saving for it.
    uint32_t ticks_since_edge(uint64_t now, uint32_t cap) const;

    /// GH #548: playback has begun and the clock is past the last signal edge (the end of the
    /// tape's last bit; trailing silence is not data).
    bool past_end(uint64_t current_tstates) const;

    /// True if a file has been loaded.
    bool is_loaded() const { return loaded_; }

    /// Eject the tape, freeing all data.
    void eject();

    /// The tape's file name, without its directory (for UI display).
    const std::string& filename() const { return filename_; }

    /// The absolute UTF-8 host path the tape was loaded from (GH #401);
    /// empty when nothing is loaded. filename() stays the display name.
    const std::string& path() const { return path_; }

    /// SHA-256 of the exact bytes load() read (GH #402); empty when nothing is
    /// loaded.
    const std::string& sha256() const { return sha256_; }

    /// The deck's position, for a `.jns` (GH #402): whether it plays, and
    /// where playback began as a signed distance from `now` (the monotonic
    /// T-state clock), so a restore onto a re-based clock lands on the same
    /// sample.
    struct DeckState {
        bool    playing = false;
        int64_t start_in = 0;
        bool operator==(const DeckState& o) const {
            return playing == o.playing && start_in == o.start_in;
        }
    };
    DeckState deck_state(uint64_t now) const;
    /// False, with `why` and the loader untouched, when nothing is loaded or
    /// the start would fall before T-state 0.
    bool restore_deck(const DeckState& d, uint64_t now, std::string& why);

private:
    std::string filename_;
    std::string path_;
    std::string sha256_;
    bool loaded_ = false;
    bool playing_ = false;
    bool stopped_ = false;           ///< GH #619: manual Stop
    uint64_t stop_pos_ = 0;          ///< GH #619: T-states into the recording at the Stop
    uint64_t start_tstates_ = 0;

    uint32_t sample_rate_ = 44100;
    uint16_t channels_ = 1;
    uint16_t bits_per_sample_ = 8;
    std::vector<uint8_t> raw_data_;  ///< Raw PCM sample data from the WAV file.
    uint32_t data_size_ = 0;
    uint32_t last_edge_frame_ = 0;   ///< GH #548: the last frame whose EAR level differs from the one before it

    /// ZX Spectrum CPU clock in Hz (3.5 MHz).
    static constexpr uint32_t CPU_CLOCK_HZ = 3500000;

    /// Number of bytes per sample frame (channels * bits_per_sample / 8).
    uint32_t bytes_per_frame() const {
        return static_cast<uint32_t>(channels_) * (bits_per_sample_ / 8);
    }

    /// Total number of sample frames in the loaded data.
    uint32_t total_frames() const {
        uint32_t bpf = bytes_per_frame();
        return bpf ? data_size_ / bpf : 0;
    }

    /// Signed amplitude of the sample frame at the given index, centred on
    /// the EAR threshold (8-bit: sample - 128; 16-bit: sample value).
    /// For stereo, uses the left channel only.
    int32_t sample_amplitude(uint32_t frame_index) const;
};
