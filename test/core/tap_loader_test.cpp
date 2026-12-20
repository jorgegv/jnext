// TAP container validation tests.
//
// No VHDL oracle: a .tap file is a host-side container the FPGA core never
// sees. Its format is a sequence of blocks, each a 2-byte little-endian length
// followed by that many bytes (flag, payload, XOR checksum). The oracle for
// what counts as MALFORMED is libspectrum's TAP reader — the library FUSE loads
// tapes with — run as a live library (libspectrum 1.5.0) over the same byte
// patterns these rows build:
//
//   - a block whose declared length runs past the end of the file
//                                    -> LIBSPECTRUM_ERROR_CORRUPT, tape discarded
//   - a 1-byte fragment where a length field should start
//                                    -> LIBSPECTRUM_ERROR_CORRUPT, tape discarded
//   - an empty file                  -> no tape (libspectrum_tape_present() == 0)
//   - a zero-length block ("00 00")  -> accepted
//   - a bad checksum in a complete block -> accepted: that is a tape-loading
//     error the ROM reports ("R Tape loading error") when it reads the block,
//     not a container error.
//
// Run: ./build/test/tap_loader_test

#include "core/emulator.h"
#include "core/emulator_config.h"
#include "core/log.h"
#include "core/saveable.h"
#include "core/host_path.h"
#include "core/tap_loader.h"
#include "core/wav_loader.h"
#include "ld_trap_rig.h"
#include "core/tape_poll_detector.h"
#include "core/sha256.h"
#include "tap_loader_common.h"

#include <spdlog/sinks/ostream_sink.h>

#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>
#include "../row_id.h"

namespace {

// A standard 17-byte CODE header ("TEST", 5 bytes at 0x8000) + its data block.
Bytes header_block(bool good = true) {
    Bytes h = {3, 'T', 'E', 'S', 'T', ' ', ' ', ' ', ' ', ' ', ' ',
               5, 0, 0x00, 0x80, 0x00, 0x80};
    return tap_block(0x00, h, good);
}
Bytes data_block() { return tap_block(0xFF, {1, 2, 3, 4, 5}); }

// Loads `bytes` through the real TapLoader::load(); returns its verdict.
struct Loaded { bool ok; size_t blocks; bool is_loaded; };
Loaded load_bytes(const char* name, const Bytes& bytes, TapLoader& loader) {
    const bool ok = loader.load(write_file(name, bytes));
    return {ok, loader.block_count(), loader.is_loaded()};
}

std::string detail(const Loaded& l) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "load=%d blocks=%zu is_loaded=%d",
                  l.ok ? 1 : 0, l.blocks, l.is_loaded ? 1 : 0);
    return buf;
}

} // namespace


// GH #619: manual tape Play/Stop, in their own functions: main() must stay under the wasm
// function-size bound (developer guide, section 4.7).
//
// Oracle: FUSE 1.6.0 tape.c. tape_stop() saves the time left to the next edge and removes the
// edge event, leaves the block position alone; tape_play() re-adds the saved distance
// (tape_toggle_play() is the one toggle). So Stop/Play is a pure pause: the signal after Play
// is the uninterrupted signal shifted by the stopped time. Fast mode has no FUSE equivalent;
// the issue fixes it (Stop holds the tape, the 48K ROM LD-BYTES waits, Play serves the next
// block): the uninterrupted run of the same tape through the real ROM is the oracle for it.
[[gnu::noinline]] static void run_play_stop_loader_rows()
{
    const Bytes hdr = tap_block(0x00, {3, 'T', 'E', 'S', 'T', ' ', ' ', ' ', ' ', ' ', ' ',
                                       5, 0, 0x00, 0x80, 0x00, 0x80});
    const Bytes d1 = tap_block(0xFF, {1, 2, 3, 4, 5});
    const Bytes d2 = tap_block(0xFF, {6, 7, 8, 9, 10});
    const std::string path = write_file("ps3.tap", concat({hdr, d1, d2}));
    // A deck on the tape: real time and playing block 0's leader, or fast.
    auto fresh = [&](TapLoader& t, bool rt) {
        t.load(path);
        t.set_fast_load(!rt);
        if (rt) t.start_realtime_playback();
    };
    // Tick 500 T at a time until the deck is in the data of `block`, two bytes in.
    auto to_data = [](TapLoader& t, uint32_t block) {
        for (int i = 0; i < 4000000; ++i) {
            const auto d = t.deck_state();
            if (d.block == block && d.phase == "data" && d.byte >= 2) return true;
            t.tick_realtime(500);
        }
        return false;
    };
    // The same EAR level from both decks for `n` ticks of `step` T-states; `edges` counts
    // the level changes seen, so a vacuous (flat) comparison does not pass.
    auto same_levels = [](TapLoader& a, TapLoader& b, int n, uint64_t step, int* edges = nullptr) {
        uint8_t prev = a.tick_realtime(0);
        for (int i = 0; i < n; ++i) {
            const uint8_t x = a.tick_realtime(step), y = b.tick_realtime(step);
            if (x != y) return false;
            if (x != prev && edges) ++*edges;
            prev = x;
        }
        return true;
    };

    {   // TAPS-01
        TapLoader a, b;
        fresh(a, true); fresh(b, true);
        const bool at = to_data(a, 1) && to_data(b, 1);
        const auto before = b.deck_state();
        b.stop();
        b.play();
        const bool playing_again = b.is_playing();
        int edges = 0;
        const bool same_pos = b.deck_state() == before && a.deck_state() == before;
        const bool same = same_levels(a, b, 200000, 100, &edges);
        check("TAPS-01", "Stop in the middle of block 1's data and Play: the deck is exactly where it was and its EAR level is the "
                         "uninterrupted deck's at every step to the end of the tape (FUSE tape_stop/tape_play: a pure pause)",
              at && same_pos && same && edges > 100 && playing_again, "edges=" + std::to_string(edges));
    }
    {   // TAPS-02
        TapLoader p; fresh(p, true);
        const bool at = to_data(p, 1);
        p.stop();
        const bool a = at && !p.is_playing() && !p.is_held() && p.stopped();
        TapLoader h; h.load(path);
        h.start_realtime_from_fast(true);
        const bool held_before = h.is_held();
        h.stop();
        h.resume();
        const bool b = held_before && !h.is_held() && !h.is_playing() && h.stopped();
        check("TAPS-02", "a stopped deck is neither playing nor held, a playing one and a held one alike; resume() on a stopped held deck starts nothing",
              a && b, std::to_string(a) + std::to_string(b));
    }
    {   // TAPS-03
        TapLoader h, r;
        h.load(path);
        h.start_realtime_from_fast(true);
        h.stop();
        h.play();
        r.load(path); r.set_fast_load(false); r.start_realtime_playback();
        int edges = 0;
        const bool same = h.deck_state() == r.deck_state() && same_levels(h, r, 5000, 100, &edges);
        check("TAPS-03", "Play on a stopped deck that auto play held starts the next block from its first pilot pulse (the levels of a fresh deck at that block)",
              same && edges > 50 && h.is_playing() && !h.is_held(), "edges=" + std::to_string(edges));
    }
    {   // TAPS-04
        TapLoader t; fresh(t, true);
        t.stop();
        const bool sel = t.select_block(2, true);
        const bool at_rest = sel && t.current_block() == 2 && !t.is_playing() && !t.is_held() && t.stopped() &&
                             !t.deck_state().playing;   // the RAW state too: nothing began playing underneath
        t.play();
        const auto d = t.deck_state();
        check("TAPS-04", "select_block(2, play) while stopped leaves the deck at block 2, not playing, not held, stopped; Play plays block 2 from its leader",
              at_rest && t.is_playing() && d.block == 2 && d.phase == "leader" && d.leader_left == 3223,
              "block=" + std::to_string(d.block) + " leader=" + std::to_string(d.leader_left));
    }
    {   // TAPS-05
        TapLoader t; t.load(path);
        t.stop();
        t.start_realtime_from_fast(false);
        const bool at_rest = !t.fast_load() && !t.is_playing() && t.stopped() && !t.deck_state().playing;
        t.play();
        const auto d = t.deck_state();
        check("TAPS-05", "start_realtime_from_fast(false) while stopped makes the deck real time but not playing; Play plays the current block",
              at_rest && t.is_playing() && d.block == 0 && d.phase == "leader" && d.leader_left == 8063,
              "block=" + std::to_string(d.block) + " leader=" + std::to_string(d.leader_left));
    }
    {   // TAPS-06
        TapLoader t; t.load(path); t.set_fast_load(false);
        const bool rest = !t.is_playing() && !t.is_held() && !t.stopped();
        t.play();
        const bool started = t.is_playing() && t.deck_state().block == 0 && t.deck_state().phase == "leader";
        TapLoader e; e.load(path); e.set_fast_load(false);
        e.next_block(); e.next_block(); e.next_block();
        e.play();
        check("TAPS-06", "Play on a real-time deck at rest starts the current block; at the end of the tape it leaves the deck not playing",
              rest && started && e.at_end() && !e.is_playing() && !e.stopped());
    }
    {   // TAPS-07
        TapLoader t; t.load(path);
        t.next_block();
        t.stop();
        const bool held = t.stopped() && t.fast_load() && t.current_block() == 1 && !t.is_playing() &&
                          !t.is_held() && !t.handover_pending();
        t.play();
        check("TAPS-07", "fast mode: Stop and Play change only the flag; the block, the mode and the handover are untouched and the deck never plays",
              held && !t.stopped() && t.fast_load() && t.current_block() == 1 && !t.is_playing() &&
                  !t.is_held() && !t.handover_pending());
    }
    {   // TAPS-08
        TapLoader a, b;
        fresh(a, true); fresh(b, true);
        const bool at = to_data(a, 1) && to_data(b, 1);
        const bool pa = !a.handover_to_fast_at_gap() && a.handover_pending();
        const bool pb = !b.handover_to_fast_at_gap() && b.handover_pending();
        b.stop();
        const bool wait = b.handover_pending() && !b.fast_load() && !b.is_playing();
        b.play();
        bool same = true;
        for (int i = 0; i < 200000; ++i)
            if (a.tick_realtime(100) != b.tick_realtime(100)) same = false;
        check("TAPS-08", "a handover to fast loading pending when Stop is pressed waits; after Play the block finishes in real time "
                         "(the uninterrupted deck's levels) and the deck turns fast at the gap, before block 2",
              at && pa && pb && wait && same && b.fast_load() && b.current_block() == 2 && !b.is_playing() &&
                  a.fast_load() && a.current_block() == 2,
              "fast=" + std::to_string(b.fast_load()) + " cur=" + std::to_string(b.current_block()));
    }
    {   // TAPS-09
        TapLoader n;
        n.stop();
        const bool noop = !n.stopped();
        TapLoader t; t.load(path);
        t.stop();
        const bool was = t.stopped();
        t.eject();
        const bool cleared = !t.stopped();
        t.load(path);
        check("TAPS-09", "stop() with no tape loaded does nothing; eject() clears the Stop and a tape loaded afterwards is not stopped",
              noop && was && cleared && !t.stopped());
    }
}

[[gnu::noinline]] static void run_play_stop_wav_rows()
{
    // A WAV of 4000 samples toggling every 5 samples (the WAVD-01 fixture).
    Bytes wav = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E',
                 'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 1, 0,
                 0x44, 0xAC, 0, 0, 0x44, 0xAC, 0, 0, 1, 0, 8, 0,
                 'd', 'a', 't', 'a', 0xA0, 0x0F, 0, 0};
    for (int i = 0; i < 4000; ++i) wav.push_back(((i / 5) & 1) ? 0xC0 : 0x40);
    const std::string wpath = write_file("ps.wav", wav);
    const uint64_t t0 = 100000, D = 50000;

    {   // WAVS-01
        WavLoader a, b;
        const bool ok = a.load(wpath) && b.load(wpath);
        a.start_playback(t0); b.start_playback(t0);
        const uint64_t stop_at = t0 + 10000;
        b.stop(stop_at);
        const bool silent = !b.is_playing() && b.stopped();
        b.play(stop_at + D);
        bool same = true;
        int edges = 0;
        uint8_t prev = a.get_ear_bit(stop_at);
        for (int i = 0; i < 300; ++i) {
            const uint64_t t = stop_at + 29u * static_cast<uint64_t>(i);
            const uint8_t ea = a.get_ear_bit(t), eb = b.get_ear_bit(t + D);
            if (ea != eb) same = false;
            if (ea != prev) ++edges;
            prev = ea;
        }
        check("WAVS-01", "a WAV stopped 10000 T-states in and played 50000 T-states later returns the uninterrupted deck's EAR level at every sample time (a pure pause)",
              ok && silent && same && edges >= 4 && b.is_playing() && !b.stopped(), "edges=" + std::to_string(edges));
    }
    {   // WAVS-02
        WavLoader b, c;
        const bool ok = b.load(wpath) && c.load(wpath);
        b.start_playback(t0);
        b.stop(t0 + 10000);
        b.start_playback(t0 + 20000);            // Rewind while stopped
        const bool frozen = !b.is_playing() && b.stopped() && b.deck_state(t0 + 30000).start_in == 0;
        const uint64_t tp = t0 + 60000;
        b.play(tp);
        c.start_playback(tp);
        bool same = true;
        int edges = 0;
        uint8_t prev = 0;
        for (int i = 0; i < 300; ++i) {
            const uint64_t t = tp + 29u * static_cast<uint64_t>(i);
            const uint8_t eb = b.get_ear_bit(t), ec = c.get_ear_bit(t);
            if (eb != ec) same = false;
            if (eb != prev) ++edges;
            prev = eb;
        }
        check("WAVS-02", "start_playback() (Rewind) while stopped leaves the WAV frozen at sample 0; Play plays it from sample 0 (a fresh deck's levels)",
              ok && frozen && same && edges >= 4 && b.is_playing(), "edges=" + std::to_string(edges));
    }
    {   // WAVS-03
        WavLoader a, b;
        const bool ok = a.load(wpath) && b.load(wpath);
        a.start_playback(t0);
        const uint64_t now = t0 + 10000, shift = 123457;
        a.stop(now);
        std::string why;
        const bool restored = ok && b.restore_deck(a.deck_state(now), now + shift, why);
        b.stop(now + shift);
        const uint64_t pa = now + D;
        a.play(pa);
        b.play(pa + shift);
        bool same = true;
        int edges = 0;
        uint8_t prev = a.get_ear_bit(pa);
        for (int i = 0; i < 300; ++i) {
            const uint64_t t = pa + 29u * static_cast<uint64_t>(i);
            const uint8_t ea = a.get_ear_bit(t), eb = b.get_ear_bit(t + shift);
            if (ea != eb) same = false;
            if (ea != prev) ++edges;
            prev = ea;
        }
        check("WAVS-03", "a stopped WAV's deck_state() restored onto a clock re-based by 123457 T, stopped and played, returns the original's levels after its Play",
              ok && restored && same && edges >= 4 && b.is_playing(), why + " edges=" + std::to_string(edges));
    }
    {   // WAVS-04
        WavLoader b, c;
        const bool ok = b.load(wpath) && c.load(wpath);
        WavLoader::DeckState d;
        d.playing = true;
        d.start_in = 5000;                       // hostile: playback "starts" after now
        std::string why;
        const uint64_t now = t0;
        const bool restored = ok && b.restore_deck(d, now, why);
        b.stop(now);
        const uint64_t tp = now + 7000;
        b.play(tp);
        c.start_playback(tp);
        bool same = true;
        for (int i = 0; i < 300; ++i) {
            const uint64_t t = tp + 29u * static_cast<uint64_t>(i);
            if (b.get_ear_bit(t) != c.get_ear_bit(t)) same = false;
        }
        check("WAVS-04", "a stopped WAV restored with a start after now is clamped to position 0 (no unsigned wrap): Play plays from sample 0",
              ok && restored && same && b.is_playing(), why);
    }
}


// A 48K machine with the SD image the ROM comes from; auto play as given.
static std::unique_ptr<Emulator> ps_emu(bool auto_play = true)
{
    auto e = std::make_unique<Emulator>();
    EmulatorConfig cfg;
    cfg.type = MachineType::ZX48K;
    cfg.rewind_buffer_frames = 0;
    cfg.sd_card_image = ldrig::sd_image();
    cfg.sd_card_readonly = true;
    cfg.tape_auto_play = auto_play;
    if (!e->init(cfg)) return nullptr;
    return e;
}

// Serve the next block of a fast TAP to IX = 0xA000, DE = 5 (the trap's own entry).
static void ps_serve(Emulator& e)
{
    auto r = e.cpu().get_registers();
    r.AF2 = 0xFF01; r.IX = 0xA000; r.DE = 5; r.AF = 0;
    e.cpu().set_registers(r);
    e.tape().handle_ld_bytes_trap(e);
}

// The rows that run the real 48K ROM LD-BYTES (ldrig) against a stopped deck.
[[gnu::noinline]] static void run_play_stop_rom_rows()
{
    using namespace ldrig;
    const Bytes d1 = tap_block(0xFF, {1, 2, 3, 4, 5});
    const Bytes d2 = tap_block(0xFF, {6, 7, 8, 9, 10});
    const Bytes d3 = tap_block(0xFF, {11, 12, 13, 14, 15});
    const std::string three = write_file("psr3.tap", concat({d1, d2, d3}));
    const uint16_t jr = static_cast<uint16_t>(0x8000 + caller(Case{}).size());

    {   // TPS-01
        Case c; c.path = three; c.prefill = Bytes(5, 0xEE);
        const Result base = run(c, true, 30);
        bool waited = false;
        Case s = c;
        s.before = [](Emulator& e) { e.tape_stop(); };
        s.each_frame = [&](Emulator& e, int f) {
            if (f == 98)
                waited = e.cpu().pc() != jr && e.mmu().peek(0xA000) == 0xEE && e.tape_current_block() == 0 &&
                         e.tape().stopped();
            if (f == 99) e.tape_play();
        };
        const Result r = run(s, true, 130);
        std::string why;
        check("TPS-01", "TAP fast: a stopped deck makes the ROM LD-BYTES wait (100 frames: memory untouched, block 0 still next, the trap did not fire); "
                        "Play, and the load completes with the state of the uninterrupted fast load",
              base.reached && r.built && waited && r.reached && same_state(r, base, &why) && r.mem[0] == 1 && r.block == 1, why);
    }
    {   // TPS-03
        Case c; c.path = three;
        const Result base = run(c, false, 400);
        bool still = false;
        Case s = c;
        s.before = [](Emulator& e) { e.tape_stop(); };
        s.each_frame = [&](Emulator& e, int f) {
            if (f == 98)
                still = e.tape().stopped() && !e.tape().is_playing() && !e.tape().is_held();
            if (f == 99) e.tape_play();
        };
        const Result r = run(s, false, 500);
        std::string why;
        check("TPS-03", "TAP real time, auto play on: a Stop before the leader is not undone by auto play (100 frames of the ROM polling: still stopped, not playing, not held); "
                        "Play, and the load completes with the state of the uninterrupted real-time load",
              base.reached && r.built && still && r.reached && same_state(r, base, &why) && r.mem[0] == 1, why);
    }
    {   // TPS-05
        Case c; c.path = three; c.auto_play = false;
        const Result base = run(c, false, 400);
        bool still = false;
        Case s = c;
        s.each_frame = [&](Emulator& e, int f) {
            if (f == 30) e.tape_stop();                 // about 1000 pilot pulses in
            if (f == 79)
                still = e.tape().stopped() && !e.tape().is_playing() && e.tape().deck_state().phase == "leader";
            if (f == 80) e.tape_play();
        };
        const Result r = run(s, false, 500);
        std::string why;
        check("TPS-05", "TAP real time, auto play off: Stop in the leader, 50 frames, Play: the ROM re-synchronises on the rest of the leader and the load completes with the uninterrupted state",
              base.reached && r.built && still && r.reached && same_state(r, base, &why) && r.mem[0] == 1, why);
    }
    {   // TPS-06
        std::string bad;
        for (int mode = 0; mode < 3; ++mode) {          // fast, real time auto on, real time auto off
            Case c; c.path = three; c.auto_play = mode != 2; c.prefill = Bytes(5, 0xEE);
            bool at_rest = false;
            c.before = [&](Emulator& e) {
                e.tape_stop();
                const bool ok = e.tape_select_block(1);
                at_rest = ok && e.tape_current_block() == 1 && e.tape().stopped() &&
                          !e.tape().is_playing() && !e.tape().is_held();
            };
            bool waited = false;
            c.each_frame = [&](Emulator& e, int f) {
                if (f == 48) waited = e.cpu().pc() != jr && e.mmu().peek(0xA000) == 0xEE && e.tape().stopped();
                if (f == 49) e.tape_play();
            };
            const Result r = run(c, mode == 0, 450);
            if (!(r.built && at_rest && waited && r.reached && carry(r) && r.mem[0] == 6))
                bad += " mode" + std::to_string(mode) + " mem0=" + std::to_string(r.mem.empty() ? -1 : r.mem[0]);
        }
        check("TPS-06", "tape_select_block(1) while stopped (fast, real time auto on, real time auto off): the deck is at block 1, stopped, not playing, "
                        "not held; the ROM does not load until Play, then loads block 1 (the second block's 6..10)",
              bad.empty(), bad);
    }
}

[[gnu::noinline]] static void run_play_stop_emulator_rows()
{
    const Bytes d1 = tap_block(0xFF, {1, 2, 3, 4, 5});
    const Bytes d2 = tap_block(0xFF, {6, 7, 8, 9, 10});
    const Bytes d3 = tap_block(0xFF, {11, 12, 13, 14, 15});
    const std::string three = write_file("pse3.tap", concat({d1, d2, d3}));
    Bytes wav = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E',
                 'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 1, 0,
                 0x44, 0xAC, 0, 0, 0x44, 0xAC, 0, 0, 1, 0, 8, 0,
                 'd', 'a', 't', 'a', 0xA0, 0x0F, 0, 0};
    for (int i = 0; i < 4000; ++i) wav.push_back(((i / 5) & 1) ? 0xC0 : 0x40);
    const std::string wpath = write_file("pse.wav", wav);
    using S = Emulator::TapeDeckState;

    {   // TPS-07
        auto e = ps_emu();
        const bool ok = e && e->load_tap(three, false);
        e->tape_select_block(2);
        e->tape_stop();
        e->tape_rewind();
        const bool tap = e->tape_current_block() == 0 && e->tape().stopped() && !e->tape().is_playing();
        auto w = ps_emu();
        w->run_frame();
        const bool wok = w && w->load_wav(wpath);
        for (int i = 0; i < 3; ++i) w->run_frame();
        w->tape_stop();
        w->tape_rewind();
        const bool wavok = w->wav_tape().stopped() && !w->wav_tape().is_playing() &&
                           w->wav_tape().deck_state(w->monotonic_tstates()).start_in == 0;
        w->tape_play();
        check("TPS-07", "Tape > Rewind while stopped: a TAP is at block 0 and stopped; a WAV is stopped at sample 0, and Play plays it from there",
              ok && tap && wok && wavok && w->wav_tape().is_playing() && !w->wav_tape().stopped());
    }
    {   // TPS-08
        auto e = ps_emu(true);
        const bool ok = e && e->load_tap(three, false);
        e->tape_select_block(1);                       // held for auto play
        const bool held = e->tape().is_held();
        e->tape_stop();
        e->set_tape_auto_play(false);                  // would resume a held deck
        const bool stays = e->tape().stopped() && !e->tape().is_playing() && !e->tape().is_held();
        e->tape_play();
        const auto d = e->tape().deck_state();
        check("TPS-08", "set_tape_auto_play(false) on a deck that was held and then stopped leaves it stopped; Play then plays the held block",
              ok && held && stays && e->tape().is_playing() && d.block == 1 && d.phase == "leader",
              "held=" + std::to_string(held) + " block=" + std::to_string(d.block));
    }
    {   // TPS-09
        // Fast deck, two blocks served, Tape > Fast Load unchecked: it continues with block 2 (index 2), in real time.
        auto a = ps_emu(false);
        const bool oka = a && a->load_tap(three, true);
        ps_serve(*a); ps_serve(*a);
        const size_t cur_a = a->tape_current_block();
        a->set_tape_fast_load(false);
        const auto da = a->tape().deck_state();
        const bool plays = oka && cur_a == 2 && !a->tape().fast_load() && a->tape().is_playing() &&
                           da.block == 2 && da.phase == "leader";
        auto b = ps_emu(true);
        const bool okb = b && b->load_tap(three, true);
        ps_serve(*b); ps_serve(*b);
        b->set_tape_fast_load(false);
        const bool waits = okb && b->tape().is_held() && !b->tape().is_playing() && b->tape_current_block() == 2 &&
                           b->tape_deck_state() == S::Waiting;
        auto c = ps_emu(false);
        const bool okc = c && c->load_tap(three, true);
        ps_serve(*c); ps_serve(*c);
        c->tape_stop();
        c->set_tape_fast_load(false);
        const bool at_rest = okc && c->tape().stopped() && !c->tape().is_playing() && c->tape_current_block() == 2;
        c->tape_play();
        const bool plays_c = c->tape().is_playing() && c->tape().deck_state().block == 2;
        check("TPS-09", "Tape > Fast Load unchecked mid-tape (two blocks served): auto play off plays block 2 in real time, auto play on holds it there; "
                        "stopped first, the deck stays stopped at block 2 and Play plays it",
              plays && waits && at_rest && plays_c,
              std::to_string(plays) + std::to_string(waits) + std::to_string(at_rest) + std::to_string(plays_c));
    }
    {   // TPS-17
        // A guest that does nothing: JR $ at 0x8000, interrupts off, so frames only run the deck.
        auto idle = [](Emulator& e) {
            e.mmu().write(0x8000, 0x18); e.mmu().write(0x8001, 0xFE);
            auto r = e.cpu().get_registers();
            r.PC = 0x8000; r.SP = 0x9000; r.IFF1 = r.IFF2 = 0;
            e.cpu().set_registers(r);
        };
        auto to_mid_block1 = [&](Emulator& e) {
            for (int i = 0; i < 600; ++i) {
                e.run_frame();
                if (e.tape_current_block() == 1 && e.tape().deck_state().phase == "data") return true;
            }
            return false;
        };
        auto e = ps_emu(false);
        if (e) idle(*e);
        const bool ok = e && e->load_tap(three, false) && to_mid_block1(*e);
        e->set_tape_fast_load(true);
        const bool pending = e->tape().handover_pending() && e->tape().is_playing() && !e->tape().fast_load();
        for (int i = 0; i < 600 && !e->tape().fast_load(); ++i) e->run_frame();
        const bool cursor = e->tape().fast_load() && !e->tape().is_playing() && e->tape_current_block() == 2;
        e->mmu().write(0xA000, 0xEE);
        ps_serve(*e);
        const bool served = e->mmu().peek(0xA000) == 11;     // block 2's payload, not block 0's or block 1's
        auto f = ps_emu(false);
        if (f) idle(*f);
        const bool okf = f && f->load_tap(three, false) && to_mid_block1(*f);
        f->set_tape_fast_load(true);
        f->set_tape_fast_load(false);
        for (int i = 0; i < 600 && f->tape_current_block() == 1; ++i) f->run_frame();
        const bool back = okf && !f->tape().handover_pending() && !f->tape().fast_load() && f->tape_current_block() == 2;
        check("TPS-17", "Tape > Fast Load checked while a TAP plays block 1: the block finishes in real time, then the deck is fast at block 2 and the trap serves it; "
                        "unchecked again before the gap, the deck stays real time and goes on to block 2",
              ok && pending && cursor && served && back,
              std::string(ok ? "" : " ok") + (pending ? "" : " pending") + (cursor ? "" : " cursor") + (served ? "" : " served") + (back ? "" : " back") +
              " fast=" + std::to_string(e->tape().fast_load()) + " play=" + std::to_string(e->tape().is_playing()) +
              " blk=" + std::to_string(e->tape_current_block()) + " mem=" + std::to_string(e->mmu().peek(0xA000)));
    }
    {   // TPS-11
        auto e = ps_emu();
        const bool ok = e && e->load_tap(three, false);
        const bool rec = ok && e->start_rzx_recording((g_root / "ps11.rzx").string());
        e->set_tape_fast_load(true);
        const bool real = !e->tape().fast_load() && !e->tape().handover_pending();
        e->stop_rzx_recording();
        check("TPS-11", "with an RZX recording running, Tape > Fast Load checked leaves the deck real time (the traps are off: a fast deck would never load)",
              ok && rec && real);
    }
    {   // TPS-12
        auto e = ps_emu();
        const bool ok = e && e->load_tap(three, true);
        ps_serve(*e);
        e->tape_stop();
        e->rzx_suspend_tape_traps();
        const bool real = !e->tape().fast_load() && e->tape().stopped() && !e->tape().is_playing() &&
                          e->tape_current_block() == 1;
        e->tape_play();
        check("TPS-12", "an RZX recording starting under a stopped fast deck makes it real time at its block, still stopped and not playing; Play plays that block",
              ok && real && e->tape().is_playing() && e->tape().deck_state().block == 1);
    }
    {   // TPS-13
        auto e = ps_emu();
        const bool ok = e && e->load_tap(three, false);
        e->tape_stop();
        const bool was = e->tape().stopped();
        const bool again = e->load_tap(three, false);
        const bool rt = !e->tape().stopped() && e->tape().is_playing();
        e->tape_stop();
        const bool again_fast = e->load_tap(three, true);
        const bool fast = !e->tape().stopped() && e->tape().fast_load();
        e->tape_stop();
        e->run_frame();
        const bool wavl = e->load_wav(wpath);
        const bool wav = !e->wav_tape().stopped() && e->wav_tape().is_playing() && !e->tape().is_loaded();
        check("TPS-13", "a tape loaded after a Stop is not stopped: a TAP in real time plays at once, a fast one serves the trap, a WAV plays",
              ok && was && again && rt && again_fast && fast && wavl && wav);
    }
    {   // TPS-14
        auto e = ps_emu();
        const bool none = e->tape_deck_state() == S::None;
        e->load_tap(three, false);
        const bool playing = e->tape_deck_state() == S::Playing;
        e->tape_stop();
        const bool stopped = e->tape_deck_state() == S::Stopped;
        e->load_tap(three, true);
        const bool fast = e->tape_deck_state() == S::Fast;
        ps_serve(*e); ps_serve(*e); ps_serve(*e);
        const bool end_fast = e->tape_deck_state() == S::End;
        auto w = ps_emu(true);
        w->load_tap(three, false);
        w->tape_select_block(1);
        const bool waiting = w->tape_deck_state() == S::Waiting;
        auto r = ps_emu(true);
        r->load_tap(three, false);
        TapLoader::DeckState d;
        d.block = 1;
        d.phase = "done";
        std::string why;
        const bool restored = r->tape().restore_deck(d, why);
        const bool at_rest = restored && r->tape_deck_state() == S::Stopped && !r->tape().stopped();
        auto o = ps_emu(true);
        o->load_tap(three, false);
        o->tape().tick_realtime(UINT64_MAX / 8);
        const bool end_rt = o->tape_deck_state() == S::End;
        auto v = ps_emu();
        v->run_frame();
        v->load_wav(wpath);
        const bool wplay = v->tape_deck_state() == S::Playing;
        v->tape_stop();
        const bool wstop = v->tape_deck_state() == S::Stopped;
        v->tape_play();
        for (int i = 0; i < 20; ++i) v->run_frame();
        const bool wend = v->tape_deck_state() == S::End;
        check("TPS-14", "tape_deck_state(): None with no tape; Playing, Stopped, Fast, End (a fast deck at its end, a real-time TAP played out, a WAV past its last edge), "
                        "Waiting (held by auto play), and Stopped for a deck at rest",
              none && playing && stopped && fast && end_fast && waiting && at_rest && end_rt && wplay && wstop && wend,
              std::string(none ? "" : " none") + (playing ? "" : " playing") + (stopped ? "" : " stopped") + (fast ? "" : " fast") +
              (end_fast ? "" : " end_fast") + (waiting ? "" : " waiting") + (at_rest ? "" : " at_rest " + why) +
              (end_rt ? "" : " end_rt") + (wplay ? "" : " wplay") + (wstop ? "" : " wstop") + (wend ? "" : " wend"));
    }
    {   // TPS-15
        auto e = ps_emu();
        e->load_tap(three, false);
        e->tape_toggle_play();
        const bool a = e->tape_deck_state() == S::Stopped;
        e->tape_toggle_play();
        const bool b = e->tape_deck_state() == S::Playing;
        auto w = ps_emu(true);
        w->load_tap(three, false);
        w->tape_select_block(1);
        w->tape_toggle_play();
        const bool c = w->tape_deck_state() == S::Stopped;
        w->tape_toggle_play();
        const bool d = w->tape_deck_state() == S::Playing;
        auto f = ps_emu();
        f->load_tap(three, true);
        f->tape_toggle_play();
        const bool g = f->tape_deck_state() == S::Stopped;
        f->tape_toggle_play();
        const bool h = f->tape_deck_state() == S::Fast;
        auto r = ps_emu(true);
        r->load_tap(three, false);
        TapLoader::DeckState rest;
        rest.block = 1;
        rest.phase = "done";
        std::string why;
        r->tape().restore_deck(rest, why);
        r->tape_toggle_play();
        const bool i = r->tape_deck_state() == S::Playing;
        check("TPS-15", "tape_toggle_play(): Playing -> Stopped -> Playing; Waiting -> Stopped -> Playing; Fast -> Stopped -> Fast; a deck at rest starts playing",
              a && b && c && d && g && h && i,
              std::string(a ? "" : " a") + (b ? "" : " b") + (c ? "" : " c") + (d ? "" : " d") + (g ? "" : " g") + (h ? "" : " h") + (i ? "" : " i"));
    }
    {   // TPS-16
        // IN A,(C) with BC = 0xFFFE in a loop; A's bit 6 is the EAR input.
        auto edges_of = [&](bool stop) {
            auto e = ps_emu(false);
            e->load_tap(three, false);
            if (stop) e->tape_stop();
            const Bytes prog = {0xF3, 0xED, 0x78, 0x18, 0xFC};       // DI; IN A,(C); JR $-2
            for (size_t i = 0; i < prog.size(); ++i) e->mmu().write(uint16_t(0x8000 + i), prog[i]);
            auto r = e->cpu().get_registers();
            r.PC = 0x8000; r.SP = 0x9000; r.BC = 0xFFFE; r.IFF1 = r.IFF2 = 0;
            e->cpu().set_registers(r);
            const uint64_t t0 = e->monotonic_tstates();
            int edges = 0, last = -1;
            bool tape_ear_seen = false;
            while (e->monotonic_tstates() < t0 + 40000) {
                e->execute_single_instruction();
                if (e->beeper().tape_ear()) tape_ear_seen = true;
                if (e->cpu().pc() == 0x8003) {
                    const int bit = (e->cpu().get_registers().AF >> 8) & 0x40;
                    if (last >= 0 && bit != last) ++edges;
                    last = bit;
                }
            }
            return std::make_pair(edges, tape_ear_seen);
        };
        const auto playing = edges_of(false), stopped = edges_of(true);
        check("TPS-16", "port 0xFE bit 6 of a stopped real-time TAP shows no edge over 40000 T-states and the tape EAR line stays low; the same tape playing shows edges",
              playing.first >= 4 && stopped.first == 0 && !stopped.second,
              "playing=" + std::to_string(playing.first) + " stopped=" + std::to_string(stopped.first));
    }
}

int main() {
    std::printf("TAP container validation tests\n");
    std::printf("===============================================\n\n");

    std::error_code ec;
    make_root("jnext-tap-loader-test-");

    std::ostringstream log_out;
    auto log_sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(log_out);
    log_sink->set_pattern("%l %v");
    Log::emulator()->sinks().push_back(log_sink);

    // TAPC-01 — the positive control every rejection is measured against.
    {
        TapLoader t;
        const Loaded l = load_bytes("valid.tap", concat({header_block(), data_block()}), t);
        const TapBlock* b0 = t.peek_block();
        check("TAPC-01", "a well-formed two-block TAP loads, both blocks intact",
              l.ok && l.blocks == 2 && l.is_loaded && b0 && b0->flag == 0x00 &&
              b0->data.size() == 17 && b0->verify_checksum(),
              detail(l));
    }

    // TAPC-02 — a truncated tape: a complete header, then a data block cut
    // short. libspectrum rejects it and keeps none of the earlier blocks.
    {
        Bytes bytes = concat({header_block(), data_block()});
        bytes.resize(bytes.size() - 3);
        TapLoader t;
        const Loaded l = load_bytes("truncated.tap", bytes, t);
        check("TAPC-02", "a block running past end of file rejects the whole tape "
              "(libspectrum CORRUPT)",
              !l.ok && l.blocks == 0 && !l.is_loaded, detail(l));
    }

    // TAPC-03 — the first length field already overruns (the shape a random
    // file almost always has).
    {
        Bytes bytes(12, 0xAA);
        bytes[0] = 100;
        bytes[1] = 0;
        TapLoader t;
        const Loaded l = load_bytes("overrun.tap", bytes, t);
        check("TAPC-03", "first block declares 100 bytes, 10 follow: rejected",
              !l.ok && l.blocks == 0 && !l.is_loaded, detail(l));
    }

    // TAPC-04 — complete blocks followed by one stray byte.
    {
        TapLoader t;
        const Loaded l = load_bytes("dangling.tap",
                                    concat({header_block(), data_block(), {0x07}}), t);
        check("TAPC-04", "a 1-byte fragment after the last block is rejected "
              "(libspectrum CORRUPT)",
              !l.ok && l.blocks == 0 && !l.is_loaded, detail(l));
    }

    // TAPC-05 — no bytes at all: libspectrum reports no tape present.
    {
        TapLoader t;
        const Loaded l = load_bytes("empty.tap", {}, t);
        check("TAPC-05", "an empty file is rejected (libspectrum: no tape present)",
              !l.ok && !l.is_loaded, detail(l));
    }

    // TAPC-06 — structurally complete, but the header's checksum is wrong.
    {
        log_out.str("");
        TapLoader t;
        const Loaded l = load_bytes("badsum.tap", concat({header_block(false), data_block()}), t);
        const TapBlock* b0 = t.peek_block();
        const std::string log = log_out.str();
        check("TAPC-06", "a bad checksum in a complete block still loads, with a "
              "warning (a ROM tape-loading error, not a container error)",
              l.ok && l.blocks == 2 && b0 && !b0->verify_checksum() &&
              log.find("warning TAP: checksum mismatch") != std::string::npos &&
              log.find("error ") == std::string::npos,
              detail(l) + " log=" + log);
    }

    // TAPC-07 — a zero-length block is accepted by libspectrum, so it is not a
    // container error here either. (libspectrum keeps it as an empty third
    // block; jnext drops it with a warning, so only ">= 2" is the oracle's.)
    {
        TapLoader t;
        const Loaded l = load_bytes("zero-block.tap",
                                    concat({Bytes{0, 0}, header_block(), data_block()}), t);
        check("TAPC-07", "a zero-length block is not a container error",
              l.ok && l.is_loaded && l.blocks >= 2, detail(l));
    }

    // TAPC-08 — the rejection is an error log line naming the file and the
    // reason, so a user (and the frontends' "failed to load" exit) has
    // something to go on.
    {
        log_out.str("");
        Bytes bytes = concat({header_block(), data_block()});
        bytes.resize(bytes.size() - 3);
        TapLoader t;
        const bool ok = t.load(write_file("reason.tap", bytes));
        const std::string log = log_out.str();
        check("TAPC-08", "a rejected TAP logs one error naming the file and the overrun",
              !ok && log.find("error TAP: '") != std::string::npos &&
              log.find("reason.tap' is not a valid TAP file: block 1 at offset 21 "
                       "declares 7 bytes but only 4 remain") != std::string::npos,
              log);
    }

    // TAPC-09 — Emulator::load_tap(), the path both --load and the GUI Tape
    // menu take: a malformed tape fails and leaves the tape already in the
    // player untouched.
    {
        auto emu = std::make_unique<Emulator>();
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        const bool init_ok = emu->init(cfg);
        const bool good_ok = init_ok &&
            emu->load_tap(write_file("player-good.tap", concat({header_block(), data_block()})));
        const bool bad_ok =
            emu->load_tap(write_file("player-bad.tap", concat({header_block(), {0x07}})));
        char buf[96];
        std::snprintf(buf, sizeof(buf), "init=%d good=%d bad=%d blocks=%zu",
                      init_ok ? 1 : 0, good_ok ? 1 : 0, bad_ok ? 1 : 0,
                      emu->tape().block_count());
        check("TAPC-09", "Emulator::load_tap refuses a malformed tape; the loaded one stays",
              good_ok && !bad_ok && emu->tape().is_loaded() &&
              emu->tape().block_count() == 2, buf);
    }

    // TAPC-10/11 — a new tape replaces the tape that was in, whatever its
    // format: a TZX or WAV left attached kept the status bar, Rewind and
    // Eject on the old tape (the GUI shows TZX first).
    {
        // A TZX: header, then a $10 block — its ID, a 2-byte pause, and then
        // exactly a TAP block (2-byte length + body).
        const Bytes tzx_fixed = concat({{'Z', 'X', 'T', 'a', 'p', 'e', '!', 0x1A, 0x01, 0x14,
                                         0x10, 0xE8, 0x03}, data_block()});
        auto emu = std::make_unique<Emulator>();
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        const bool init_ok = emu->init(cfg);
        const bool tzx_ok = init_ok && emu->load_tzx(write_file("replace.tzx", tzx_fixed));
        const bool tap_ok = emu->load_tap(write_file("replace.tap",
                                                     concat({header_block(), data_block()})));
        char buf[96];
        std::snprintf(buf, sizeof(buf), "init=%d tzx=%d tap=%d tzx_loaded_after=%d",
                      init_ok ? 1 : 0, tzx_ok ? 1 : 0, tap_ok ? 1 : 0,
                      emu->tzx_tape().is_loaded() ? 1 : 0);
        check("TAPC-10", "Emulator::load_tap after a TZX ejects the TZX",
              tzx_ok && tap_ok && !emu->tzx_tape().is_loaded() && emu->tape().is_loaded(), buf);
    }
    {
        // A minimal 8-bit mono PCM WAV (44-byte header + 64 samples).
        Bytes wav = {'R', 'I', 'F', 'F', 100, 0, 0, 0, 'W', 'A', 'V', 'E',
                     'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 1, 0,
                     0x44, 0xAC, 0, 0, 0x44, 0xAC, 0, 0, 1, 0, 8, 0,
                     'd', 'a', 't', 'a', 64, 0, 0, 0};
        wav.resize(wav.size() + 64, 0x80);
        auto emu = std::make_unique<Emulator>();
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        const bool init_ok = emu->init(cfg);
        const bool wav_ok = init_ok && emu->load_wav(write_file("replace.wav", wav));
        const bool tap_ok = emu->load_tap(write_file("replace2.tap",
                                                     concat({header_block(), data_block()})));
        char buf[96];
        std::snprintf(buf, sizeof(buf), "init=%d wav=%d tap=%d wav_loaded_after=%d",
                      init_ok ? 1 : 0, wav_ok ? 1 : 0, tap_ok ? 1 : 0,
                      emu->wav_tape().is_loaded() ? 1 : 0);
        check("TAPC-11", "Emulator::load_tap after a WAV ejects the WAV",
              wav_ok && tap_ok && !emu->wav_tape().is_loaded() && emu->tape().is_loaded(), buf);
    }

    // TAPC-12 — the display name is the bare file name whatever separator the
    // host's own path syntax uses. g_root / name is built by std::filesystem, so
    // on Windows it holds backslashes (the form --load C:\... and a native file
    // dialog hand over); a name taken with rfind('/') came back as the whole
    // path. Oracle: the contract in tap_loader.h ("the tape filename (for UI
    // display)"), as std::filesystem::path::filename() defines it per host.
    {
        TapLoader t;
        const std::string full = write_file("native-separators.tap",
                                            concat({header_block(), data_block()}));
        const bool ok = t.load(full);
        check("TAPC-12", "a TAP loaded through a native-separator path reports its bare file name",
              ok && t.filename() == "native-separators.tap",
              "path=" + full + " filename=" + t.filename());
    }


    // ---- LD-BYTES fast-load trap (GH #395) -------------------------------
    // The trap sits at LD-BREAK 0x056B, where every LD-BYTES entry converges
    // (FUSE traps the same spot: opcodes_base.c RET NZ -> tape_load_trap()).
    // Oracles: the 48K ROM listing, and the REAL ROM executed by the CPU on
    // the same block fed by jnext's own real-time player (the CPU is pinned by
    // FUSE's 1356 opcode tests). Fixtures are synthetic bytes of our own.
    {
        using namespace ldrig;
        const Bytes pl = {1, 2, 3, 4, 5};
        const uint8_t chk = static_cast<uint8_t>(0xFF ^ 1 ^ 2 ^ 3 ^ 4 ^ 5);
        auto mk = [&](Case c, const char* name, const Bytes& tap) { c.path = write_file(name, tap); return c; };
        auto both = [&](const Case& c, Result& rt, Result& fa) {
            rt = run(c, false, 500);
            fa = run(c, true, 20);
        };
        auto d = [&](const Result& rt, const Result& fa) {
            std::string why;
            const bool same = same_state(rt, fa, &why);
            char b[160];
            std::snprintf(b, sizeof(b), "rt:reached=%d f=%d AF=%04x AF'=%04x BC=%04x DE=%04x HL=%04x IX=%04x | "
                          "fast:reached=%d AF=%04x AF'=%04x BC=%04x DE=%04x HL=%04x IX=%04x same=%d(%s)",
                          rt.reached, rt.frames, rt.r.AF, rt.r.AF2, rt.r.BC, rt.r.DE, rt.r.HL, rt.r.IX,
                          fa.reached, fa.r.AF, fa.r.AF2, fa.r.BC, fa.r.DE, fa.r.HL, fa.r.IX, same, why.c_str());
            return std::string(b);
        };
        const Bytes good = tap_block(0xFF, pl);

        {   // TAPC-13
            Case c = mk(Case{}, "t13.tap", good);
            Result f = run(c, true, 20);
            check("TAPC-13", "fast load serves a caller that enters LD-BYTES at 0x0562 (past 0x0556)",
                  f.built && f.reached && carry(f) && f.mem[0] == 1 && f.mem[4] == 5 && f.at_end,
                  "reached=" + std::to_string(f.reached));
        }
        {   // TAPC-14
            Case c; c.mt = MachineType::ZX128K; c.rom1_128 = true;
            c = mk(c, "t14.tap", good);
            Result f = run(c, true, 20);
            check("TAPC-14", "same on ZX128K with ROM 1 (the 48K BASIC ROM) paged",
                  f.built && f.reached && carry(f) && f.mem[0] == 1 && f.mem[4] == 5 && f.at_end,
                  "reached=" + std::to_string(f.reached));
        }
        {   // TAPC-15
            Case c; c.entry = 0x0556; c.bordcr = 0x10;
            c = mk(c, "t15.tap", good);
            Result f = run(c, true, 20);
            check("TAPC-15", "an entry at 0x0556 returns through SA/LD-RET: EI executed, border restored from BORDCR",
                  f.built && f.reached && carry(f) && f.mem[4] == 5 && f.r.IFF1 == 1 && f.border == 2,
                  "iff1=" + std::to_string(f.r.IFF1) + " border=" + std::to_string(f.border));
        }
        {   // TAPC-16
            Case c = mk(Case{}, "t16.tap", good);
            Result rt, fa; both(c, rt, fa);
            check("TAPC-16", "success: fast load leaves the registers the ROM leaves (AF 0093, AF' 2165, BC B021, L=checksum, DE 0)",
                  same_state(rt, fa) && fa.r.AF == 0x0093 && fa.r.AF2 == 0x2165 && fa.r.BC == 0xB021 &&
                  fa.r.HL == chk && fa.r.DE == 0 && fa.r.IX == 0xA005, d(rt, fa));
        }
        {   // TAPC-17
            Case c = mk(Case{}, "t17.tap", tap_block(0xFF, pl, false));
            Result rt, fa; both(c, rt, fa);
            check("TAPC-17", "bad checksum: carry clear, payload written, same state as the ROM",
                  same_state(rt, fa) && !carry(fa) && fa.mem[4] == 5, d(rt, fa));
        }
        {   // TAPC-18
            Case c; c.flag = 0x00; c.de = 17; c.prefill = Bytes(8, 0xEE);
            c = mk(c, "t18.tap", concat({good, tap_block(0xFF, {9})}));
            Result rt, fa; both(c, rt, fa);
            Result f2 = fa;
            check("TAPC-18", "flag mismatch: carry clear, nothing written, block consumed, same state as the ROM",
                  same_state(rt, fa) && !carry(fa) && fa.mem[0] == 0xEE && fa.block == 1, d(rt, fa));
            (void)f2;
        }
        {   // TAPC-19
            Case c; c.de = 3; c.prefill = Bytes(8, 0xEE);
            c = mk(c, "t19.tap", good);
            Result rt, fa; both(c, rt, fa);
            check("TAPC-19", "DE shorter than the payload: DE bytes written, carry clear (parity takes the next byte)",
                  same_state(rt, fa) && !carry(fa) && fa.mem[2] == 3 && fa.mem[3] == 0xEE, d(rt, fa));
        }
        {   // TAPC-20
            Case c; c.de = 8;
            c = mk(c, "t20.tap", good);
            Result rt, fa; both(c, rt, fa);
            check("TAPC-20", "DE longer than the payload: payload+checksum written, DE reduced, carry clear, B=0, L=1",
                  same_state(rt, fa) && !carry(fa) && fa.mem[5] == chk && fa.r.DE == 2 &&
                  (fa.r.BC >> 8) == 0 && (fa.r.HL & 0xFF) == 1, d(rt, fa));
        }
        {   // TAPC-21
            Case c; c.load = false; c.prefill = Bytes(pl);
            c = mk(c, "t21.tap", good);
            Result rt, fa; both(c, rt, fa);
            check("TAPC-21", "VERIFY against matching memory: carry set, memory untouched",
                  same_state(rt, fa) && carry(fa) && fa.mem[0] == 1 && fa.mem[4] == 5, d(rt, fa));
        }
        {   // TAPC-22
            Case c; c.load = false; c.prefill = Bytes{1, 2, 9, 4, 5};
            c = mk(c, "t22.tap", good);
            Result rt, fa; both(c, rt, fa);
            check("TAPC-22", "VERIFY with one byte differing: carry clear, memory untouched",
                  same_state(rt, fa) && !carry(fa) && fa.mem[2] == 9, d(rt, fa));
        }
        {   // TAPC-23
            Case cc; cc.mt = MachineType::ZX128K; cc = mk(cc, "t23.tap", good);
            auto emu = std::make_unique<Emulator>();
            EmulatorConfig cfg; cfg.type = cc.mt; cfg.rewind_buffer_frames = 0;
            cfg.sd_card_image = sd_image(); cfg.sd_card_readonly = true;
            bool ok = emu->init(cfg) && emu->load_tap(cc.path, true);
            emu->mmu().write(0x9000, 0x00); emu->mmu().write(0x9001, 0x80);
            auto r = emu->cpu().get_registers();
            r.PC = 0x056B; r.SP = 0x9000; r.AF = 0x0040; r.IFF1 = r.IFF2 = 0;
            emu->cpu().set_registers(r);
            emu->run_frame();
            check("TAPC-23", "ROM 0 (128 editor) paged at 0x056B: no trap, the tape is not touched",
                  ok && emu->tape().current_block() == 0, "block=" + std::to_string(emu->tape().current_block()));
        }
        {   // TAPC-24
            Case cc = mk(Case{}, "t24.tap", good);
            auto emu = std::make_unique<Emulator>();
            EmulatorConfig cfg; cfg.type = cc.mt; cfg.rewind_buffer_frames = 0;
            cfg.sd_card_image = sd_image(); cfg.sd_card_readonly = true;
            bool ok = emu->init(cfg) && emu->load_tap(cc.path, true);
            emu->mmu().write(0x8000, 0x18); emu->mmu().write(0x8001, 0xFE);
            emu->mmu().write(0x9000, 0x00); emu->mmu().write(0x9001, 0x80);
            auto r = emu->cpu().get_registers();
            r.PC = 0x056B; r.SP = 0x9000; r.AF = 0x0000; r.IFF1 = r.IFF2 = 0;
            emu->cpu().set_registers(r);
            emu->run_frame();
            check("TAPC-24", "LD-BREAK with Z clear: the ROM's RET NZ is taken, no trap",
                  ok && emu->tape().current_block() == 0 && emu->cpu().pc() == 0x8000,
                  "block=" + std::to_string(emu->tape().current_block()) + " pc=" + std::to_string(emu->cpu().pc()));
        }
        {   // TAPC-25
            // Only the first signature (0x056B) present, the second (0x05DF) not:
            // an image of some other ROM that happens to match there. Control: both.
            auto trapped = [&](bool second) {
                auto emu = std::make_unique<Emulator>();
                EmulatorConfig cfg; cfg.type = MachineType::ZX48K; cfg.rewind_buffer_frames = 0;
                const bool ok = emu->init(cfg) && emu->load_tap(write_file("t25.tap", good), true);
                std::vector<uint8_t> boot(0x2000, 0x00);
                const uint8_t a[4] = {0xC0, 0xCD, 0xE7, 0x05}, b[4] = {0x7C, 0xFE, 0x01, 0xC9};
                for (int i = 0; i < 4; ++i) { boot[0x056B + i] = a[i]; if (second) boot[0x05DF + i] = b[i]; }
                emu->mmu().set_boot_rom(boot.data(), boot.size());
                emu->mmu().set_boot_rom_enabled(true);
                emu->mmu().write(0x9000, 0x00); emu->mmu().write(0x9001, 0x80);
                auto r = emu->cpu().get_registers();
                r.PC = 0x056B; r.SP = 0x9000; r.AF = 0x0040; r.AF2 = 0xFF01; r.IX = 0xA000; r.DE = 5;
                r.IFF1 = r.IFF2 = 0;
                emu->cpu().set_registers(r);
                emu->run_frame();
                return ok ? int(emu->tape().current_block()) : -1;
            };
            const int both = trapped(true), first_only = trapped(false);
            check("TAPC-25", "the identity check needs both signatures: only the 0x056B one is not the 48K LD-BYTES",
                  both == 1 && first_only == 0,
                  "both=" + std::to_string(both) + " first_only=" + std::to_string(first_only));
        }
        {   // PFXCH-TAP-01 (GH #584)
            // 65 DD at 0x052A..0x056A end a slot right after a prefix M1 with PC = 0x056B and the prefix
            // pending: the middle of an instruction, so LD-BREAK must not trap. Control: entered at 0x056B.
            auto trapped = [&](uint16_t pc) {
                auto emu = std::make_unique<Emulator>();
                EmulatorConfig cfg; cfg.type = MachineType::ZX48K; cfg.rewind_buffer_frames = 0;
                const bool ok = emu->init(cfg) && emu->load_tap(write_file("tpfx.tap", good), true);
                std::vector<uint8_t> boot(0x2000, 0x00);
                const uint8_t a[4] = {0xC0, 0xCD, 0xE7, 0x05}, b[4] = {0x7C, 0xFE, 0x01, 0xC9};
                for (int i = 0; i < 4; ++i) { boot[0x056B + i] = a[i]; boot[0x05DF + i] = b[i]; }
                for (int i = 0x052A; i <= 0x056A; ++i) boot[i] = 0xDD;
                emu->mmu().set_boot_rom(boot.data(), boot.size());
                emu->mmu().set_boot_rom_enabled(true);
                emu->mmu().write(0x9000, 0x00); emu->mmu().write(0x9001, 0x80);
                auto r = emu->cpu().get_registers();
                r.PC = pc; r.SP = 0x9000; r.AF = 0x0040; r.AF2 = 0xFF01; r.IX = 0xA000; r.DE = 5;
                r.IFF1 = r.IFF2 = 0;
                emu->cpu().set_registers(r);
                emu->run_frame();
                return ok ? int(emu->tape().current_block()) : -1;
            };
            const int inside = trapped(0x052A), control = trapped(0x056B);
            check("PFXCH-TAP-01", "LD-BREAK reached as the byte after a cut DD run (prefix pending) does not trap; the same address as an instruction start does",
                  inside == 0 && control == 1,
                  "inside=" + std::to_string(inside) + " control=" + std::to_string(control));
        }
        {   // TAPC-26
            // A pass through LD-BREAK with no tape must not touch memory the
            // debugger watches: a READ watchpoint inside the 0x05DF signature
            // (never executed by this run) stays quiet.
            auto emu = std::make_unique<Emulator>();
            EmulatorConfig cfg; cfg.type = MachineType::ZX48K; cfg.rewind_buffer_frames = 0;
            cfg.sd_card_image = sd_image(); cfg.sd_card_readonly = true;
            const bool ok = emu->init(cfg);
            emu->debug_state().set_clients_attached(true);
            emu->debug_state().set_live_raster(true);
            emu->debug_state().breakpoints().add_watchpoint(0x05E0, WatchType::READ);
            auto r = emu->cpu().get_registers();
            r.PC = 0x056B; r.SP = 0x9000; r.AF = 0x0040; r.IFF1 = r.IFF2 = 0;
            emu->cpu().set_registers(r);
            emu->run_frame();
            check("TAPC-26", "an LD-BREAK pass with no tape attached trips no read watchpoint (no identity read)",
                  ok && !emu->debug_state().paused(),
                  "paused=" + std::to_string(emu->debug_state().paused()));
        }
        {   // TAPC-27
            // With a fast tape attached and the load served by the trap, the identity
            // check runs: it must not trip a READ watchpoint inside its signature
            // (0x05E0 is never executed by this run, so only the check reads it).
            Case c = mk(Case{}, "t27.tap", good);
            auto emu = std::make_unique<Emulator>();
            EmulatorConfig cfg; cfg.type = MachineType::ZX48K; cfg.rewind_buffer_frames = 0;
            cfg.sd_card_image = sd_image(); cfg.sd_card_readonly = true;
            const bool ok = emu->init(cfg) && emu->load_tap(c.path, true);
            Bytes code = caller(c);
            const uint16_t jr = uint16_t(0x8000 + code.size());
            code.push_back(0x18); code.push_back(0xFE);
            for (size_t i2 = 0; i2 < code.size(); ++i2) emu->mmu().write(uint16_t(0x8000 + i2), code[i2]);
            emu->debug_state().set_clients_attached(true);
            emu->debug_state().set_live_raster(true);
            emu->debug_state().breakpoints().add_watchpoint(0x05E0, WatchType::READ);
            auto r = emu->cpu().get_registers();
            r.PC = 0x8000; r.SP = 0x9000; r.IFF1 = r.IFF2 = 0;
            emu->cpu().set_registers(r);
            for (int f = 0; f < 10 && emu->cpu().pc() != jr; ++f) emu->run_frame();
            check("TAPC-27", "a trap-served LD-BREAK pass trips no read watchpoint on the identity bytes (peek, not read)",
                  ok && emu->tape().current_block() == 1 && emu->cpu().pc() == jr && !emu->debug_state().paused(),
                  "blk=" + std::to_string(emu->tape().current_block()) + " paused=" + std::to_string(emu->debug_state().paused()));
        }
    }

    // TAPW-01 / TAPW-02 (GH #392) - a tape with one anomaly per 2 bytes (a 256 MiB
    // zip of zeros was 134 million warnings, ~10 GB of stderr). Oracle: this
    // header's own contract that anomalies are non-fatal and reported through
    // `warn`; the cap (TapLoader::kMaxWarnings = 20) is the new rule.
    {
        Bytes zeros(200000, 0);   // 100000 zero-length blocks
        std::vector<TapBlock> blocks;
        std::vector<std::string> warns;
        const bool ok = TapLoader::parse_blocks(zeros, blocks,
            [&warns](const std::string& m) { warns.push_back(m); });
        check("TAPW-01", "100000 zero-length blocks parse, and warn 20 times plus one summary counting the rest",
              ok && warns.size() == TapLoader::kMaxWarnings + 1 &&
                  warns.back().find("99980 more warnings suppressed") != std::string::npos,
              "warnings=" + std::to_string(warns.size()) + (warns.empty() ? "" : " last=" + warns.back()));
    }
    {
        Bytes zeros(10, 0);   // 5 zero-length blocks
        std::vector<TapBlock> blocks;
        std::vector<std::string> warns;
        const bool ok = TapLoader::parse_blocks(zeros, blocks,
            [&warns](const std::string& m) { warns.push_back(m); });
        check("TAPW-02", "5 zero-length blocks (under the cap) are each reported and no summary is added",
              ok && warns.size() == 5 && warns.back().find("suppressed") == std::string::npos,
              "warnings=" + std::to_string(warns.size()));
    }

    // TAPW-03 (GH #392) - a block-count ceiling bounds the memory a
    // degenerate tape can take (40 bytes per TapBlock for 4 bytes of file).
    // Oracle: TapLoader::kMaxBlocks (1 Mi); real tapes hold thousands.
    {
        Bytes tape;
        tape.reserve((TapLoader::kMaxBlocks + 1) * 4);
        for (size_t i = 0; i < TapLoader::kMaxBlocks; ++i) tape.insert(tape.end(), {2, 0, 0, 0});
        std::vector<TapBlock> blocks;
        std::string err;
        const bool at_cap = TapLoader::parse_blocks(tape, blocks, {}, &err);
        const size_t n = blocks.size();
        tape.insert(tape.end(), {2, 0, 0, 0});
        const bool over = TapLoader::parse_blocks(tape, blocks, {}, &err);
        check("TAPW-03", "a tape of exactly 1 Mi blocks loads; one more block is refused naming the limit",
              at_cap && n == TapLoader::kMaxBlocks && !over && blocks.empty() &&
                  err.find("more than 1048576 blocks") != std::string::npos, err);
    }
    // TAPW-04 - the checksum-mismatch warning is capped like the zero-length one.
    {
        Bytes bad;   // 50000 blocks "02 00 00 01": flag 0, checksum 1 (wrong)
        for (int i = 0; i < 50000; ++i) bad.insert(bad.end(), {2, 0, 0, 1});
        std::vector<TapBlock> blocks;
        std::vector<std::string> warns;
        const bool ok = TapLoader::parse_blocks(bad, blocks,
            [&warns](const std::string& m) { warns.push_back(m); });
        check("TAPW-04", "50000 bad-checksum blocks warn 20 times plus one summary counting the rest",
              ok && warns.size() == TapLoader::kMaxWarnings + 1 &&
                  warns.back().find("49980 more warnings suppressed") != std::string::npos,
              "warnings=" + std::to_string(warns.size()));
    }

    {   // TAPP-01..03 (GH #401): path() is the absolute host path, beside the bare filename()
        namespace fs = std::filesystem;
        const fs::path cwd0 = fs::current_path();
        fs::create_directories(g_root / "sub");
        write_file("p1.tap", concat({header_block(), data_block()}));
        Bytes wav = {'R', 'I', 'F', 'F', 100, 0, 0, 0, 'W', 'A', 'V', 'E',
                     'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 1, 0,
                     0x44, 0xAC, 0, 0, 0x44, 0xAC, 0, 0, 1, 0, 8, 0,
                     'd', 'a', 't', 'a', 64, 0, 0, 0};
        wav.resize(wav.size() + 64, 0x80);
        write_file("p1.wav", wav);
        fs::current_path(g_root);

        TapLoader t;
        const bool tok = t.load("p1.tap");                       // a RELATIVE name
        const fs::path tp = fs::u8path(t.path());
        const bool t_abs = tok && tp.is_absolute() && fs::equivalent(tp, g_root / "p1.tap") &&
                           t.filename() == "p1.tap";
        t.eject();
        check("TAPP-01", "TapLoader::path() is the absolute path of a relatively-loaded file "
              "(filename() stays the bare name) and eject() empties it",
              t_abs && t.path().empty(), t.path());

        WavLoader w;
        const bool wok = w.load("p1.wav");
        const fs::path wp = fs::u8path(w.path());
        const bool w_abs = wok && wp.is_absolute() && fs::equivalent(wp, g_root / "p1.wav") &&
                           w.filename() == "p1.wav";
        const bool failed_reload = !w.load("no-such-file.wav");
        const bool cleared_by_reload = w.path().empty();
        const bool again = w.load("p1.wav");
        w.eject();
        check("TAPP-02", "WavLoader::path() is absolute for a relative load, empty after a FAILED reload, "
              "and empty after eject()",
              w_abs && failed_reload && cleared_by_reload && again && w.path().empty(), w.path());

        TapLoader n;
        const bool nok = n.load("sub/./../p1.tap");
        const std::string np = n.path();
        const std::string ah = jnext::absolute_host_path("sub/./../p1.tap");
        bool dots = false;
        for (const auto& el : fs::u8path(ah)) {
            if (el == "." || el == "..") dots = true;
        }
        check("TAPP-03", "a path with ./ and ../ components is recorded absolute and lexically normalised "
              "(no . or .. element) and still names the file",
              nok && np == ah && fs::u8path(ah).is_absolute() && !dots &&
                  fs::u8path(ah) == fs::u8path(ah).lexically_normal() &&
                  fs::equivalent(fs::u8path(ah), g_root / "p1.tap"), ah);
        fs::current_path(cwd0);
    }


    // ---- The deck's position, for a .jns (GH #402) ------------------------
    // No hardware counterpart (a host deck). Oracle for every behaviour row:
    // the UNINTERRUPTED deck. A restored deck, ticked as the original is, must
    // put the same level on the EAR line at every step and end in the same
    // state. The validation rows' oracle is the bounds rule in the plan
    // (restore_deck refuses what the player could not reach, and changes nothing).
    {
        const Bytes tap3 = concat({header_block(), data_block(), tap_block(0xFF, {9, 8, 7})});
        const std::string tap3_path = write_file("deck3.tap", tap3);
        const uint64_t steps[] = {1, 3, 7, 59, 853, 1710, 2168, 5, 400, 64};
        auto lockstep = [&](TapLoader& a, TapLoader& b, uint64_t total, bool& same) {
            uint64_t done = 0;
            size_t i = 0;
            while (done < total) {
                const uint64_t st = steps[i++ % (sizeof(steps) / sizeof(steps[0]))];
                if (a.tick_realtime(st) != b.tick_realtime(st)) { same = false; return; }
                done += st;
            }
        };

        {   // TAPD-01: mid-DATA of block 1, across the pause and the next block's pilot
            TapLoader a, b;
            bool ok = a.load(tap3_path) && b.load(tap3_path);
            a.start_realtime_playback();
            while (ok && !(a.deck_state().phase == "data" && a.current_block() == 1 &&
                           a.deck_state().byte >= 2))
                a.tick_realtime(997);
            std::string why;
            const bool restored = ok && b.restore_deck(a.deck_state(), why);
            const bool equal_at_restore = a.deck_state() == b.deck_state();
            bool same = true;
            lockstep(a, b, 14000000, same);
            check("TAPD-01", "a deck restored mid-DATA of block 1 puts the same EAR level as the original at every step "
                  "through the pause and the next block's pilot, and ends in the same state",
                  ok && restored && equal_at_restore && same && a.deck_state() == b.deck_state() &&
                  a.deck_state().block == 3, why);
        }
        {   // TAPD-02: the pause after the last block, and a deck held at a gap
            TapLoader a, b;
            bool ok = a.load(tap3_path) && b.load(tap3_path);
            a.start_realtime_playback();
            while (ok && !(a.current_block() == 3 && a.deck_state().phase == "pause")) a.tick_realtime(997);
            std::string why;
            const bool r1 = ok && b.restore_deck(a.deck_state(), why);
            bool same1 = true;
            lockstep(a, b, 4000000, same1);
            const bool ended = !a.is_playing() && !b.is_playing() && a.deck_state() == b.deck_state();

            TapLoader c, d;
            ok = c.load(tap3_path) && d.load(tap3_path);
            c.set_gap_hold(true);
            c.start_realtime_playback();
            while (ok && !c.is_held()) c.tick_realtime(997);
            const bool r2 = ok && d.restore_deck(c.deck_state(), why);
            const bool held_both = c.is_held() && d.is_held() && !d.is_playing() && d.current_block() == 1;
            c.resume();
            d.resume();
            bool same2 = true;
            lockstep(c, d, 3000000, same2);
            check("TAPD-02", "a deck restored in the pause after the last block ends like the original, and a deck "
                  "restored held at a gap is held and, resumed, plays the same EAR timeline",
                  ok && r1 && same1 && ended && r2 && held_both && same2 && c.deck_state() == d.deck_state(), why);
        }
        {   // TAPD-03..06: positions the player cannot reach are refused and change nothing
            TapLoader t;
            t.load(tap3_path);
            t.start_realtime_playback();
            for (int i = 0; i < 100; ++i) t.tick_realtime(1000);
            const TapLoader::DeckState before = t.deck_state();
            std::string why;

            TapLoader::DeckState d = before;
            d.phase = "pause";                             // no phase check can refuse it for another reason
            d.block = 4;                                   // the tape has 3 blocks
            const bool r3 = t.restore_deck(d, why);
            check("TAPD-03", "restore_deck refuses a block past the tape (3 blocks, block 4) and leaves the deck unchanged",
                  !r3 && t.deck_state() == before, why);

            d = before;
            d.phase = "data";
            d.block = 3;                                   // == block_count: nothing to play
            const bool r4 = t.restore_deck(d, why);
            check("TAPD-04", "restore_deck refuses phase 'data' with no block left to play (block == block_count)",
                  !r4 && t.deck_state() == before, why);

            d = before;
            d.phase = "data";
            d.block = 1;
            d.byte = 1 + 5 + 1;                            // flag + 5 data bytes + checksum: indices 0..6
            const bool r5 = t.restore_deck(d, why);
            d.byte = 6;
            const bool r5ok = t.restore_deck(d, why);      // the last valid index is accepted
            t.restore_deck(before, why);
            check("TAPD-05", "restore_deck refuses a byte index past flag + data + checksum and accepts the last one",
                  !r5 && r5ok && t.deck_state() == before, why);

            d = before;
            d.phase = "warp";
            const bool r6a = t.restore_deck(d, why);
            d = before;
            d.playing = true;
            d.held = true;
            const bool r6b = t.restore_deck(d, why);
            d = before;
            d.bit = 8;
            const bool r6c = t.restore_deck(d, why);
            TapLoader empty;
            const bool r6d = empty.restore_deck(before, why);
            check("TAPD-06", "restore_deck refuses an unknown phase, a deck both playing and held, a bit past 7, "
                  "and any state when no tape is loaded; none changes the deck",
                  !r6a && !r6b && !r6c && !r6d && t.deck_state() == before, why);
        }
        {   // TAPD-07
            TapLoader t;
            const bool ok = t.load(tap3_path);
            const std::string want = sdcard::sha256_hex(tap3);
            const std::string got = t.sha256();
            t.eject();
            check("TAPD-07", "TapLoader::sha256() is the SHA-256 of the bytes load() parsed, and empty after eject()",
                  ok && !want.empty() && got == want && t.sha256().empty(), got);
        }
        {   // WAVD-01 / WAVD-02: a WAV of 4000 samples toggling every 5 samples
            Bytes wav = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E',
                         'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 1, 0,
                         0x44, 0xAC, 0, 0, 0x44, 0xAC, 0, 0, 1, 0, 8, 0,
                         'd', 'a', 't', 'a', 0xA0, 0x0F, 0, 0};
            for (int i = 0; i < 4000; ++i) wav.push_back(((i / 5) & 1) ? 0xC0 : 0x40);
            const std::string wpath = write_file("deck.wav", wav);
            WavLoader a, b;
            const bool ok = a.load(wpath) && b.load(wpath);
            const uint64_t t0 = 100000;
            a.start_playback(t0 + 33);
            const uint64_t now = t0 + 10000;                  // ~126 samples in
            const uint64_t shift = 123457;                    // B's clock is re-based
            std::string why;
            const bool restored = ok && b.restore_deck(a.deck_state(now), now + shift, why);
            bool same = true;
            int edges = 0;
            uint8_t prev = a.get_ear_bit(now);
            for (int i = 0; i < 200; ++i) {
                const uint64_t t = now + 37u * static_cast<uint64_t>(i);
                const uint8_t ea = a.get_ear_bit(t), eb = b.get_ear_bit(t + shift);
                if (ea != eb) same = false;
                if (ea != prev) ++edges;
                prev = ea;
            }
            check("WAVD-01", "a WAV deck restored onto a clock re-based by 123457 T returns the original's EAR level for 200 "
                  "sample times after the restore (the playing flag and the start travel as a distance from now)",
                  ok && restored && b.is_playing() && same && edges >= 4 && a.deck_state(now) == b.deck_state(now + shift), why);

            const std::string want = sdcard::sha256_hex(wav);
            const std::string got = a.sha256();
            const bool failed = !a.load("no-such-deck.wav");
            check("WAVD-02", "WavLoader::sha256() is the SHA-256 of the bytes load() read, empty after a FAILED reload "
                  "and after eject()",
                  ok && got == want && failed && a.sha256().empty() && (b.eject(), b.sha256().empty()), got);
        }
        {   // TAPD-08 (case 1 and 1b): hand over to fast loading without cutting a block
            TapLoader a, b;
            bool ok = a.load(tap3_path) && b.load(tap3_path);
            a.start_realtime_playback();
            while (ok && !(a.deck_state().phase == "data" && a.current_block() == 1 &&
                           a.deck_state().byte >= 2))
                a.tick_realtime(997);
            std::string why;
            const bool restored = ok && b.restore_deck(a.deck_state(), why);
            b.set_fast_load(false);
            const bool immediate = b.handover_to_fast_at_gap();      // mid-block: must wait
            bool same = true, switched = false;
            uint64_t guard = 0;
            size_t i = 0;
            while (guard < 14000000 && !switched) {
                const uint64_t st = steps[i++ % (sizeof(steps) / sizeof(steps[0]))];
                if (a.tick_realtime(st) != b.tick_realtime(st)) same = false;
                guard += st;
                switched = b.fast_load();
            }
            // The gap boundary: A starts block 2's pilot, B stands before block 2, fast, stopped.
            const bool at_gap = switched && !b.is_playing() && b.current_block() == 2 &&
                                a.is_playing() && a.current_block() == 2 &&
                                a.deck_state().phase == "leader" && !b.handover_pending();

            // 1b: a deck at a boundary (held) turns fast at once.
            TapLoader c, d;
            ok = c.load(tap3_path) && d.load(tap3_path);
            c.set_gap_hold(true);
            c.start_realtime_playback();
            while (ok && !c.is_held()) c.tick_realtime(997);
            const bool r2 = ok && d.restore_deck(c.deck_state(), why);
            d.set_fast_load(false);
            const bool now_fast = d.handover_to_fast_at_gap();
            check("TAPD-08", "a real-time deck handed over to fast loading mid-block plays the original's EAR levels to the "
                  "end of the block and its pause, then stands before the next block, fast and stopped, while the original "
                  "starts that block's pilot; a deck already at a boundary (held) turns fast at once at the same block",
                  ok && restored && !immediate && same && at_gap && r2 && now_fast && d.fast_load() &&
                  !d.is_held() && !d.is_playing() && d.current_block() == 1, why);
        }
        {   // TAPD-09 (case 2)
            TapLoader t;
            const bool ok = t.load(tap3_path);
            t.next_block();                                   // the fast cursor stands before block 1
            t.start_realtime_from_fast(true);
            const bool held = t.is_held() && !t.is_playing() && !t.fast_load() && t.current_block() == 1;
            t.resume();
            const bool resumed = t.is_playing() && t.deck_state().phase == "leader" && t.current_block() == 1;
            TapLoader u;
            u.load(tap3_path);
            u.next_block();
            u.start_realtime_from_fast(false);
            const bool playing = u.is_playing() && !u.is_held() && u.deck_state().phase == "leader" &&
                                 u.current_block() == 1 && !u.fast_load();
            check("TAPD-09", "starting real time from the fast position at block 1: held, it waits at block 1 and resume() plays that "
                  "block's pilot; not held, it plays that block's pilot at once",
                  ok && held && resumed && playing, {});
        }
        {   // TPOL-01
            TapePollDetector d;
            uint64_t t = 5000;
            for (int i = 0; i < 40; ++i) { d.on_read(t); t += 59; }
            TapePollDetector e;
            e.restore(d.snapshot());
            bool same = true;
            for (uint64_t at = t - 59; at <= t + 1200; at += 120)
                if (d.polling(at) != e.polling(at)) same = false;
            const bool polling_before = d.polling(t - 59) && e.polling(t - 59);
            // The same next reads give the same answers on both.
            uint64_t u = t + 400;
            for (int i = 0; i < 5; ++i) {
                d.on_read(u);
                e.on_read(u);
                if (d.polling(u) != e.polling(u)) same = false;
                u += 59;
            }
            // A far read starts a new run on both.
            d.on_read(u + 5000);
            e.on_read(u + 5000);
            const bool fresh = !d.polling(u + 5000) && !e.polling(u + 5000);
            TapePollDetector z;
            z.restore(TapePollDetector{}.snapshot());
            check("TPOL-01", "a poll detector restored from a snapshot answers polling() like the original at 11 times "
                  "and through the same next reads; a fresh snapshot restores to the idle detector",
                  polling_before && same && fresh && !z.polling(0), {});
        }
    }

    // ---- Fast-load pacing: a tape nobody reads stops the sprint (GH #408) ---
    // No hardware counterpart: Emulator::fastload_active() is host pacing (the
    // Qt frontend's 200-frame burst, the SDL frontend's skipped delay). Oracle:
    // FUSE's timer_fastloading_active() (timer/timer.c:198), which sprints only
    // while the tape PLAYS or the phantom typist is active - never because a
    // tape is merely in the deck - plus the bounds jnext adds for its trap-
    // served loads: FASTLOAD_TAPE_IDLE_FRAMES after the attach or the last
    // trapped block, and PhantomTypist::FASTLOAD_WAIT_FRAMES of waiting.
    {
        using ldrig::sd_image;
        // A BASIC program header (type 0, no autostart) + its data: `10 REM`.
        auto basic_prog = [](const char* name10) {
            const Bytes line = {0x00, 0x0A, 0x02, 0x00, 0xEA, 0x0D};
            Bytes h = {0};
            for (int i = 0; i < 10; ++i) h.push_back(static_cast<uint8_t>(name10[i]));
            const uint8_t n = static_cast<uint8_t>(line.size());
            h.insert(h.end(), {n, 0, 0x00, 0x80, n, 0});
            return concat({tap_block(0x00, h), tap_block(0xFF, line)});
        };
        // Two programs on one tape: LOAD "" reads the first, the second stays.
        const std::string two_progs = write_file("gh408-two.tap",
            concat({basic_prog("PROG1     "), basic_prog("PROG2     ")}));
        auto boot48 = [&](std::unique_ptr<Emulator>& emu) {
            emu = std::make_unique<Emulator>();
            EmulatorConfig cfg; cfg.type = MachineType::ZX48K; cfg.rewind_buffer_frames = 0;
            cfg.sd_card_image = sd_image(); cfg.sd_card_readonly = true;
            return emu->init(cfg);
        };
        // A program that never reads the keyboard: DI; JR $.
        auto park = [](Emulator& e) {
            e.mmu().write(0x8000, 0xF3);
            e.mmu().write(0x8001, 0x18);
            e.mmu().write(0x8002, 0xFE);
            auto r = e.cpu().get_registers();
            r.PC = 0x8001; r.SP = 0x9000; r.IFF1 = r.IFF2 = 0;
            e.cpu().set_registers(r);
        };
        const int idle = static_cast<int>(Emulator::FASTLOAD_TAPE_IDLE_FRAMES);
        const auto J  = Keyboard::AutoKey{6, 3, -1, -1, 5};
        const auto QQ = Keyboard::AutoKey{5, 0, 7, 1, 5};
        const auto EN = Keyboard::AutoKey{6, 0, -1, -1, 5};

        std::unique_ptr<Emulator> emu;
        // TAPF-01..03: the startup --load path on a 48K, the real ROM typing.
        bool ok = boot48(emu) && emu->load_tap(two_progs, true);
        int f = 0, loaded_at = -1, last_trap = -1;
        bool fast_throughout = ok && emu->fastload_active();
        size_t blk = emu->tape().current_block();
        for (; ok && f < 1500 && loaded_at < 0; ++f) {
            emu->run_frame();
            if (emu->tape().current_block() != blk) { blk = emu->tape().current_block(); last_trap = f; }
            if (blk == 2) loaded_at = f;
            else if (!emu->fastload_active()) fast_throughout = false;
        }
        {
            char b[96];
            std::snprintf(b, sizeof(b), "ok=%d loaded_at=%d block=%zu", ok, loaded_at, blk);
            check("TAPF-01", "a startup LOAD \"\" of a fast tape runs uncapped on every frame from the attach "
                  "until the program's two blocks are in", ok && loaded_at > 0 && fast_throughout, b);
        }
        // The second program is never asked for: the window runs out exactly
        // FASTLOAD_TAPE_IDLE_FRAMES frames after the trap that loaded the data.
        bool on_before = true, off_after = true;
        int at48 = -1, at49 = -1;   // TAPF-07: the literal bound, frames after the trap's frame
        for (int g = f; ok && g < last_trap + 600; ++g) {
            emu->run_frame();
            if (g < last_trap + idle - 1 && !emu->fastload_active()) on_before = false;
            if (g >= last_trap + idle - 1 && emu->fastload_active()) off_after = false;
            if (g == last_trap + 48) at48 = emu->fastload_active() ? 1 : 0;
            if (g == last_trap + 49) at49 = emu->fastload_active() ? 1 : 0;
        }
        {
            char b[128];
            std::snprintf(b, sizeof(b), "last_trap=%d on_before=%d off_after=%d block=%zu at_end=%d",
                          last_trap, on_before, off_after, emu->tape().current_block(),
                          emu->tape().at_end() ? 1 : 0);
            check("TAPF-02", "a fast tape with a program left that nothing reads stops holding fast loading "
                  "FASTLOAD_TAPE_IDLE_FRAMES frames after its last trapped block, for good",
                  ok && last_trap > 0 && on_before && off_after &&
                  emu->tape().current_block() == 2 && !emu->tape().at_end(), b);
        }
        // TAPF-07: the window in absolute terms, the issue's own unit. An idle
        // fast tape may sprint for one emulated second at most: 50 frames
        // counting the one its last block was trapped in, so still on 48
        // frames later and off 49 frames later. Literal on purpose: a window
        // of 5000 frames (100 s of the GH #408 symptom) passes TAPF-02.
        check("TAPF-07", "an idle fast tape sprints exactly 50 frames (1 emulated second) counting the "
              "frame its last block was trapped in: on at +48, off at +49",
              ok && at48 == 1 && at49 == 0,
              "at48=" + std::to_string(at48) + " at49=" + std::to_string(at49));
        // A second LOAD "" typed later sprints again, through to the tape's end.
        emu->keyboard().queue_auto_type({J, QQ, QQ, EN});
        bool fast_again = emu->fastload_active();
        int h = 0;
        for (; ok && h < 600 && !emu->tape().at_end(); ++h) {
            emu->run_frame();
            if (!emu->tape().at_end() && !emu->fastload_active()) fast_again = false;
        }
        for (int i = 0; i < 5; ++i) emu->run_frame();
        check("TAPF-03", "a LOAD \"\" typed after the window ran out is uncapped again until the tape's end, "
              "and the sprint stops there",
              ok && fast_again && emu->tape().at_end() && !emu->fastload_active(),
              "frames=" + std::to_string(h));

        // TAPF-04: Tape > Open while a program that never scans the matrix
        // runs. The typist waits for a scan that never comes; it may hold
        // the sprint only FASTLOAD_WAIT_FRAMES frames, and stays armed.
        ok = boot48(emu);
        for (int i = 0; ok && i < 200; ++i) emu->run_frame();   // BASIC is up
        park(*emu);
        ok = ok && emu->load_tap(two_progs, true);
        const int wait = static_cast<int>(PhantomTypist::FASTLOAD_WAIT_FRAMES);
        bool on = true, off = true;
        int at999 = -1, at1000 = -1;   // TAPF-08: the literal bound
        for (int i = 1; ok && i <= wait + 300; ++i) {
            emu->run_frame();
            if (i < wait && !emu->fastload_active()) on = false;
            if (i >= wait && emu->fastload_active()) off = false;
            if (i == 999) at999 = emu->fastload_active() ? 1 : 0;
            if (i == 1000) at1000 = emu->fastload_active() ? 1 : 0;
        }
        check("TAPF-04", "a typist waiting for a keyboard scan that never comes holds fast loading for "
              "FASTLOAD_WAIT_FRAMES frames, then lets go and stays armed",
              ok && on && off && emu->phantom_typist().is_active() &&
              emu->tape().current_block() == 0);
        // TAPF-08: the same bound in absolute frames: 20 emulated seconds, i.e.
        // still sprinting after the 999th frame, not after the 1000th. The
        // typist's measured first fire is at most 311 frames (TAPF-12).
        check("TAPF-08", "a typist that never sees a scan sprints exactly 1000 frames (20 emulated seconds): "
              "on after frame 999, off after frame 1000",
              ok && at999 == 1 && at1000 == 0,
              "at999=" + std::to_string(at999) + " at1000=" + std::to_string(at1000));

        // TAPF-05: the same two programs as a fast TZX (ID 0x10 blocks) at the
        // 48K BASIC prompt, as Tape > Open attaches one: load_tzx() types
        // LOAD "" itself (no typist). Uncapped through the typing and the
        // load, for FASTLOAD_TAPE_IDLE_FRAMES after its last trapped block,
        // then not, with the second program still on the tape.
        Bytes tzx_two = {'Z', 'X', 'T', 'a', 'p', 'e', '!', 0x1A, 0x01, 0x14};
        {
            const Bytes progs = concat({basic_prog("PROG1     "), basic_prog("PROG2     ")});
            for (size_t i = 0; i < progs.size();) {   // each TAP block as a 0x10 block
                const size_t len = progs[i] | (progs[i + 1] << 8);
                tzx_two.insert(tzx_two.end(), {0x10, 0xE8, 0x03});
                tzx_two.insert(tzx_two.end(), progs.begin() + static_cast<long>(i),
                               progs.begin() + static_cast<long>(i + 2 + len));
                i += 2 + len;
            }
        }
        ok = boot48(emu);
        for (int i = 0; ok && i < 200; ++i) emu->run_frame();   // BASIC is up
        ok = ok && emu->load_tzx(write_file("gh408-two.tzx", tzx_two), true);
        auto fast_offset = [&]() { return emu->tzx_tape().deck_state(emu->monotonic_tstates()).fast_offset; };
        int32_t pos = fast_offset();
        int traps = 0, tzx_last_trap = -1;
        bool tzx_on = ok && emu->fastload_active();
        int g = 0;
        for (; ok && g < 400 && traps < 2; ++g) {
            emu->run_frame();
            if (fast_offset() != pos) { pos = fast_offset(); ++traps; tzx_last_trap = g; }
            if (traps < 2 && !emu->fastload_active()) tzx_on = false;
        }
        bool tzx_window = true, tzx_off = true;
        for (; ok && g < tzx_last_trap + 400; ++g) {
            emu->run_frame();
            if (g < tzx_last_trap + idle - 1 && !emu->fastload_active()) tzx_window = false;
            if (g >= tzx_last_trap + idle - 1 && emu->fastload_active()) tzx_off = false;
        }
        {
            char b[128];
            std::snprintf(b, sizeof(b), "traps=%d last_trap=%d on=%d window=%d off=%d at_end=%d",
                          traps, tzx_last_trap, tzx_on, tzx_window, tzx_off,
                          emu->tzx_tape().at_end() ? 1 : 0);
            check("TAPF-05", "a fast TZX at the BASIC prompt is uncapped through its typed LOAD \"\" and the "
                  "load, for FASTLOAD_TAPE_IDLE_FRAMES after its last trapped block, then not, "
                  "with a program left",
                  ok && traps == 2 && tzx_on && tzx_window && tzx_off && fast_offset() == pos &&
                  !emu->tzx_tape().at_end(), b);
        }

        // TAPF-06: keys typed with no fast tape pending (a --delayed-keypress,
        // the debugger's press_key) do not sprint: the typing term is the
        // tape's, not the keyboard's. The TZX above is ejected first.
        emu->tzx_tape().eject();
        emu->keyboard().queue_auto_type({J, QQ});
        bool idle_typing = !emu->fastload_active() && emu->keyboard().auto_typing();
        for (int i = 0; i < 30 && emu->keyboard().auto_typing(); ++i) {
            emu->run_frame();
            if (emu->fastload_active()) idle_typing = false;
        }
        check("TAPF-06", "auto-typed keys with no fast tape pending run at normal speed", ok && idle_typing);

        // TAPF-09..11: is the 50-frame window long enough? A multi-block load
        // has the guest's own BASIC between its blocks; the 48K ROM serves each
        // `LOAD ""CODE` through the trap at once, so the only gaps are what the
        // loader itself does in between. A synthetic loader, built here:
        //   10 LOAD ""CODE : PAUSE n : LOAD ""CODE     (autostart line 10)
        // then two CODE blocks, 16 bytes at 0x8000 and 16 at 0x9000. Each run
        // reports the frames from the attach to the tape's end and how many of
        // them ran paced (fastload_active() false). PAUSE 25 is a gap inside
        // the window, PAUSE 100 one twice as long.
        auto code_prog = [&](uint16_t pause_n, bool as_tzx) {
            const Bytes body = {0xEF, 0x22, 0x22, 0xAF, 0x3A, 0xF2,                    // LOAD ""CODE : PAUSE
                                uint8_t('0' + pause_n / 100), uint8_t('0' + pause_n / 10 % 10),
                                uint8_t('0' + pause_n % 10),
                                0x0E, 0x00, 0x00, uint8_t(pause_n & 0xFF), uint8_t(pause_n >> 8), 0x00,
                                0x3A, 0xEF, 0x22, 0x22, 0xAF, 0x0D};                   // : LOAD ""CODE
            Bytes line = {0x00, 0x0A, uint8_t(body.size()), 0x00};
            line.insert(line.end(), body.begin(), body.end());
            const uint8_t n = static_cast<uint8_t>(line.size());
            Bytes ph = {0};
            for (char c : std::string("LOADER    ")) ph.push_back(static_cast<uint8_t>(c));
            ph.insert(ph.end(), {n, 0, 10, 0, n, 0});                                   // autostart 10
            auto code = [](const char* name10, uint16_t at, uint8_t seed) {
                Bytes h = {3};
                for (int i = 0; i < 10; ++i) h.push_back(static_cast<uint8_t>(name10[i]));
                h.insert(h.end(), {16, 0, uint8_t(at & 0xFF), uint8_t(at >> 8), 0x00, 0x80});
                Bytes d;
                for (int i = 0; i < 16; ++i) d.push_back(static_cast<uint8_t>(seed + 7 * i));
                return concat({tap_block(0x00, h), tap_block(0xFF, d)});
            };
            const Bytes tap = concat({tap_block(0x00, ph), tap_block(0xFF, line),
                                      code("CODEA     ", 0x8000, 0x11), code("CODEB     ", 0x9000, 0x77)});
            if (!as_tzx) return tap;
            Bytes tzx = {'Z', 'X', 'T', 'a', 'p', 'e', '!', 0x1A, 0x01, 0x14};
            for (size_t i = 0; i < tap.size();) {
                const size_t len = tap[i] | (tap[i + 1] << 8);
                tzx.insert(tzx.end(), {0x10, 0xE8, 0x03});
                tzx.insert(tzx.end(), tap.begin() + static_cast<long>(i),
                           tap.begin() + static_cast<long>(i + 2 + len));
                i += 2 + len;
            }
            return tzx;
        };
        struct GapRun { bool ok = false, loaded = false, realtime = false; int frames = -1, paced = 0;
                        std::string gaps; };   // frames between consecutive trapped blocks
        auto gap_run = [&](uint16_t pause_n, bool as_tzx) {
            GapRun r;
            r.ok = boot48(emu);
            const std::string path = write_file(as_tzx ? "gh408-gap.tzx" : "gh408-gap.tap",
                                                code_prog(pause_n, as_tzx));
            if (as_tzx) {   // load_tzx() types LOAD "" at once: let BASIC come up first
                for (int i = 0; r.ok && i < 200; ++i) emu->run_frame();
                r.ok = r.ok && emu->load_tzx(path, true);
            } else {
                r.ok = r.ok && emu->load_tap(path, true);   // the startup --load path
            }
            auto at_end = [&]() { return as_tzx ? emu->tzx_tape().at_end() : emu->tape().at_end(); };
            auto pos = [&]() { return as_tzx ? emu->tzx_tape().deck_state(emu->monotonic_tstates()).fast_offset
                                             : static_cast<int32_t>(emu->tape().current_block()); };
            int32_t p0 = pos();
            int f2 = 0, last = -1;
            for (; r.ok && f2 < 3000 && !at_end(); ++f2) {
                if (!emu->fastload_active()) ++r.paced;
                emu->run_frame();
                if (pos() != p0) {
                    p0 = pos();
                    if (last >= 0) r.gaps += (r.gaps.empty() ? "" : ",") + std::to_string(f2 - last);
                    last = f2;
                }
                if (emu->tape().is_playing() || emu->tzx_tape().is_playing()) r.realtime = true;
            }
            for (int i = 0; i < 5; ++i) emu->run_frame();   // the ROM's own LD-BYTES return
            r.frames = at_end() ? f2 : -1;
            r.loaded = true;
            for (int i = 0; i < 16; ++i) {
                if (emu->mmu().read(uint16_t(0x8000 + i)) != uint8_t(0x11 + 7 * i)) r.loaded = false;
                if (emu->mmu().read(uint16_t(0x9000 + i)) != uint8_t(0x77 + 7 * i)) r.loaded = false;
            }
            return r;
        };
        auto gap_detail = [](const GapRun& r) {
            return "frames=" + std::to_string(r.frames) + " paced=" + std::to_string(r.paced) +
                   " loaded=" + std::to_string(r.loaded) + " realtime=" + std::to_string(r.realtime) +
                   " gaps=" + r.gaps;
        };
        {   // TAPF-09
            const GapRun r = gap_run(25, false);
            check("TAPF-09", "a fast TAP whose loader pauses 25 frames between two LOAD \"\"CODE loads "
                  "both blocks through the trap with no paced frame: the gap fits the window",
                  r.ok && r.loaded && !r.realtime && r.frames > 0 && r.paced == 0, gap_detail(r));
        }
        {   // TAPF-10
            const GapRun r = gap_run(100, false);
            check("TAPF-10", "a fast TAP whose loader pauses 100 frames between two LOAD \"\"CODE still "
                  "traps the later block; only the pause's tail past the 50-frame window runs paced",
                  r.ok && r.loaded && !r.realtime && r.frames > 0 && r.paced > 0 && r.paced <= 100 - 49,
                  gap_detail(r));
        }
        {   // TAPF-11
            const GapRun r = gap_run(100, true);
            check("TAPF-11", "the same 100-frame pause on a fast TZX: the later block is trapped, only the "
                  "pause's tail past the window runs paced",
                  r.ok && r.loaded && !r.realtime && r.frames > 0 && r.paced > 0 && r.paced <= 100 - 49,
                  gap_detail(r));
        }

        // TAPF-12: the typist's first fire at a startup --load, per machine,
        // against its 1000-frame sprint bound: no normal boot may lose its
        // sprint. Measured (distro SD image): 48K 92, 128K 63, +3 66; Next 311
        // on a cold init() and 92 with cfg.load_file set. The difference is
        // the boot path: init() overlays the embedded nextboot.rom only when
        // cfg.load_file is empty (emulator.cpp, "Auto-load gate"), so a cold
        // Next runs the FPGA bootloader and the tbblue firmware before any
        // ROM scans the keyboard, while `jnext --load` (main.cpp sets
        // cfg.load_file) skips that overlay. Both are covered here.
        {
            const MachineType mts[] = {MachineType::ZX48K, MachineType::ZX128K, MachineType::ZX_PLUS3,
                                       MachineType::ZXN_ISSUE2, MachineType::ZXN_ISSUE2};
            const char* names[] = {"48k", "128k", "plus3", "next-cold", "next-load-file"};
            bool all = true;
            std::string d;
            for (int m = 0; m < 5; ++m) {
                auto e = std::make_unique<Emulator>();
                EmulatorConfig cfg; cfg.type = mts[m]; cfg.rewind_buffer_frames = 0;
                cfg.sd_card_image = sd_image(); cfg.sd_card_readonly = true;
                if (m == 4) cfg.load_file = two_progs;   // what main.cpp does for --load
                bool mok = e->init(cfg) && e->load_tap(two_progs, true);
                int fired = -1;
                for (int i = 1; mok && i <= 600 && fired < 0; ++i) {
                    e->run_frame();
                    if (!e->phantom_typist().is_active()) fired = i;
                }
                d += std::string(names[m]) + "=" + std::to_string(fired) + " ";
                if (!mok || fired < 1 || fired >= static_cast<int>(PhantomTypist::FASTLOAD_WAIT_FRAMES))
                    all = false;
            }
            check("TAPF-12", "at a startup tape load the typist fires inside its 1000-frame sprint bound on "
                  "the 48K, 128K, +3 and Next", all, d);
        }

        // TAPF-13..15: no window outlives the machine or the tape it was opened
        // for. Each starts with a window open: the first program just trapped.
        auto window_open = [&]() {
            bool wok = boot48(emu) && emu->load_tap(two_progs, true);
            for (int i = 0; wok && i < 1500 && emu->tape().current_block() < 2; ++i) emu->run_frame();
            // The typed LOAD "" is still being released (the trap ran while ENTER
            // was held): let it finish, so the window is the only sprint term.
            for (int i = 0; wok && i < 50 && emu->keyboard().auto_typing(); ++i) emu->run_frame();
            return wok && !emu->keyboard().auto_typing() && emu->tape().current_block() == 2 && emu->tape_fastload_frames_left() > 0;
        };
        {   // TAPF-13
            const bool pre = window_open();
            emu->soft_reset();
            const bool still = emu->tape().is_loaded() && !emu->tape().at_end();
            check("TAPF-13", "a machine reset closes the window: the tape stays in, nothing sprints",
                  pre && still && emu->tape_fastload_frames_left() == 0 && !emu->fastload_active(),
                  "pre=" + std::to_string(pre) + " still=" + std::to_string(still) +
                  " left=" + std::to_string(emu->tape_fastload_frames_left()));
        }
        // A minimal 8-bit mono PCM WAV (44-byte header + 64 samples), as TAPC-11.
        Bytes wav = {'R', 'I', 'F', 'F', 100, 0, 0, 0, 'W', 'A', 'V', 'E',
                     'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 1, 0,
                     0x44, 0xAC, 0, 0, 0x44, 0xAC, 0, 0, 1, 0, 8, 0,
                     'd', 'a', 't', 'a', 64, 0, 0, 0};
        wav.resize(wav.size() + 64, 0x80);
        const std::string wav_path = write_file("gh408.wav", wav);
        auto all_empty = [&]() {
            return !emu->tape().is_loaded() && !emu->tzx_tape().is_loaded() && !emu->wav_tape().is_loaded();
        };
        {   // TAPF-14: each deck in turn (a load ejects the other two, so one at a time)
            const bool pre = window_open();
            emu->eject_tape();
            const bool tap_out = all_empty() && emu->tape_fastload_frames_left() == 0 && !emu->fastload_active();
            const bool tzx_in = emu->load_tzx(write_file("gh408-eject.tzx", tzx_two), true) &&
                                emu->tzx_tape().is_loaded();
            emu->eject_tape();
            const bool tzx_out = all_empty();
            const bool wav_in = emu->load_wav(wav_path) && emu->wav_tape().is_loaded();
            emu->eject_tape();
            const bool wav_out = all_empty();
            check("TAPF-14", "Tape > Eject empties the deck whichever holds the tape (TAP with its window "
                  "open, TZX, WAV) and closes the window",
                  pre && tap_out && tzx_in && tzx_out && wav_in && wav_out,
                  "tap_out=" + std::to_string(tap_out) + " tzx_out=" + std::to_string(tzx_out) +
                  " wav_out=" + std::to_string(wav_out));
        }
        {   // TAPF-16: a WAV replacing a fast TAP takes the TAP's window with it.
            // Only the accessor can see it: a WAV is never fast, so with the TAP
            // gone nothing sprints either way.
            const bool pre = window_open();
            const bool ok_wav = emu->load_wav(wav_path);
            check("TAPF-16", "load_wav() replacing a TAP whose window is open closes the window",
                  pre && ok_wav && !emu->tape().is_loaded() && emu->tape_fastload_frames_left() == 0,
                  "left=" + std::to_string(emu->tape_fastload_frames_left()));
        }
        {   // TAPF-17: a .jns restore reattaches its tape without init() (same
            // machine): a window open before the restore must not sprint the
            // restored tape, which nothing is reading.
            const bool pre = window_open();
            const std::string jns = (g_root / "gh408.jns").string();
            const bool saved = emu->save_jns_file(jns);
            const bool still_open = emu->tape_fastload_frames_left() > 0;
            const bool restored = emu->load_jns_file(jns);
            const bool pending = emu->tape().is_loaded() && emu->tape().fast_load() && !emu->tape().at_end();
            const bool quiet = !emu->phantom_typist().is_active() && !emu->keyboard().auto_typing();
            check("TAPF-17", "a .jns restore of a fast tape with blocks left starts with no window from "
                  "before the restore: nothing sprints",
                  pre && saved && still_open && restored && pending && quiet &&
                      emu->tape_fastload_frames_left() == 0 && !emu->fastload_active(),
                  "saved=" + std::to_string(saved) + " restored=" + std::to_string(restored) +
                  " pending=" + std::to_string(pending) + " quiet=" + std::to_string(quiet) +
                  " left=" + std::to_string(emu->tape_fastload_frames_left()) +
                  " why=" + emu->last_jns_error());
        }
        {   // TAPF-18: a rewind restore goes through load_state() but never
            // through a deck change: the tape stays in, only time moves back.
            // A window opened by a block trapped after the restore point is from
            // a timeline that is gone, and must not sprint the restored machine.
            // Three programs: the first loads, the machine settles (window run
            // out, nothing typing), that frame is the restore point; a second
            // LOAD "" traps program 2 (window open, program 3 still pending);
            // then the ring restores the settled frame.
            emu = std::make_unique<Emulator>();
            EmulatorConfig cfg; cfg.type = MachineType::ZX48K; cfg.rewind_buffer_frames = 600;
            cfg.sd_card_image = sd_image(); cfg.sd_card_readonly = true;
            const std::string three = write_file("gh408-three.tap",
                concat({basic_prog("PROG1     "), basic_prog("PROG2     "), basic_prog("PROG3     ")}));
            bool rok = emu->init(cfg) && emu->rewind_buffer() && emu->load_tap(three, true);
            for (int i = 0; rok && i < 1500 && emu->tape().current_block() < 2; ++i) emu->run_frame();
            for (int i = 0; rok && i < 120; ++i) emu->run_frame();   // window out, typing done
            const bool settled = rok && emu->tape().current_block() == 2 && !emu->fastload_active() &&
                                 !emu->keyboard().auto_typing() && !emu->phantom_typist().is_active();
            // The ring takes a frame's snapshot as that frame BEGINS, inside
            // the next run_frame() (begin_new_frame()), tagged with its start
            // cycle: run that frame before typing, so the restore point holds
            // the settled machine and not the keys queued between frames.
            const uint64_t point = emu->current_frame_cycle();
            emu->run_frame();
            emu->keyboard().queue_auto_type({J, QQ, QQ, EN});
            for (int i = 0; rok && i < 600 && emu->tape().current_block() < 4; ++i) emu->run_frame();
            for (int i = 0; rok && i < 50 && emu->keyboard().auto_typing(); ++i) emu->run_frame();
            const bool open = emu->tape().current_block() == 4 && emu->tape_fastload_frames_left() > 0;
            const uint64_t landed = emu->rewind_buffer()->restore_nearest(point, *emu);
            const bool pending = emu->tape().is_loaded() && emu->tape().fast_load() && !emu->tape().at_end();
            const bool quiet = !emu->keyboard().auto_typing() && !emu->phantom_typist().is_active();
            check("TAPF-18", "a rewind to before a trapped block closes that block's window: the tape stays "
                  "in with blocks left and nothing sprints",
                  settled && open && landed == point && pending && quiet &&
                      emu->tape_fastload_frames_left() == 0 && !emu->fastload_active(),
                  "settled=" + std::to_string(settled) + " open=" + std::to_string(open) +
                  " landed_ok=" + std::to_string(landed == point) + " pending=" + std::to_string(pending) +
                  " quiet=" + std::to_string(quiet) +
                  " left=" + std::to_string(emu->tape_fastload_frames_left()));
        }
        {   // TAPF-15
            const bool pre_tap = window_open();
            const bool tap_ok = emu->load_tap(write_file("gh408-new.tap", basic_prog("NEWTAPE   ")), true);
            const uint32_t left_tap = emu->tape_fastload_frames_left();
            emu->phantom_typist().reset();   // isolate the window from the new tape's typist
            const bool fast_tap = emu->fastload_active();
            const bool pre_tzx = window_open();
            const bool tzx_ok = emu->load_tzx(write_file("gh408-two.tzx", tzx_two), true);
            const uint32_t left_tzx = emu->tape_fastload_frames_left();
            check("TAPF-15", "a new tape (load_tap or load_tzx) starts with no window left by the old one",
                  pre_tap && tap_ok && left_tap == 0 && !fast_tap && pre_tzx && tzx_ok && left_tzx == 0,
                  "left_tap=" + std::to_string(left_tap) + " fast_tap=" + std::to_string(fast_tap) +
                  " left_tzx=" + std::to_string(left_tzx));
        }
    }

    // GH #548 (the command-line debugger start): the deck predicates the tape stop reads.
    // Oracle: the design (a tape's last block is DELIVERED when its data has played or been
    // served, not when the deck stops) and the ROM's own classes of data: a Program or an array
    // (header types 0, 1, 2) and a SCREEN$ (type 3, start 16384, length 6912) are not code.
    {
        TapLoader t;
        const bool ok = t.load(write_file("tape01.tap", concat({header_block(), data_block()})));
        bool delivered_after_first = false;
        t.next_block();
        delivered_after_first = t.at_end();
        t.next_block();
        check("TAPE-01", "TAP: at_end() is false while a block remains and true once the last block was taken (the fast trap "
                         "and the real-time player both end a block by next_block())",
              ok && !delivered_after_first && t.at_end());
    }
    {
        TapLoader t;
        const bool ok = t.load(write_file("tape02.tap", concat({header_block(), data_block()})));
        t.set_fast_load(false);
        t.start_realtime_playback();
        uint64_t clock = 0;
        bool flipped_while_playing = false;
        while (clock < 400000000ull && t.is_playing()) {
            t.tick_realtime(500);
            clock += 500;
            if (t.at_end()) { flipped_while_playing = t.is_playing(); break; }
        }
        check("TAPE-02", "TAP real time: the last block counts as delivered at the end of its data, while the deck is still "
                         "playing its trailing pause (the instant a loader's USR can run)",
              ok && flipped_while_playing);
    }
    {
        auto holds = [&](const char* name, const Bytes& tap) {
            TapLoader t;
            return t.load(write_file(name, tap)) && t.holds_code_block();
        };
        auto hdr = [](uint8_t type, unsigned len, unsigned start) {
            Bytes h = {type, 'T', 'E', 'S', 'T', ' ', ' ', ' ', ' ', ' ', ' ',
                       static_cast<uint8_t>(len & 0xFF), static_cast<uint8_t>(len >> 8),
                       static_cast<uint8_t>(start & 0xFF), static_cast<uint8_t>(start >> 8), 0x00, 0x80};
            return tap_block(0x00, h);
        };
        const Bytes program = concat({hdr(0, 5, 10), data_block()});
        const Bytes program_screen = concat({hdr(0, 5, 10), data_block(), hdr(3, 6912, 16384),
                                             tap_block(0xFF, Bytes(6912, 0))});
        const Bytes program_code = concat({hdr(0, 5, 10), data_block(), hdr(3, 5, 0x8000), data_block()});
        const Bytes headerless = concat({hdr(0, 5, 10), data_block(), data_block()});
        const Bytes screen_elsewhere = concat({hdr(0, 5, 10), data_block(), hdr(3, 6912, 0x8000),
                                               tap_block(0xFF, Bytes(6912, 0))});
        check("TAPE-03", "holds_code_block(): Program only false; Program + SCREEN$ (16384, 6912) false; Program + CODE true; a "
                         "headerless block true; a 6912-byte CODE block anywhere but 16384 true",
              !holds("tape03a.tap", program) && !holds("tape03b.tap", program_screen) &&
                  holds("tape03c.tap", program_code) && holds("tape03d.tap", headerless) &&
                  holds("tape03e.tap", screen_elsewhere));
    }

    // ---- GH #617: browsing the blocks of a tape (TAPB-01..11) ---------------
    // Oracles. Names and kinds: the ROM tape header layout (flag 0x00, type byte 0..3,
    // 10-character name; 48K ROM SA-BYTES) and the Spectrum character set (manual
    // appendix: 0x5E up arrow, 0x60 pound, 0x7F copyright). "The deck plays block k
    // next": the real 48K ROM LD-BYTES reading the deck in real time (ldrig) and the
    // fast-load trap; the pilot counts 8063 (header) and 3223 (data) are the ROM's.
    // FUSE's tape browser gives the semantics: choosing a block makes it the current one.
    {
        using namespace ldrig;
        auto name10 = [](const char* s) {
            Bytes n(s, s + std::strlen(s));
            n.resize(10, ' ');
            return n;
        };
        auto hdr = [&](uint8_t type, const Bytes& name) {
            Bytes p = {type};
            p.insert(p.end(), name.begin(), name.end());
            p.insert(p.end(), size_t(6), uint8_t(0));
            return tap_block(0x00, p);
        };
        const Bytes dataA = tap_block(0xFF, {1, 2, 3, 4, 5});
        const Bytes dataB = tap_block(0xFF, {6, 7, 8, 9});
        const Bytes hdrA = hdr(3, name10("AAAA")), hdrB = hdr(3, name10("BBBB"));

        {   // TAPB-01
            const Bytes flag_only = {0x01, 0x00, 0xFF};
            TapLoader t;
            const bool ok = t.load(write_file("b01.tap", concat({
                hdr(0, name10("GAME1")), hdr(1, name10("A")), hdr(2, name10("S")), hdr(3, name10("SCREEN")),
                hdr(7, name10("X")), tap_block(0xFF, Bytes(6912, 0)), tap_block(0x42, {1, 2, 3}), flag_only,
                tap_block(0x00, Bytes(20, 0x41)) })));
            const char* const want[] = {"Program: GAME1", "Number array: A", "Character array: S", "Bytes: SCREEN",
                                        "Header type 7: X", "6912 bytes", "3 bytes, flag $42", "0 bytes", "20 bytes"};
            std::string bad;
            for (size_t i = 0; i < 9; ++i) {
                const TapeBlockInfo b = t.block_info(i);
                if (b.kind != "Standard data" || b.detail != want[i]) bad += " [" + std::to_string(i) + "] " + b.detail;
            }
            check("TAPB-01", "block_info() lists headers of types 0-3 and an unknown type by name, data blocks by their payload size, a non-standard flag as '$XX', and a flag-only block as 0 bytes",
                  ok && t.block_count() == 9 && bad.empty() && t.block_info(9).kind.empty(), bad);
        }
        {   // TAPB-02
            const Bytes name = {0x60, 0x5E, 0x7F, 0x80, 0x01, ' ', ' ', ' ', ' ', ' '};
            TapLoader t;
            const bool ok = t.load(write_file("b02.tap", hdr(0, name)));
            check("TAPB-02", "a header name shows the Spectrum pound, up arrow and copyright as their glyphs and every other non-printable byte as '?'",
                  ok && t.block_info(0).detail == "Program: \xC2\xA3\xE2\x86\x91\xC2\xA9??", t.block_info(0).detail);
        }
        {   // TAPB-03
            const std::string path = write_file("b03.tap", concat({hdrA, dataA, hdrB}));
            std::string bad;
            for (int mode = 0; mode < 3; ++mode) {
                TapLoader t;
                if (!t.load(path)) { bad += " load"; continue; }
                if (mode == 1) {                         // real time, mid-block
                    t.set_fast_load(false);
                    t.start_realtime_playback();
                    t.tick_realtime(500000);
                } else if (mode == 2) {                  // real time, held
                    t.start_realtime_from_fast(true);
                }
                const auto before = t.deck_state();
                const bool a = t.select_block(t.block_count(), false);
                const bool b = t.select_block(SIZE_MAX, true);
                if (a || b || !(t.deck_state() == before)) bad += " mode" + std::to_string(mode);
            }
            check("TAPB-03", "choosing a block that does not exist (the count, SIZE_MAX) is refused and leaves a fast, a playing and a held deck exactly as they were",
                  bad.empty(), bad);
        }
        const std::string four = write_file("b04.tap", concat({hdrA, dataA, hdrB, dataB}));
        {   // TAPB-04
            Case c; c.path = four; c.flag = 0x00; c.de = 17;
            bool sel = false; size_t cur_before = 99;
            c.before = [&](Emulator& e) { sel = e.tape_select_block(2); cur_before = e.tape_current_block(); };
            Result r = run(c, true, 30);
            check("TAPB-04", "fast mode: after choosing block 2 the trapped LD-BYTES loads block 2 (B's header) and the current block moves to 3",
                  r.built && r.reached && sel && carry(r) && r.mem[1] == 'B' && cur_before == 2 && r.block == 3,
                  "sel=" + std::to_string(sel) + " name=" + std::to_string(r.mem[1]) + " block=" + std::to_string(r.block));
        }
        {   // TAPB-11
            Case c; c.path = four; c.flag = 0x00; c.de = 17; c.auto_play = false;
            bool sel = false, playing = true, held = true; size_t cur = 99;
            c.before = [&](Emulator& e) {
                sel = e.tape_select_block(2);
                playing = e.tape().is_playing();
                held = e.tape().is_held();
                cur = e.tape_current_block();
            };
            Result r = run(c, true, 30);
            check("TAPB-11", "fast mode, auto play off: choosing block 2 leaves the deck neither playing nor held, and the trapped LD-BYTES loads block 2 (B's header)",
                  r.built && r.reached && sel && !playing && !held && cur == 2 && carry(r) && r.mem[1] == 'B' && r.block == 3,
                  "playing=" + std::to_string(playing) + " held=" + std::to_string(held) + " name=" + std::to_string(r.mem[1]) +
                  " block=" + std::to_string(r.block));
        }
        // Tick the real-time TAP deck until it is in `phase` of block `block` (bounded).
        auto tick_to = [](Emulator& e, uint32_t block, const char* phase) {
            for (int i = 0; i < 2000000; ++i) {
                const auto d = e.tape().deck_state();
                if (d.block == block && d.phase == phase) return true;
                e.tape().tick_realtime(100);
            }
            return false;
        };
        {   // TAPB-05
            Case c; c.path = four; c.flag = 0x00; c.de = 17;
            bool at = false, sel = false, held = false, playing = true; size_t cur = 99;
            c.before = [&](Emulator& e) {
                at = tick_to(e, 0, "data");
                sel = e.tape_select_block(2);
                held = e.tape().is_held();
                playing = e.tape().is_playing();
                cur = e.tape_current_block();
            };
            Result r = run(c, false, 900);
            check("TAPB-05", "real time, auto play on: choosing block 2 in the middle of block 0 holds the deck there; the real ROM LD-BYTES then loads block 2 (B's header)",
                  r.built && at && sel && held && !playing && cur == 2 && r.reached && carry(r) && r.mem[1] == 'B',
                  "held=" + std::to_string(held) + " cur=" + std::to_string(cur) + " name=" + std::to_string(r.mem[1]));
        }
        {   // TAPB-06
            Case c; c.path = four; c.auto_play = false;
            bool s1 = false, s0 = false;
            TapLoader::DeckState d1, d0;
            c.before = [&](Emulator& e) {
                s1 = e.tape_select_block(1);                 // a data block
                d1 = e.tape().deck_state();
                s0 = e.tape_select_block(0);                 // a header
                d0 = e.tape().deck_state();
            };
            Result r = run(c, false, 1);
            check("TAPB-06", "real time, auto play off: choosing a block plays it at once from its first pilot pulse (3223 for a data block, 8063 for a header)",
                  r.built && s1 && s0 && d1.playing && !d1.held && d1.phase == "leader" && d1.block == 1 && d1.leader_left == 3223 &&
                  d0.playing && !d0.held && d0.phase == "leader" && d0.block == 0 && d0.leader_left == 8063,
                  "d1=" + std::to_string(d1.leader_left) + " d0=" + std::to_string(d0.leader_left));
        }
        {   // TAPB-07
            Case c; c.path = four; c.flag = 0x00; c.de = 17;
            bool at = false, held = false; size_t cur = 99;
            c.before = [&](Emulator& e) {
                at = tick_to(e, 1, "data");                  // in the middle of block 1
                e.tape_rewind();
                held = e.tape().is_held();
                cur = e.tape_current_block();
            };
            Result r = run(c, false, 900);
            check("TAPB-07", "Tape > Rewind in the middle of block 1 goes to block 0: the real ROM LD-BYTES then loads block 0 (A's header), not block 1",
                  r.built && at && held && cur == 0 && r.reached && carry(r) && r.mem[1] == 'A',
                  "held=" + std::to_string(held) + " cur=" + std::to_string(cur) + " name=" + std::to_string(r.mem[1]));
        }
        {   // TAPB-08
            Case c; c.path = write_file("b08.tap", concat({hdrA, dataA})); c.flag = 0x00; c.de = 17;
            bool ended = false, held = false; size_t cur = 99;
            c.before = [&](Emulator& e) {
                e.tape().tick_realtime(UINT64_MAX / 8);      // play the whole tape out
                ended = !e.tape().is_playing() && !e.tape().is_held() && e.tape().at_end();
                e.tape_rewind();
                held = e.tape().is_held();
                cur = e.tape_current_block();
            };
            Result r = run(c, false, 900);
            check("TAPB-08", "Tape > Rewind of a tape played to its end puts the deck at block 0, held for auto play: a ROM LD-BYTES then loads block 0",
                  r.built && ended && held && cur == 0 && r.reached && carry(r) && r.mem[1] == 'A',
                  "ended=" + std::to_string(ended) + " held=" + std::to_string(held) + " name=" + std::to_string(r.mem[1]));
        }
        {   // TAPB-09
            const std::string path = write_file("b09.tap", concat({hdrA, dataA, hdrB}));
            TapLoader p, h, f;
            const bool ok = p.load(path) && h.load(path) && f.load(path);
            p.set_fast_load(false); p.next_block(); p.start_realtime_playback();      // playing block 1
            h.start_realtime_from_fast(false); h.next_block(); h.start_realtime_from_fast(true);   // held at block 1
            f.next_block();                                                           // fast, cursor at 1
            p.select_block(0, true); h.select_block(0, false); f.select_block(0, false);
            const auto dp = p.deck_state();
            check("TAPB-09", "select_block(0) keeps the deck's state (what Rewind uses): a playing deck plays block 0's header leader, a held one stays held at 0, a fast one only moves its cursor",
                  ok && dp.block == 0 && dp.playing && dp.phase == "leader" && dp.leader_left == 8063 &&
                  h.current_block() == 0 && h.is_held() && !h.is_playing() &&
                  f.current_block() == 0 && !f.is_held() && !f.is_playing(),
                  "p.block=" + std::to_string(dp.block) + " h.held=" + std::to_string(h.is_held()));
        }
        {   // TAPB-10
            const std::string path = write_file("b10.tap", concat({hdrA, dataA, hdrB, dataA}));
            TapLoader t;
            const bool ok = t.load(path);
            t.set_fast_load(false);
            t.start_realtime_playback();
            t.tick_realtime(500000);
            const bool mid = t.is_playing() && !t.handover_to_fast_at_gap() && t.handover_pending();
            const bool sel = t.select_block(3, false);
            check("TAPB-10", "choosing a block while a handover to fast loading is pending completes it at that block: the deck turns fast, stopped, at block 3 with nothing pending",
                  ok && mid && sel && t.fast_load() && !t.is_playing() && !t.is_held() &&
                  !t.handover_pending() && t.current_block() == 3,
                  "fast=" + std::to_string(t.fast_load()) + " cur=" + std::to_string(t.current_block()) +
                  " pending=" + std::to_string(t.handover_pending()));
        }
    }

    run_play_stop_loader_rows();
    run_play_stop_wav_rows();
    run_play_stop_rom_rows();
    run_play_stop_emulator_rows();

    Log::emulator()->sinks().pop_back();
    std::filesystem::remove_all(g_root, ec);

    std::printf("\n===============================================\n");
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n",
                total, passed, failed, 0);
    return failed == 0 ? 0 : 1;
}
