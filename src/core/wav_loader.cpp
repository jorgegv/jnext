#include "core/wav_loader.h"
#include "core/log.h"
#include "core/host_path.h"
#include "core/sha256.h"

#include <cstring>
#include <fstream>

// Little-endian read helpers.
static uint16_t read_u16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

static uint32_t read_u32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0])
         | (static_cast<uint32_t>(p[1]) << 8)
         | (static_cast<uint32_t>(p[2]) << 16)
         | (static_cast<uint32_t>(p[3]) << 24);
}

bool WavLoader::load(const std::string& path)
{
    filename_.clear();
    path_.clear();
    sha256_.clear();
    loaded_ = false;
    playing_ = false;
    stopped_ = false;
    stop_pos_ = 0;
    raw_data_.clear();
    data_size_ = 0;

    // Read entire file into memory.
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        Log::emulator()->error("WAV: cannot open '{}'", path);
        return false;
    }

    auto file_size = file.tellg();
    if (file_size < 44) {
        Log::emulator()->error("WAV: file too small ({}B)", static_cast<long>(file_size));
        return false;
    }

    std::vector<uint8_t> buf(static_cast<size_t>(file_size));
    file.seekg(0);
    file.read(reinterpret_cast<char*>(buf.data()), file_size);
    if (!file) {
        Log::emulator()->error("WAV: read error on '{}'", path);
        return false;
    }

    // Validate RIFF/WAVE header.
    if (std::memcmp(buf.data(), "RIFF", 4) != 0 ||
        std::memcmp(buf.data() + 8, "WAVE", 4) != 0) {
        Log::emulator()->error("WAV: invalid RIFF/WAVE header");
        return false;
    }

    // Walk chunks to find "fmt " and "data".
    bool found_fmt = false;
    bool found_data = false;
    size_t pos = 12;  // Skip RIFF header (12 bytes).

    while (pos + 8 <= buf.size()) {
        const uint8_t* chunk_hdr = buf.data() + pos;
        uint32_t chunk_size = read_u32(chunk_hdr + 4);

        if (std::memcmp(chunk_hdr, "fmt ", 4) == 0) {
            if (chunk_size < 16 || pos + 8 + 16 > buf.size()) {
                Log::emulator()->error("WAV: truncated fmt chunk");
                return false;
            }
            const uint8_t* fmt = chunk_hdr + 8;
            uint16_t audio_format = read_u16(fmt + 0);
            if (audio_format != 1) {
                Log::emulator()->error("WAV: unsupported audio format {} (only PCM=1)", audio_format);
                return false;
            }
            channels_        = read_u16(fmt + 2);
            sample_rate_     = read_u32(fmt + 4);
            // byte_rate at fmt+8, block_align at fmt+12 — not needed.
            bits_per_sample_ = read_u16(fmt + 14);

            if (channels_ < 1 || channels_ > 2) {
                Log::emulator()->error("WAV: unsupported channel count {}", channels_);
                return false;
            }
            if (bits_per_sample_ != 8 && bits_per_sample_ != 16) {
                Log::emulator()->error("WAV: unsupported bits/sample {} (only 8 or 16)", bits_per_sample_);
                return false;
            }
            found_fmt = true;

        } else if (std::memcmp(chunk_hdr, "data", 4) == 0) {
            size_t data_start = pos + 8;
            size_t available = buf.size() - data_start;
            data_size_ = (chunk_size <= available) ? chunk_size : static_cast<uint32_t>(available);
            raw_data_.assign(buf.begin() + static_cast<ptrdiff_t>(data_start),
                             buf.begin() + static_cast<ptrdiff_t>(data_start + data_size_));
            found_data = true;
        }

        // Advance to next chunk (chunks are 2-byte aligned).
        pos += 8 + chunk_size;
        if (chunk_size & 1) pos++;  // padding byte

        if (found_fmt && found_data) break;
    }

    if (!found_fmt) {
        Log::emulator()->error("WAV: missing 'fmt ' chunk");
        return false;
    }
    if (!found_data || data_size_ == 0) {
        Log::emulator()->error("WAV: missing or empty 'data' chunk");
        return false;
    }

    loaded_ = true;
    last_edge_frame_ = 0;
    {   // GH #548: the last signal edge, which is where the tape's last bit ends (the silence after it is not data)
        const uint32_t n = total_frames();
        bool prev = sample_amplitude(0) >= 0;
        for (uint32_t i = 1; i < n; ++i) {
            const bool bit = sample_amplitude(i) >= 0;
            if (bit != prev) last_edge_frame_ = i;
            prev = bit;
        }
    }
    sha256_ = sdcard::sha256_hex(buf);
    const auto slash = path.find_last_of("/\\");
    filename_ = (slash != std::string::npos) ? path.substr(slash + 1) : path;
    path_ = jnext::absolute_host_path(path);
    uint32_t frames = total_frames();
    double duration = (sample_rate_ > 0) ? static_cast<double>(frames) / sample_rate_ : 0.0;
    Log::emulator()->info("WAV: loaded '{}' - {}ch {}Hz {}bit, {} samples ({:.1f}s)",
                          path, channels_, sample_rate_, bits_per_sample_, frames, duration);
    return true;
}

bool WavLoader::apply(Emulator& /*emu*/)
{
    // WAV is always real-time; no fast-load apply step needed.
    return loaded_;
}

void WavLoader::start_playback(uint64_t start_tstates)
{
    if (!loaded_) return;
    if (stopped_) {   // GH #619: frozen at the start; Play plays it from sample 0
        playing_ = true;
        stop_pos_ = 0;
        return;
    }
    start_tstates_ = start_tstates;
    playing_ = true;
    Log::emulator()->info("WAV: playback started at T-state {}", start_tstates);
}

void WavLoader::stop(uint64_t now)
{
    if (!loaded_ || stopped_) return;
    stopped_ = true;
    stop_pos_ = now > start_tstates_ ? now - start_tstates_ : 0;
    Log::emulator()->info("WAV: stopped {} T-states in", stop_pos_);
}

void WavLoader::play(uint64_t now)
{
    if (!loaded_ || !stopped_) return;
    stopped_ = false;
    Log::emulator()->info("WAV: play");
    if (playing_) start_tstates_ = now >= stop_pos_ ? now - stop_pos_ : 0;
    else start_playback(now);
}

void WavLoader::stop_playback()
{
    playing_ = false;
    Log::emulator()->info("WAV: playback stopped");
}

void WavLoader::eject()
{
    filename_.clear();
    path_.clear();
    sha256_.clear();
    loaded_ = false;
    playing_ = false;
    raw_data_.clear();
    data_size_ = 0;
    last_edge_frame_ = 0;
}

bool WavLoader::past_end(uint64_t current_tstates) const
{
    if (!loaded_ || start_tstates_ == 0 || current_tstates <= start_tstates_) return false;
    // Past the last EDGE, not the last sample: a WAV ends in silence, and a loader jumps to its
    // program right after the last bit, not when the recording stops.
    const uint64_t elapsed = current_tstates - start_tstates_;
    return (elapsed * sample_rate_) / CPU_CLOCK_HZ >= last_edge_frame_;
}

uint32_t WavLoader::ticks_since_edge(uint64_t now, uint32_t cap) const
{
    const uint8_t level = get_ear_bit(now);
    const uint32_t step = 20;                       // a quarter of a sample at 44.1 kHz
    for (uint32_t back = step; back <= cap; back += step) {
        if (back > now) return back;                // before the start: the level began with the tape
        if (get_ear_bit(now - back) != level) return back;
    }
    return cap;
}

uint8_t WavLoader::get_ear_bit(uint64_t current_tstates) const
{
    if (!playing_ || !loaded_) return 0;
    if (current_tstates <= start_tstates_) return 0;

    // Convert elapsed T-states to a FRACTIONAL sample frame position
    // (8.8 fixed point) and linearly interpolate between the two
    // neighbouring samples before thresholding (G37).
    //
    // Why: a stepwise per-sample threshold quantises every edge to the
    // sample grid (79.4 T at 44.1 kHz). Turbo loaders like DeciLoad 12k8
    // classify pulses by width with only ~60 T of margin between the
    // "short" and "long" classes, so a pulse whose true analog width is
    // ~535 T can quantise down to 6 samples (476 T) and be misclassified.
    // Real hardware sees the analog crossing instant (EAR input Schmitt
    // trigger on a band-limited signal); linear interpolation of the PCM
    // data reconstructs that instant to sub-sample precision. Measured on
    // Dizzy_ZX0Deciload12k8_eqB.wav: quantised long pulses smear to
    // 476-556 T, interpolated widths cluster cleanly at ~490-590 T.
    uint64_t elapsed = current_tstates - start_tstates_;
    uint64_t pos256 = (elapsed * sample_rate_ * 256u) / CPU_CLOCK_HZ;
    uint64_t frame_index = pos256 >> 8;
    int32_t frac = static_cast<int32_t>(pos256 & 0xFF);

    uint32_t frames = total_frames();
    if (frame_index >= frames) return 0;  // Past end of audio.

    int32_t a0 = sample_amplitude(static_cast<uint32_t>(frame_index));
    int32_t a1 = (frame_index + 1 < frames)
                 ? sample_amplitude(static_cast<uint32_t>(frame_index + 1))
                 : a0;
    // Interpolated amplitude in 1/256ths; threshold at 0 (the centre).
    int32_t v = a0 * 256 + (a1 - a0) * frac;
    return (v >= 0) ? 1 : 0;
}

int32_t WavLoader::sample_amplitude(uint32_t frame_index) const
{
    uint32_t bpf = bytes_per_frame();
    size_t byte_offset = static_cast<size_t>(frame_index) * bpf;

    if (byte_offset + (bits_per_sample_ / 8) > raw_data_.size()) return -1;

    if (bits_per_sample_ == 8) {
        // 8-bit unsigned: 0-255, centre at 128.
        return static_cast<int32_t>(raw_data_[byte_offset]) - 128;
    } else {
        // 16-bit signed little-endian: centre at 0.
        return static_cast<int16_t>(read_u16(raw_data_.data() + byte_offset));
    }
}

WavLoader::DeckState WavLoader::deck_state(uint64_t now) const
{
    DeckState d;
    d.playing = playing_;
    d.start_in = (stopped_ && playing_) ? -static_cast<int64_t>(stop_pos_)   // GH #619
                                        : static_cast<int64_t>(start_tstates_ - now);
    return d;
}

bool WavLoader::restore_deck(const DeckState& d, uint64_t now, std::string& why)
{
    if (!loaded_) { why = "no tape is loaded"; return false; }
    // start = now + start_in must be a T-state the clock can have had.
    const bool below_zero = d.start_in < 0 && static_cast<uint64_t>(-(d.start_in + 1)) + 1 > now;
    const bool overflow = d.start_in > 0 &&
                          static_cast<uint64_t>(d.start_in) > UINT64_MAX - now;
    if (below_zero || overflow) { why = "the playback start is outside the clock"; return false; }
    playing_ = d.playing;
    start_tstates_ = now + static_cast<uint64_t>(d.start_in);   // modular: exact for either sign
    return true;
}
