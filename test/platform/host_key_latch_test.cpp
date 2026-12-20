// Host key minimum-hold latch + serialiser test (GitHub issues #120, #268).
//
// No VHDL oracle: this is a HOST input-sampling policy, not emulated hardware.
// Its oracle is the stated contract in src/platform/host_key_latch.h, which in
// turn derives from one fact about the frontend and one about the hardware:
//
//   * FRONTEND — Qt key callbacks and the frame timer are dispatched by the
//     same event loop, so a key event can only land BETWEEN two run_frame()
//     calls. The guest's only view of the matrix is inside run_frame(). The
//     matrix is therefore sampled exactly once per emulated frame.
//   * HARDWARE — the FPGA membrane scanner runs at pixel-clock rate
//     (membrane.vhd), so a real press outlasts many scans and can never be
//     missed. The one-frame sampling is purely an emulation artefact.
//
// The LATCH contract under test (HKL-*, unchanged by #268):
//
//   * a press is NEVER delayed;
//   * a release is deferred if and only if no frame has run since the press;
//   * a deferred release is delivered by the first tick that emulates a frame;
//   * once a frame has run, releases pass through unchanged — the latch must
//     not become a permanent one-frame lag on every key-up;
//   * a re-press cancels a pending release;
//   * a tick that emulated nothing must not discharge the latch.
//
// The ROUTER SERIALISER contract (SER-*, issue #268). "A press is never
// delayed" is a statement about the Latch and stops being one about the Router:
//
//   * a press is applied only when the queue is empty, no release is deferred,
//     and no non-modifier press is still waiting to be shown to a frame;
//     otherwise it QUEUES, and everything behind it queues too;
//   * the guest must therefore never sample a two-key state the host did not
//     have, which is the whole of #268 — two taps fused into a chord that the
//     ZX ROM either rejects (both characters lost) or decodes as a DIFFERENT
//     character (SYM tap + P tap typed `"` instead of PRINT);
//   * the SDL modifier block 224..231 — CAPS SHIFT, SYMBOL SHIFT and host Alt —
//     never starts a keystroke group, so a genuine shift+key chord still
//     reaches the guest in ONE frame. This is the regression surface: get it
//     wrong and EVERY shifted character breaks;
//   * what separates "shift held as a modifier" from "shift tapped on its own"
//     is the host's key-up, and nothing else;
//   * autorepeat is not a keystroke and never enters the queue.
//
// WHY A WHOLE-MATRIX FAKE GUEST (MatrixGuest below). The pre-#268 fixtures
// track exactly ONE key, so they cannot express a chord at all — that is
// structurally why no row caught this. #268 needs two keys down at once to be
// OBSERVABLE, so the SER-* rows sample the entire down-set once per emulated
// frame and assert on the sequence of states the guest actually saw.
//
// TWO LAYERS, DELIBERATELY. The HKL-* rows pin the Latch POLICY. The RT-* rows
// pin the Router — the GLUE that connects it to the emulated keyboard — because
// a green policy suite over unverified wiring is the exact shape of the
// v0.98.47 regression documented in test/platform/frame_sequencer_test.cpp,
// which survived 5000+ unit rows, the FUSE suite and the whole screenshot
// regression. The RT-* rows assert against the SINK (what the keyboard was
// actually told), not against latch internals, and each is written to fail on
// one specific mis-wiring: the wrong Latch method for an event, a release path
// that ignores the returned bool, a missing discharge loop, or a discharge
// mis-gated on frames_rendered.
//
// Every row derives from that contract, never from reading the implementation
// back.
//
// Run: ./build/test/host_key_latch_test

#include <functional>

#include "platform/host_key_latch.h"
#include "platform/host_key_wiring.h"
#include "platform/sdl_input.h"
#include "platform/sdl_pointer_release.h"
#include "platform/sdl_reset_keys.h"
#include "platform/quick_snapshot_chord.h"

#include <algorithm>
#include <cstdio>
#include <set>
#include <string>
#include <utility>
#include <vector>
#include "../row_id.h"

namespace {

int g_pass = 0, g_fail = 0;

void check(const char* id, const char* desc, bool cond, const std::string& detail = {})
{
    report_row_id(id);
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("  FAIL %s: %s", id, desc);
        if (!detail.empty()) std::printf(" [%s]", detail.c_str());
        std::printf("\n");
    }
}

std::string got(const std::vector<int>& v)
{
    std::string s = "{";
    for (size_t i = 0; i < v.size(); ++i) {
        if (i) s += ",";
        s += std::to_string(v[i]);
    }
    return s + "}";
}

// Two arbitrary in-range scancodes (SDL_SCANCODE_A = 4, SDL_SCANCODE_B = 5).
constexpr int KEY_A = 4;
constexpr int KEY_B = 5;

// --- Router fixtures ------------------------------------------------------
// A recording stand-in for Keyboard. The Router is templated on the sink and
// on the scancode type precisely so this double needs no production header:
// the suite still builds with no Qt, no SDL and no emulator core.
using Calls = std::vector<std::pair<int, bool>>;

struct FakeKeyboard {
    Calls calls;
    void set_key(int sc, bool pressed) { calls.emplace_back(sc, pressed); }
    int count(int sc, bool pressed) const
    {
        int n = 0;
        for (const auto& c : calls)
            if (c.first == sc && c.second == pressed) ++n;
        return n;
    }
};

using TestRouter = host_key_latch::Router<FakeKeyboard, int>;

std::string got(const FakeKeyboard& kb)
{
    std::string s = "sink=[";
    for (size_t i = 0; i < kb.calls.size(); ++i) {
        if (i) s += " ";
        s += std::to_string(kb.calls[i].first);
        s += kb.calls[i].second ? "v" : "^";
    }
    return s + "]";
}

/// Drive one frontend tick that emulated at least one frame, returning the
/// releases it discharged.
std::vector<int> frame_tick(host_key_latch::Latch& l)
{
    std::vector<int> out;
    l.on_frames_ran(out);
    return out;
}

// --- SDL frontend fixtures (issue #122) -----------------------------------
// A sink that also models the GUEST. The emulated machine can only observe the
// matrix from inside run_frame() (a port 0xFE read), so the sink's state
// BETWEEN frames is invisible to it. This records the state each emulated
// frame would have sampled, which is what issue #122 is actually about: "the
// key was set and cleared" and "the key was seen" are different statements,
// and the whole defect is that the first happened without the second.
struct GuestView {
    FakeKeyboard      kb;
    /// One entry per emulated frame: was KEY_A down when that frame sampled?
    std::vector<bool> samples;
    bool              down = false;

    void set_key(int sc, bool pressed)
    {
        kb.set_key(sc, pressed);
        if (sc == KEY_A) down = pressed;
    }
    /// One Emulator::run_frame() — the guest's single look at the matrix.
    void run_frame() { samples.push_back(down); }

    int frames_sampling_down() const
    {
        int n = 0;
        for (bool s : samples)
            if (s) ++n;
        return n;
    }
};

using GuestRouter = host_key_latch::Router<GuestView, int>;

// --- Whole-matrix fixtures (issue #268) -----------------------------------
// GuestView above tracks ONE key, which is exactly why nothing caught #268: a
// chord needs two. This sink tracks the WHOLE down-set and snapshots it once
// per emulated frame — the guest's real view, since the matrix is constant for
// the duration of a run_frame() (host events can only land between ticks).
struct MatrixGuest {
    FakeKeyboard          kb;
    std::set<int>         down;
    /// One sorted down-set per emulated frame.
    std::vector<std::vector<int>> samples;

    void set_key(int sc, bool pressed)
    {
        kb.set_key(sc, pressed);
        if (pressed) down.insert(sc);
        else         down.erase(sc);
    }
    void run_frame() { samples.emplace_back(down.begin(), down.end()); }

    /// The frames in which the guest saw ANY key — i.e. what it was offered to
    /// decode, with the idle frames between keystrokes dropped.
    std::vector<std::vector<int>> keystrokes() const
    {
        std::vector<std::vector<int>> out;
        for (const auto& s : samples)
            if (!s.empty()) out.push_back(s);
        return out;
    }
    /// True if any single frame sampled BOTH of these keys down — the defect.
    bool ever_together(int a, int b) const
    {
        for (const auto& s : samples) {
            const bool ha = std::find(s.begin(), s.end(), a) != s.end();
            const bool hb = std::find(s.begin(), s.end(), b) != s.end();
            if (ha && hb) return true;
        }
        return false;
    }
};

using MatrixRouter = host_key_latch::Router<MatrixGuest, int>;

std::string got(const std::vector<std::vector<int>>& seq)
{
    std::string s = "frames=[";
    for (size_t i = 0; i < seq.size(); ++i) {
        if (i) s += " ";
        s += "{";
        for (size_t j = 0; j < seq[i].size(); ++j) {
            if (j) s += ",";
            s += std::to_string(seq[i][j]);
        }
        s += "}";
    }
    return s + "]";
}

/// One frontend tick: the gap's host events, then the frames, then the
/// discharge+drain — the order both frontends really use (sdl_app.cpp:228/276/394,
/// qt_app.cpp:279 then TickEffects::post_frames).
void mtick(MatrixRouter& r, MatrixGuest& g, const Calls& batch, int frames)
{
    for (const auto& e : batch) r.on_host_key(e.first, e.second);
    for (int i = 0; i < frames; ++i) g.run_frame();
    r.on_tick_end(frames);
}

/// Run `ticks` further empty ticks, to let a queue drain out.
void msettle(MatrixRouter& r, MatrixGuest& g, int ticks)
{
    for (int i = 0; i < ticks; ++i) mtick(r, g, Calls{}, 1);
}

/// One complete tap: press then release, back to back, inside one gap.
Calls tap(int sc) { return Calls{{sc, true}, {sc, false}}; }

Calls operator+(Calls a, const Calls& b)
{
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

// Scancodes used by the SER-* rows. SDL3 values, SDL_scancode.h:
//   modifier block 224..231 (LCTRL..RGUI, contiguous — the same block
//   host_key_latch.h hard-codes and src/input/keyboard.cpp static_asserts).
constexpr int SC_SYM   = 224;   // SDL_SCANCODE_LCTRL  -> SYMBOL SHIFT (7,1)
constexpr int SC_CAPS  = 225;   // SDL_SCANCODE_LSHIFT -> CAPS SHIFT   (0,0)
constexpr int SC_ALT   = 226;   // SDL_SCANCODE_LALT   -> host Alt modifier
constexpr int SC_P     = 19;    // SDL_SCANCODE_P      -> (5,0)
constexpr int SC_M     = 16;    // SDL_SCANCODE_M      -> (7,2)
constexpr int SC_N     = 17;    // SDL_SCANCODE_N      -> (7,3)
constexpr int SC_O     = 18;    // SDL_SCANCODE_O      -> (5,1)
constexpr int SC_1     = 30;    // SDL_SCANCODE_1      -> (3,0)
constexpr int SC_2     = 31;    // SDL_SCANCODE_2      -> (3,1)
constexpr int SC_3     = 32;    // SDL_SCANCODE_3      -> (3,2)
constexpr int SC_4     = 33;    // SDL_SCANCODE_4      -> (3,3)
constexpr int SC_ENTER = 40;    // SDL_SCANCODE_RETURN -> (6,0)
constexpr int SC_DOWN  = 81;    // SDL_SCANCODE_DOWN   -> extended key DOWN
constexpr int SC_UP    = 82;    // SDL_SCANCODE_UP     -> extended key UP

/// One SdlApp::run() iteration, in its real order: SDL_PollEvent() drains the
/// whole host event queue first (sdl_app.cpp:228), then the audio pacer's
/// frame count is emulated (sdl_app.cpp:276-287), then the tick discharges
/// (sdl_app.cpp:292). `frames` is what audio_pacing::frames_for_tick()
/// returned — legitimately 0 when the device queue is ahead, 2 when catching
/// up.
void sdl_tick(GuestRouter& r, GuestView& g, const Calls& poll_batch, int frames)
{
    for (const auto& e : poll_batch) r.on_host_key(e.first, e.second);
    for (int i = 0; i < frames; ++i) g.run_frame();
    r.on_tick_end(frames);
}

// --- SdlApp's F1 / F4 key surface (GH #380) --------------------------------
// The REAL code under test, end to end: a real SdlInput::poll() over real SDL
// events, the real sdl_pointer_release::wire_release_host_keys, a real
// QuickChordTracker and the real sdl_reset_keys::on_press. Only what SdlApp
// does AROUND them is restated, in SdlApp's order (sdl_app.cpp init(), the key
// callback): the tracker sees the key first, a press of F1/F4 goes to on_press,
// the F-key releases are swallowed, the rest reaches the key Router.
struct AltF4Emu {
    int hard = 0, soft = 0;
    void on_hotkey_f1_hard_reset() { ++hard; }
    void on_hotkey_f4_soft_reset() { ++soft; }
};

struct AltF4Router {
    int keys = 0;     // every key event that reached the Router
    int fkeys = 0;    // ... of which F1 or F4 (a host hotkey must never get here)
    void on_host_key(SDL_Scancode sc, bool)
    {
        ++keys;
        if (sc == SDL_SCANCODE_F1 || sc == SDL_SCANCODE_F4) ++fkeys;
    }
    void release_all() {}
};

struct AltF4Rig {
    SdlInput                      in;
    pointer_capture::ReleaseFilter filter;
    jnext::QuickChordTracker      chords;
    AltF4Emu                      emu;
    AltF4Router                   router;
    bool                          captured = false;
    SDL_Keymod                    mods = SDL_KMOD_NONE;   // what SDL_GetModState() reports
    int                           quits = 0;
    bool                          pushed = true;          // every SDL_PushEvent succeeded

    explicit AltF4Rig(pointer_capture::ReleaseMethod m = pointer_capture::ReleaseMethod::CtrlAlt)
    {
        SDL_FlushEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST);
        filter.set_method(m);
        sdl_pointer_release::wire_release_host_keys(
            in, router, filter,
            [this]() { return mods; },
            [this]() { return captured; },
            [this](bool on) { captured = on; },
            [this](SDL_Scancode sc, bool pressed) {
                chords.on_key(static_cast<int>(sc), pressed);
                if (pressed && sdl_reset_keys::on_press(emu, sc, chords)) return;
                if (!pressed && (sc == SDL_SCANCODE_F1 || sc == SDL_SCANCODE_F4)) return;
                router.on_host_key(sc, pressed);
            });
        in.on_quit = [this]() { ++quits; };
    }

    /// Push the events and poll() them: the host's whole batch, then the next
    /// iteration of SdlApp's run() loop (`if (!input_.poll()) break;`). SDL ends a
    /// poll cycle at a sentinel event, and an event pushed DURING the cycle (the
    /// QUIT on_press raises) lands behind it: it is delivered by the NEXT poll().
    /// So the batch is polled twice. That also lets a row that expects NO quit
    /// see a stray one, which a single poll() would leave unread behind the
    /// sentinel. Returns the last poll()'s result; `pushed` records whether
    /// every SDL_PushEvent succeeded (a push that silently failed would read
    /// exactly like a missing route).
    bool batch(const std::vector<std::pair<SDL_Scancode, bool>>& keys)
    {
        for (const auto& k : keys) {
            SDL_Event ev{};
            ev.type = k.second ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
            ev.key.scancode = k.first;
            pushed = SDL_PushEvent(&ev) && pushed;
        }
        bool more = in.poll();
        if (more) more = in.poll();
        return more;
    }

    std::string state(bool more) const
    {
        return "more=" + std::to_string((int)more) + " quits=" + std::to_string(quits) +
               " hard=" + std::to_string(emu.hard) + " soft=" + std::to_string(emu.soft) +
               " router_keys=" + std::to_string(router.keys) +
               " router_fkeys=" + std::to_string(router.fkeys) +
               " captured=" + std::to_string((int)captured) +
               " pushed=" + std::to_string((int)pushed);
    }
};

}  // namespace

// GH #619 - Alt+Y (Command+Y on macOS) = Tape > Play/Stop, carried by the SDL frontend's chord tracker.
// Oracle: the issue text (a host shortcut in the SDL frontend too) and the existing chord policy of
// quick_snapshot_chord.h (the host modifier and no other: the Alt+Shift+F5 / GH #403 rules).
namespace {

struct YRouter {
    int keys = 0, y_presses = 0;
    void on_host_key(SDL_Scancode sc, bool pressed)
    {
        ++keys;
        if (sc == SDL_SCANCODE_Y && pressed) ++y_presses;
    }
    void release_all() {}
};

// The real SdlInput::poll() over real SDL events and the real wire_release_host_keys, with the key callback
// SdlApp's, restated in its order: the tracker sees the key first, a TapePlay chord is acted on and swallowed
// (its press never reaches the Router), an autorepeat is swallowed, the rest reaches the Router.
struct TapePlayRig {
    SdlInput                       in;
    pointer_capture::ReleaseFilter filter;
    jnext::QuickChordTracker       chords;
    YRouter                        router;
    int                            toggles = 0;
    bool                           pushed = true;

    TapePlayRig()
    {
        SDL_FlushEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST);
        sdl_pointer_release::wire_release_host_keys(
            in, router, filter,
            []() { return static_cast<SDL_Keymod>(SDL_KMOD_NONE); },
            []() { return false; },
            [](bool) {},
            [this](SDL_Scancode sc, bool pressed) {
                const jnext::QuickChord c = chords.on_key(static_cast<int>(sc), pressed);
                if (pressed && c == jnext::QuickChord::TapePlay) { ++toggles; return; }
                if (pressed && c == jnext::QuickChord::Repeat) return;
                router.on_host_key(sc, pressed);
            });
    }
    void batch(const std::vector<std::pair<SDL_Scancode, bool>>& keys)
    {
        for (const auto& k : keys) {
            SDL_Event ev{};
            ev.type = k.second ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
            ev.key.scancode = k.first;
            pushed = SDL_PushEvent(&ev) && pushed;
        }
        in.poll();
        in.poll();
    }
};

}  // namespace

[[gnu::noinline]] static void run_tape_play_chord_rows()
{
    using namespace jnext;
    const int Y = SDL_SCANCODE_Y;
    // Bit n = scancode 224+n: LCtrl LShift LAlt LGui RCtrl RShift RAlt RGui.
    const unsigned ctrl = 1u << 0, shift = 1u << 1, lalt = 1u << 2, lgui = 1u << 3, ralt = 1u << 6, rgui = 1u << 7;
    {   // HKL-TP-01
        check("HKL-TP-01", "tape_play_chord_held: left or right Alt + Y is Play/Stop; bare Y, Alt+Shift+Y, Ctrl+Alt+Y and Alt+GUI+Y are not; "
                           "in GUI mode GUI+Y is, Alt+Y is not; another key with Alt is not",
              tape_play_chord_held(Y, lalt) && tape_play_chord_held(Y, ralt) &&
              !tape_play_chord_held(Y, 0) && !tape_play_chord_held(Y, lalt | shift) &&
              !tape_play_chord_held(Y, ctrl | lalt) && !tape_play_chord_held(Y, lalt | lgui) &&
              tape_play_chord_held(Y, lgui, true) && tape_play_chord_held(Y, rgui, true) &&
              !tape_play_chord_held(Y, lalt, true) && !tape_play_chord_held(Y + 1, lalt));
    }
    {   // HKL-TP-02
        QuickChordTracker t;
        t.on_key(SDL_SCANCODE_LALT, true);
        const QuickChord first = t.on_key(Y, true);
        const QuickChord rep   = t.on_key(Y, true);
        t.on_key(Y, false);
        const QuickChord again = t.on_key(Y, true);
        t.on_key(Y, false);
        t.on_key(SDL_SCANCODE_LALT, false);
        const QuickChord bare = t.on_key(Y, true);
        check("HKL-TP-02", "QuickChordTracker: Alt+Y acts once, its autorepeat is swallowed, a fresh press acts again, a bare Y is nothing; "
                           "the scancode is SDL's Y",
              first == QuickChord::TapePlay && rep == QuickChord::Repeat && again == QuickChord::TapePlay &&
              bare == QuickChord::None && kTapePlayScancode == Y);
    }
    {   // HKL-TP-03
        const bool sdl_ok = SDL_Init(SDL_INIT_EVENTS);
        bool ok = false;
        std::string d;
        if (sdl_ok) {
            TapePlayRig r;
            r.batch({{SDL_SCANCODE_LALT, true}, {SDL_SCANCODE_Y, true}, {SDL_SCANCODE_Y, false},
                     {SDL_SCANCODE_LALT, false}});
            const int after_chord_toggles = r.toggles, after_chord_y = r.router.y_presses;
            r.batch({{SDL_SCANCODE_Y, true}, {SDL_SCANCODE_Y, false}});
            ok = r.pushed && after_chord_toggles == 1 && after_chord_y == 0 && r.toggles == 1 && r.router.y_presses == 1;
            d = "toggles=" + std::to_string(after_chord_toggles) + "/" + std::to_string(r.toggles) +
                " y=" + std::to_string(after_chord_y) + "/" + std::to_string(r.router.y_presses);
        }
        check("HKL-TP-03", "through a real SdlInput::poll(): Alt+Y toggles the tape once and the guest never sees a Y press; a bare Y reaches the Router and toggles nothing",
              ok, d);
        if (sdl_ok) SDL_Quit();
    }
}

int main()
{
    using host_key_latch::Latch;

    std::printf("Host key latch + serialiser test (GitHub issues #120, #268)\n");
    std::printf("====================================================\n");

    // --- HKL-01: a press is never delayed ----------------------------------
    {
        Latch l;
        check("HKL-01", "on_press always asserts the key immediately",
              l.on_press(KEY_A));
    }

    // --- HKL-02: THE DEFECT — press and release inside one frame gap -------
    // Without the latch this pair sets the matrix bit and clears it again with
    // no frame in between, and the guest never sees the key. The release must
    // be held back.
    {
        Latch l;
        l.on_press(KEY_A);
        check("HKL-02a", "a release with no frame since the press is deferred",
              !l.on_release(KEY_A));
        check("HKL-02b", "the latch reports the pending release",
              l.has_deferred());
    }

    // --- HKL-03: the deferred release is delivered by the next frame -------
    // The key must come up again — a hold that never ends would jam the key
    // down, which is a worse bug than the one being fixed.
    {
        Latch l;
        l.on_press(KEY_A);
        l.on_release(KEY_A);
        const auto due = frame_tick(l);
        check("HKL-03a", "the first tick that emulates a frame discharges it",
              due.size() == 1 && due[0] == KEY_A, got(due));
        check("HKL-03b", "nothing remains pending afterwards", !l.has_deferred());
    }

    // --- HKL-04: the hold lasts exactly one frame, not more ----------------
    // A second frame must not re-deliver the release.
    {
        Latch l;
        l.on_press(KEY_A);
        l.on_release(KEY_A);
        frame_tick(l);
        const auto second = frame_tick(l);
        check("HKL-04", "a release is discharged once, not on every frame",
              second.empty(), got(second));
    }

    // --- HKL-05: the normal path is untouched ------------------------------
    // A press that has already spanned a frame releases immediately, in the
    // same call. This is the case for every ordinary human keystroke, and the
    // latch must be a no-op there or it would add a frame of input lag to
    // everything.
    {
        Latch l;
        l.on_press(KEY_A);
        frame_tick(l);
        check("HKL-05a", "a release after a frame passes straight through",
              l.on_release(KEY_A));
        check("HKL-05b", "and defers nothing", !l.has_deferred());
    }

    // --- HKL-06: a held key never becomes deferred, however long -----------
    // Ten frames of a key held down, then a release: still immediate. Pins that
    // on_frames_ran() clears the freshness of keys that are STILL DOWN, not
    // just of those being released.
    {
        Latch l;
        l.on_press(KEY_A);
        for (int i = 0; i < 10; ++i) frame_tick(l);
        check("HKL-06", "a long-held key releases immediately",
              l.on_release(KEY_A) && !l.has_deferred());
    }

    // --- HKL-07: a stray release passes through ----------------------------
    // The key-up half of a chord pressed before the window had focus arrives
    // with no matching press. Deferring it would hold back a release for a key
    // that was never down.
    {
        Latch l;
        check("HKL-07", "a release with no preceding press is immediate",
              l.on_release(KEY_A) && !l.has_deferred());
    }

    // --- HKL-08: a re-press cancels the pending release --------------------
    // The key is physically down again; releasing it at the next frame would be
    // a lie. The two taps merge into one press. That merge is a documented
    // LIMITATION of jnext's frame-granular host-input delivery, NOT hardware
    // behaviour — membrane.vhd:99-155 has no debounce and no interrupt gating,
    // so real hardware can resolve two rapid taps. See the header.
    {
        Latch l;
        l.on_press(KEY_A);
        l.on_release(KEY_A);          // deferred
        l.on_press(KEY_A);            // down again before any frame
        check("HKL-08a", "a re-press clears the pending release",
              !l.has_deferred());
        const auto due = frame_tick(l);
        check("HKL-08b", "and no release is emitted at the next frame",
              due.empty(), got(due));
        // That frame ran with the key down, so the merged press HAS been seen:
        // its release is now immediate, exactly like any ordinary keystroke.
        check("HKL-08c", "the merged press ends normally once a frame has run",
              l.on_release(KEY_A) && !l.has_deferred());
    }

    // --- HKL-08d: a merged press with NO frame at all is still latched ------
    // Two taps inside one gap collapse into one press, and that press has still
    // not been seen — so its release must be deferred like any other.
    {
        Latch l;
        l.on_press(KEY_A);
        l.on_release(KEY_A);
        l.on_press(KEY_A);
        check("HKL-08d", "a merged press with no frame between defers its release",
              !l.on_release(KEY_A) && l.has_deferred());
        const auto due = frame_tick(l);
        check("HKL-08e", "and the merge discharges exactly one release",
              due.size() == 1 && due[0] == KEY_A, got(due));
    }

    // --- HKL-09: independent keys do not interfere -------------------------
    {
        Latch l;
        l.on_press(KEY_A);
        l.on_press(KEY_B);
        l.on_release(KEY_A);
        l.on_release(KEY_B);
        const auto due = frame_tick(l);
        check("HKL-09", "both keys deferred in one gap are both discharged",
              due.size() == 2 &&
              ((due[0] == KEY_A && due[1] == KEY_B) ||
               (due[0] == KEY_B && due[1] == KEY_A)), got(due));
    }

    // --- HKL-10: a repeated release does not queue twice -------------------
    // Duplicate key-up events (seen when a host hotkey handler and the normal
    // path both forward the same event) must not produce two clears.
    {
        Latch l;
        l.on_press(KEY_A);
        l.on_release(KEY_A);
        l.on_release(KEY_A);
        const auto due = frame_tick(l);
        check("HKL-10", "a duplicate release is not queued twice",
              due.size() == 1 && due[0] == KEY_A, got(due));
    }

    // --- HKL-11: a tick that emulated nothing must not discharge -----------
    // A paused debugger runs no frames, so the guest has still not looked at
    // the matrix. The caller is contracted not to call on_frames_ran() then;
    // this row pins that the hold genuinely survives such ticks, i.e. the state
    // lives in the latch and not in the caller's loop.
    {
        Latch l;
        l.on_press(KEY_A);
        l.on_release(KEY_A);
        check("HKL-11a", "the hold survives ticks that emulate nothing",
              l.has_deferred());
        const auto due = frame_tick(l);
        check("HKL-11b", "and is discharged by the first tick that does",
              due.size() == 1 && due[0] == KEY_A, got(due));
    }

    // --- HKL-12: out-of-range scancodes pass through unlatched -------------
    // The frontend feeds real SDL_Scancode values, but an unmapped or negative
    // code must never index the bitset.
    {
        Latch l;
        check("HKL-12a", "a negative scancode presses through",  l.on_press(-1));
        check("HKL-12b", "a negative scancode releases through", l.on_release(-1));
        check("HKL-12c", "an over-range scancode presses through",
              l.on_press(host_key_latch::MAX_KEYS));
        check("HKL-12d", "an over-range scancode releases through",
              l.on_release(host_key_latch::MAX_KEYS));
        check("HKL-12e", "and nothing is deferred for them", !l.has_deferred());
    }

    // --- HKL-13: reset() drops everything ----------------------------------
    // Cold boot reconstructs the Keyboard with an all-released matrix; a
    // surviving pending release would clear a bit belonging to a machine that
    // no longer exists.
    {
        Latch l;
        l.on_press(KEY_A);
        l.on_release(KEY_A);
        l.reset();
        check("HKL-13a", "reset clears pending releases", !l.has_deferred());
        const auto due = frame_tick(l);
        check("HKL-13b", "and none are emitted afterwards", due.empty(), got(due));
        check("HKL-13c", "reset also clears freshness, so a stray release passes",
              l.on_release(KEY_A));
    }

    // --- HKL-14: many taps across many frames stay in step -----------------
    // A soak over the realistic pattern (every tap shorter than a frame gap):
    // each tap must produce exactly one press and one release, and the latch
    // must never accumulate.
    {
        Latch l;
        int  discharged = 0;
        bool always_deferred = true;
        for (int i = 0; i < 200; ++i) {
            l.on_press(KEY_A);
            if (l.on_release(KEY_A)) always_deferred = false;
            discharged += static_cast<int>(frame_tick(l).size());
        }
        check("HKL-14a", "every sub-frame tap is deferred", always_deferred);
        check("HKL-14b", "200 taps discharge exactly 200 releases",
              discharged == 200, "discharged=" + std::to_string(discharged));
        check("HKL-14c", "no state accumulates", !l.has_deferred());
    }

    // --- HKL-15: alternating fast and slow taps -----------------------------
    // Mixed traffic: the latch must switch between deferring and passing
    // through without leaking state from one tap into the next.
    {
        Latch l;
        bool ok = true;
        for (int i = 0; i < 50; ++i) {
            // Slow tap: a frame runs while the key is down -> immediate.
            l.on_press(KEY_A);
            frame_tick(l);
            if (!l.on_release(KEY_A)) ok = false;
            if (!frame_tick(l).empty()) ok = false;
            // Fast tap: no frame while down -> deferred, then discharged.
            l.on_press(KEY_A);
            if (l.on_release(KEY_A)) ok = false;
            if (frame_tick(l).size() != 1) ok = false;
        }
        check("HKL-15", "alternating slow and fast taps stay independent", ok);
    }

    // =======================================================================
    // Router — THE GLUE. Rows above prove the policy; these prove the wiring.
    //
    // Every row here is written to fail on one specific mis-wiring that the
    // Latch suite alone cannot see: calling the wrong Latch method for an
    // event, ignoring on_release()'s return value, omitting the discharge loop,
    // or mis-gating the discharge on frames_rendered. Assertions are made
    // against the SINK — what the emulated keyboard was actually told — because
    // that, not the latch's internal state, is what the guest experiences.
    // =======================================================================

    // --- RT-01: a press reaches the keyboard, immediately and exactly once --
    // Fails if the press path calls on_release, or forgets the sink call.
    {
        FakeKeyboard kb; TestRouter r; r.attach(kb);
        r.on_host_key(KEY_A, true);
        check("RT-01", "a press is passed to the keyboard at once",
              kb.calls == Calls{{KEY_A, true}}, got(kb));
    }

    // --- RT-02: a sub-frame release is NOT passed on -------------------------
    // THE DEFECT, at the wiring level. Fails if the release path ignores what
    // on_release() returned and clears the key regardless — which is exactly
    // the pre-fix code, and exactly what a careless edit would restore.
    {
        FakeKeyboard kb; TestRouter r; r.attach(kb);
        r.on_host_key(KEY_A, true);
        r.on_host_key(KEY_A, false);
        check("RT-02", "a release with no frame since the press is withheld",
              kb.calls == Calls{{KEY_A, true}}, got(kb));
    }

    // --- RT-03: the discharge loop exists ------------------------------------
    // Fails outright if on_tick_end() drops the loop, or never calls
    // on_frames_ran() — the key would then stay jammed down forever.
    {
        FakeKeyboard kb; TestRouter r; r.attach(kb);
        r.on_host_key(KEY_A, true);
        r.on_host_key(KEY_A, false);
        r.on_tick_end(1);
        check("RT-03", "a tick that emulated a frame releases the held key",
              kb.calls == Calls{{KEY_A, true}, {KEY_A, false}}, got(kb));
    }

    // --- RT-04: the discharge is gated on frames_rendered --------------------
    // A paused tick must NOT discharge: no frame has looked at the matrix, so
    // releasing there reinstates the race. Fails if the gate is dropped, or
    // inverted, or written `>= 0` instead of `> 0`.
    {
        FakeKeyboard kb; TestRouter r; r.attach(kb);
        r.on_host_key(KEY_A, true);
        r.on_host_key(KEY_A, false);
        r.on_tick_end(0);
        check("RT-04a", "a tick that emulated nothing does not discharge",
              kb.calls == Calls{{KEY_A, true}}, got(kb));
        r.on_tick_end(-1);
        check("RT-04b", "a negative frame count does not discharge either",
              kb.calls == Calls{{KEY_A, true}}, got(kb));
        r.on_tick_end(1);
        check("RT-04c", "the first tick that does emulate discharges it",
              kb.calls == Calls{{KEY_A, true}, {KEY_A, false}}, got(kb));
    }

    // --- RT-05: an ordinary keystroke is completely unaffected ---------------
    // The no-regression row: press, a frame runs, release. The keyboard must
    // see exactly the two calls it saw before this change existed, in order and
    // at the same moments — no added latency, no duplicate.
    {
        FakeKeyboard kb; TestRouter r; r.attach(kb);
        r.on_host_key(KEY_A, true);
        r.on_tick_end(1);
        check("RT-05a", "a frame tick alone tells the keyboard nothing",
              kb.calls == Calls{{KEY_A, true}}, got(kb));
        r.on_host_key(KEY_A, false);
        check("RT-05b", "the release reaches the keyboard in the same call",
              kb.calls == Calls{{KEY_A, true}, {KEY_A, false}}, got(kb));
        r.on_tick_end(1);
        check("RT-05c", "and the next tick adds nothing",
              kb.calls == Calls{{KEY_A, true}, {KEY_A, false}}, got(kb));
    }

    // --- RT-06: a held key is never spuriously released ----------------------
    // Fails if the discharge releases everything it knows about rather than
    // only what was deferred — which would drop keys out from under the user
    // during gameplay, a far worse bug than the one being fixed.
    {
        FakeKeyboard kb; TestRouter r; r.attach(kb);
        r.on_host_key(KEY_A, true);
        for (int i = 0; i < 20; ++i) r.on_tick_end(1);
        check("RT-06", "a key held across 20 frames is never released",
              kb.calls == Calls{{KEY_A, true}}, got(kb));
    }

    // --- RT-07: the scancode survives the round trip -------------------------
    // The deferred release travels through the latch as an int and comes back
    // out cast to the sink's scancode type. Fails on a cast typo or an
    // index/value mix-up — with two keys deferred, a bug that emitted the
    // wrong one would be invisible with a single key.
    {
        FakeKeyboard kb; TestRouter r; r.attach(kb);
        r.on_host_key(KEY_B, true);
        r.on_host_key(KEY_B, false);
        r.on_tick_end(1);
        check("RT-07a", "the deferred release names the key that was pressed",
              kb.calls == Calls{{KEY_B, true}, {KEY_B, false}}, got(kb));

        // TWO TICKS, NOT ONE — changed for issue #268, and the change IS the
        // fix. B is a second non-modifier press inside the gap that A has not
        // been shown in yet, so the router now queues it instead of piling it
        // on top of A: the serialisation costs one more tick before the traffic
        // is complete. The property this row exists for is untouched — both
        // keys are released, once each, by name — and the SER-* rows below
        // pin the ordering itself.
        FakeKeyboard kb2; TestRouter r2; r2.attach(kb2);
        r2.on_host_key(KEY_A, true);
        r2.on_host_key(KEY_B, true);
        r2.on_host_key(KEY_A, false);
        r2.on_host_key(KEY_B, false);
        r2.on_tick_end(1);
        r2.on_tick_end(1);
        check("RT-07b", "two keys deferred together are both released, once each",
              kb2.count(KEY_A, false) == 1 && kb2.count(KEY_B, false) == 1 &&
              kb2.calls.size() == 4, got(kb2));
    }

    // --- RT-08: attach() re-binds and clears -------------------------------
    // Cold boot reconstructs the Keyboard. A release still pending must not be
    // delivered to the NEW machine, and must not be delivered to the old one
    // either. Fails if attach() forgets the reset, or does not re-point the
    // sink.
    {
        FakeKeyboard old_kb, new_kb; TestRouter r; r.attach(old_kb);
        r.on_host_key(KEY_A, true);
        r.on_host_key(KEY_A, false);      // deferred against the old machine
        r.attach(new_kb);                 // cold boot
        r.on_tick_end(1);
        check("RT-08a", "a pending release does not reach the new machine",
              new_kb.calls.empty(), got(new_kb));
        check("RT-08b", "nor is it retro-delivered to the old one",
              old_kb.calls == Calls{{KEY_A, true}}, got(old_kb));
        r.on_host_key(KEY_B, true);
        check("RT-08c", "and later events go to the new machine",
              new_kb.calls == Calls{{KEY_B, true}}, got(new_kb));
    }

    // --- RT-09: events arriving before attach() are DROPPED, not banked ------
    // QtApp registers the Qt key callback before the first attach(), so events
    // can reach the router with no sink bound. "Survives" is not a testable
    // property and must not be asserted as one (the original row here did
    // exactly that — `check(..., true)` — and was caught by
    // test/lint-assertions.sh, which exists because a 2026-04-14 audit found
    // whole subsystems passing on assertions that could not fail).
    //
    // The checkable property is what the machine sees. An unattached router
    // must DISCARD those events, not bank them: a router that queued them
    // would replay a keystroke into the emulated keyboard the moment it was
    // attached — a phantom key at boot, and again after every cold boot, since
    // attach() runs on both paths.
    {
        FakeKeyboard kb;
        TestRouter   r;
        // A full sub-frame tap plus a still-held key, all with no sink bound —
        // i.e. state the latch would be carrying if it had seen them.
        r.on_host_key(KEY_A, true);
        r.on_host_key(KEY_A, false);
        r.on_host_key(KEY_B, true);
        r.on_tick_end(1);

        r.attach(kb);
        check("RT-09a", "attaching does not replay anything from before it",
              kb.calls.empty(), got(kb));
        r.on_tick_end(1);
        check("RT-09b", "nor does the first tick after attaching",
              kb.calls.empty(), got(kb));

        // ...and the router is now indistinguishable from one that was never
        // used. Drive it and a fresh router through the SAME script — one
        // sub-frame tap (deferred) and one ordinary keystroke (immediate) — and
        // require identical sink traffic. This is what "survives" actually
        // means: leaked freshness or a stale deferred entry would make the
        // recovered router treat one of these two differently.
        const auto script = [](TestRouter& rr) {
            rr.on_host_key(KEY_A, true);
            rr.on_host_key(KEY_A, false);   // sub-frame tap -> release deferred
            rr.on_tick_end(1);              // ...and discharged here
            rr.on_host_key(KEY_B, true);
            rr.on_tick_end(1);              // B has now been seen by a frame
            rr.on_host_key(KEY_B, false);   // ordinary keystroke -> immediate
        };
        FakeKeyboard fresh_kb;
        TestRouter   fresh;
        fresh.attach(fresh_kb);
        script(r);
        script(fresh);
        check("RT-09c", "a recovered router matches a never-used one exactly",
              kb.calls == fresh_kb.calls, got(kb) + " vs " + got(fresh_kb));
        // Equality alone could be satisfied by both being wrong in the same
        // way, so pin the absolute traffic too.
        const Calls expected{{KEY_A, true},  {KEY_A, false},
                             {KEY_B, true},  {KEY_B, false}};
        check("RT-09d", "and that shared behaviour is the CORRECT one",
              kb.calls == expected, got(kb));
    }

    // --- RT-10: soak — the realistic pattern, end to end ---------------------
    // 200 sub-frame taps, one per tick: exactly 200 presses and 200 releases,
    // strictly alternating. Catches anything that accumulates, duplicates, or
    // drops one event in N — none of which a handful of scripted rows would.
    {
        FakeKeyboard kb; TestRouter r; r.attach(kb);
        for (int i = 0; i < 200; ++i) {
            r.on_host_key(KEY_A, true);
            r.on_host_key(KEY_A, false);
            r.on_tick_end(1);
        }
        bool alternating = kb.calls.size() == 400;
        for (size_t i = 0; alternating && i < kb.calls.size(); ++i) {
            if (kb.calls[i].first != KEY_A) alternating = false;
            if (kb.calls[i].second != (i % 2 == 0)) alternating = false;
        }
        check("RT-10", "200 sub-frame taps yield 200 clean press/release pairs",
              alternating, "n=" + std::to_string(kb.calls.size()));
    }

    // --- RT-11: the guest-visible invariant, over mixed traffic --------------
    // Whatever the mix of fast taps, slow taps and paused ticks, the sink must
    // never see two presses of a key with no release between them, nor a
    // release with no press — i.e. the router can never corrupt the matrix into
    // a stuck or double-pressed state. This is the property a user would feel.
    {
        FakeKeyboard kb; TestRouter r; r.attach(kb);
        for (int i = 0; i < 300; ++i) {
            r.on_host_key(KEY_A, true);
            if (i % 3 == 0) r.on_tick_end(1);      // slow tap
            r.on_host_key(KEY_A, false);
            if (i % 5 == 0) r.on_tick_end(0);      // a paused tick
            r.on_tick_end(1);
        }
        bool down = false, sane = true;
        for (const auto& c : kb.calls) {
            if (c.second == down) sane = false;    // repeat press or repeat release
            down = c.second;
        }
        check("RT-11a", "the sink never sees a repeated press or release", sane);
        check("RT-11b", "and the key is left released at the end", !down);
    }

    // =======================================================================
    // SDL frontend tick shape (GitHub issue #122).
    //
    // src/platform/sdl_app.cpp had the SAME defect as the Qt frontend and now
    // uses the SAME Router — but its tick is a DIFFERENT machine
    // (frame_sequencer.h:388-412), so the sequence of Router calls it produces
    // is not the one the RT-* rows above drive:
    //
    //   * SDL_PollEvent() drains the WHOLE host event queue at the top of one
    //     run() iteration (sdl_app.cpp:228), so a press and its release can
    //     arrive as one batch with no frame between them — this is the race;
    //   * the audio pacer then decides how many frames that iteration
    //     emulates: ZERO when the device queue is ahead of the card, TWO when
    //     it is catching up (sdl_app.cpp:272-287, audio_pacing.h);
    //   * only then does the tick discharge (sdl_app.cpp:292).
    //
    // These rows also assert something the RT-* rows deliberately do not: not
    // what the SINK was told, but what the GUEST could observe. See GuestView.
    // =======================================================================

    // --- SDL-01: THE DEFECT, as the SDL loop actually produces it ------------
    // One poll batch carrying a complete tap, then the tick's frame. Before the
    // fix the matrix bit was set and cleared inside that batch and the frame
    // sampled a released key: the keystroke was silently lost.
    {
        GuestView g; GuestRouter r; r.attach(g);
        sdl_tick(r, g, Calls{{KEY_A, true}, {KEY_A, false}}, 1);
        check("SDL-01a", "a tap delivered in one poll batch is still seen by a frame",
              g.frames_sampling_down() == 1,
              "frames_down=" + std::to_string(g.frames_sampling_down()));
        check("SDL-01b", "and the guest saw a press, not just a sink write",
              g.samples == std::vector<bool>{true}, got(g.kb));
    }

    // --- SDL-02: the key does not jam down -----------------------------------
    // The hold must end. A tap that never comes up is a worse bug than a tap
    // that is lost, and on this path nothing else would ever clear it.
    {
        GuestView g; GuestRouter r; r.attach(g);
        sdl_tick(r, g, Calls{{KEY_A, true}, {KEY_A, false}}, 1);
        sdl_tick(r, g, Calls{}, 1);
        check("SDL-02a", "the deferred release lands after exactly one frame",
              g.samples == std::vector<bool>{true, false}, got(g.kb));
        check("SDL-02b", "and the sink saw one press and one release",
              g.kb.calls == Calls{{KEY_A, true}, {KEY_A, false}}, got(g.kb));
    }

    // --- SDL-03: the audio pacer's ZERO-frame tick ---------------------------
    // frames_for_tick() returns 0 whenever the device queue is ahead of the
    // card, so an SDL iteration can legitimately emulate nothing. That tick has
    // not honoured the hold, and discharging on it would reinstate the race in
    // exactly the situation the pacer makes common. This is the SDL-specific
    // shape of RT-04a: here the zero comes from the audio pacer, not a pause.
    {
        GuestView g; GuestRouter r; r.attach(g);
        sdl_tick(r, g, Calls{{KEY_A, true}, {KEY_A, false}}, 0);
        check("SDL-03a", "a tick the pacer gave no frames sees nothing and holds",
              g.samples.empty() && g.kb.calls == Calls{{KEY_A, true}}, got(g.kb));
        sdl_tick(r, g, Calls{}, 1);
        check("SDL-03b", "the next tick that emulates finally shows the guest the key",
              g.samples == std::vector<bool>{true}, got(g.kb));
        sdl_tick(r, g, Calls{}, 1);
        check("SDL-03c", "and only then does it come up",
              g.samples == std::vector<bool>{true, false}, got(g.kb));
    }

    // --- SDL-04: the catch-up tick that emulates TWO frames ------------------
    // The other end of the pacer's range. Both frames must see the key, and the
    // release must be discharged ONCE — a discharge per frame rather than per
    // tick would clear a key the user is still holding.
    {
        GuestView g; GuestRouter r; r.attach(g);
        sdl_tick(r, g, Calls{{KEY_A, true}, {KEY_A, false}}, 2);
        check("SDL-04a", "both frames of a catch-up tick sample the key down",
              g.samples == std::vector<bool>{true, true}, got(g.kb));
        check("SDL-04b", "and the release is delivered exactly once",
              g.kb.count(KEY_A, false) == 1 && g.kb.calls.size() == 2, got(g.kb));
    }

    // --- SDL-05: an ordinary keystroke gains no latency ----------------------
    // The no-regression row for this path: a key held across a tick boundary
    // must come up in the very tick its release is polled, not one later. Fails
    // if the release path defers unconditionally instead of only when no frame
    // has run since the press.
    {
        GuestView g; GuestRouter r; r.attach(g);
        sdl_tick(r, g, Calls{{KEY_A, true}},  1);
        sdl_tick(r, g, Calls{{KEY_A, false}}, 1);
        check("SDL-05a", "the release polled in tick 2 is applied before its frame",
              g.samples == std::vector<bool>{true, false}, got(g.kb));
        check("SDL-05b", "no extra sink traffic was generated",
              g.kb.calls == Calls{{KEY_A, true}, {KEY_A, false}}, got(g.kb));
    }

    // --- SDL-06: a held key is not stolen by the pacer -----------------------
    // Keys are HELD in games. Across a run of ticks of every shape the pacer
    // produces, a key the user has not released must never come up.
    {
        GuestView g; GuestRouter r; r.attach(g);
        sdl_tick(r, g, Calls{{KEY_A, true}}, 1);
        for (int i = 0; i < 30; ++i) sdl_tick(r, g, Calls{}, i % 3);   // 0,1,2,...
        check("SDL-06a", "a held key is never released by any tick shape",
              g.kb.calls == Calls{{KEY_A, true}}, got(g.kb));
        check("SDL-06b", "and every emulated frame sampled it down",
              !g.samples.empty() &&
                  g.frames_sampling_down() == static_cast<int>(g.samples.size()),
              "down=" + std::to_string(g.frames_sampling_down()) + "/" +
                  std::to_string(g.samples.size()));
    }

    // --- SDL-07: soak — the property, over the pacer's whole tick mix --------
    // 300 taps, each delivered as one poll batch, across ticks that emulate 0,
    // 1 or 2 frames. THE invariant of issue #122: every tap is observed by at
    // least one frame. Nothing may be lost, and the key must be left up.
    {
        GuestView g; GuestRouter r; r.attach(g);
        int  taps = 0;
        bool every_tap_seen = true;
        for (int i = 0; i < 300; ++i) {
            const int before = g.frames_sampling_down();
            sdl_tick(r, g, Calls{{KEY_A, true}, {KEY_A, false}}, i % 3);
            ++taps;
            // A tap on a zero-frame tick is not lost, only postponed: the hold
            // survives, so give it the tick that follows before judging.
            if (i % 3 == 0) sdl_tick(r, g, Calls{}, 1);
            if (g.frames_sampling_down() <= before) every_tap_seen = false;
            sdl_tick(r, g, Calls{}, 1);            // let the release land
        }
        check("SDL-07a", "every one of 300 poll-batch taps is seen by a frame",
              every_tap_seen && taps == 300, "taps=" + std::to_string(taps));
        check("SDL-07b", "the sink saw exactly 300 presses and 300 releases",
              g.kb.count(KEY_A, true) == 300 && g.kb.count(KEY_A, false) == 300,
              got(g.kb));
        check("SDL-07c", "and the key is left up",
              !g.down && !r.latch().has_deferred());
    }

    // =======================================================================
    // Keystroke serialisation (GitHub issue #268).
    //
    // Every row below needs TWO keys to be expressible at all, which is
    // precisely why the 69 rows above could not see this defect: their fake
    // guest tracks one key. These assert on the SEQUENCE OF STATES the guest
    // sampled, one per emulated frame — the only thing the ZX ROM ever sees.
    // =======================================================================

    // --- SER-01: THE DEFECT — two taps in one gap must not fuse into a chord -
    // Measured against v1.0.30 under Xvfb: `xdotool key --delay 0 1 2` typed
    // NOTHING into 48K BASIC. Both digits were asserted at once, KEY-SCAN
    // (ROM 0x028E) returns "more than one key" for a two-key chord, and the
    // ROM discarded them.
    {
        MatrixGuest g; MatrixRouter r; r.attach(g);
        mtick(r, g, tap(SC_1) + tap(SC_2), 1);
        msettle(r, g, 6);   // GH #386: the second tap follows the first by TAP_SPACING_FRAMES
        check("SER-01a", "no frame ever samples two tapped keys together",
              !g.ever_together(SC_1, SC_2), got(g.samples));
        check("SER-01b", "the guest sees them sequentially, one per frame",
              g.keystrokes() == std::vector<std::vector<int>>{{SC_1}, {SC_2}},
              got(g.keystrokes()));
    }

    // --- SER-02: the WRONG-CHARACTER case, verbatim from the issue ----------
    // `xdotool key --delay 0 ctrl p` typed `"` — SYMBOL SHIFT + P — instead of
    // PRINT. Two independent taps decoded as one chord. A tap of SYMBOL SHIFT
    // alone types nothing (K-TEST returns no character for a shift on its own),
    // exactly as on hardware, so the correct outcome is one dead frame then P.
    {
        MatrixGuest g; MatrixRouter r; r.attach(g);
        mtick(r, g, tap(SC_SYM) + tap(SC_P), 1);
        msettle(r, g, 6);   // GH #386: see SER-01
        check("SER-02a", "a SYM tap and a P tap never coincide in one frame",
              !g.ever_together(SC_SYM, SC_P), got(g.samples));
        check("SER-02b", "the guest sees SYM alone, then P alone",
              g.keystrokes() == std::vector<std::vector<int>>{{SC_SYM}, {SC_P}},
              got(g.keystrokes()));
    }

    // --- SER-03: the genuine chord MUST survive -----------------------------
    // The mirror image of SER-02 and the reason this needed a design pass:
    // SYMBOL SHIFT still HELD when P goes down is how `"` is typed, and it must
    // reach the guest in ONE frame. The only difference from SER-02 is where
    // the shift's key-up sits in the stream.
    {
        MatrixGuest g; MatrixRouter r; r.attach(g);
        mtick(r, g, Calls{{SC_SYM, true}, {SC_P, true},
                          {SC_P, false},  {SC_SYM, false}}, 1);
        msettle(r, g, 4);
        check("SER-03a", "a held-shift chord occupies exactly one frame",
              g.keystrokes().size() == 1, got(g.keystrokes()));
        check("SER-03b", "and that frame has both the shift and the key down",
              g.keystrokes() == std::vector<std::vector<int>>{{SC_P, SC_SYM}},
              got(g.keystrokes()));
    }

    // --- SER-04: EVERY shifted character — the regression surface -----------
    // If the modifier set is wrong in either direction, every shifted character
    // breaks: a shift treated as an ordinary keystroke splits the chord across
    // two frames and the guest types the unshifted key instead. Both ZX shifts
    // against ten keys, each chord inside one gap. One literal row ID per
    // shift; the detail names the first key that failed.
    {
        const int keys[] = {SC_P, SC_M, SC_N, SC_O, SC_1,
                            SC_2, SC_3, SC_4, KEY_A, KEY_B};
        for (const int shift : {SC_CAPS, SC_SYM}) {
            bool        all_ok = true;
            std::string first_bad;
            for (const int k : keys) {
                MatrixGuest g; MatrixRouter r; r.attach(g);
                mtick(r, g, Calls{{shift, true}, {k, true},
                                  {k, false},    {shift, false}}, 1);
                msettle(r, g, 3);
                const std::vector<std::vector<int>> want{{k, shift}};   // k < 224
                if (g.keystrokes() != want) {
                    all_ok = false;
                    if (first_bad.empty())
                        first_bad = "key=" + std::to_string(k) + " " +
                                    got(g.keystrokes());
                }
            }
            if (shift == SC_CAPS)
                check("SER-04a", "CAPS SHIFT + every key lands in ONE frame",
                      all_ok, first_bad);
            else
                check("SER-04b", "SYMBOL SHIFT + every key lands in ONE frame",
                      all_ok, first_bad);
        }
    }

    // --- SER-05: a shift HELD across two keys shifts BOTH of them -----------
    // The serialiser splits the two keys into separate frames; the shift must
    // travel into both, or the second character comes out unshifted. Fails on
    // any design that treats the shift as one queue entry consumed by the first
    // key.
    {
        MatrixGuest g; MatrixRouter r; r.attach(g);
        mtick(r, g, Calls{{SC_SYM, true},
                          {SC_P, true}, {SC_P, false},
                          {SC_O, true}, {SC_O, false},
                          {SC_SYM, false}}, 1);
        msettle(r, g, 8);   // GH #386: see SER-01 (the second key lands 5 frames after the first)
        // GH #386: the two keys are now 5 frames apart, and the held shift sits
        // alone in the frames between them (a shift alone types nothing). The
        // assertion is about the frames that carry a KEY, so those are the ones
        // compared; "the shift is down in all of them" is the unchanged claim.
        std::vector<std::vector<int>> key_frames;
        for (const auto& f : g.keystrokes())
            if (f.size() > 1 || f[0] != SC_SYM) key_frames.push_back(f);
        check("SER-05", "a held shift accompanies every key it was held across",
              key_frames == std::vector<std::vector<int>>{{SC_P, SC_SYM},
                                                         {SC_O, SC_SYM}},
              got(g.keystrokes()));
    }

    // --- SER-06: ROLLOVER — the next key pressed before the last is released -
    // The normal fast-typing pattern, and the one the issue's reporter would
    // actually hit: v1 v2 ^1 ^2. Before the fix the only frame in the gap
    // sampled {1,2} and both characters were lost.
    {
        MatrixGuest g; MatrixRouter r; r.attach(g);
        mtick(r, g, Calls{{SC_1, true}, {SC_2, true},
                          {SC_1, false}, {SC_2, false}}, 1);
        msettle(r, g, 4);
        check("SER-06a", "rollover never presents the two keys in one frame",
              !g.ever_together(SC_1, SC_2), got(g.samples));
        check("SER-06b", "and both keys reach the guest, in order",
              g.keystrokes() == std::vector<std::vector<int>>{{SC_1}, {SC_2}},
              got(g.keystrokes()));
    }

    // --- SER-07: host Alt is a modifier too ---------------------------------
    // Keyboard::set_key latches the Alt VARIANT of a scancode at the key's
    // PRESS edge (keyboard.cpp:270-290), so Alt must still be down in the same
    // frame as the key it modifies. Split them and Alt+E stops being EDIT.
    {
        MatrixGuest g; MatrixRouter r; r.attach(g);
        mtick(r, g, Calls{{SC_ALT, true}, {SC_P, true},
                          {SC_P, false},  {SC_ALT, false}}, 1);
        msettle(r, g, 3);
        check("SER-07", "host Alt stays in the same frame as the key it modifies",
              g.keystrokes() == std::vector<std::vector<int>>{{SC_P, SC_ALT}},
              got(g.keystrokes()));
    }

    // --- SER-08: a shift tapped ALONE is still a keystroke ------------------
    // It must be shown to a frame, not swallowed as "only a modifier". On
    // hardware a tap of SYMBOL SHIFT is a real matrix event that the ROM sees
    // and decodes to nothing; software that polls port 0xFE directly can read
    // it, so the emulator may not discard it.
    {
        MatrixGuest g; MatrixRouter r; r.attach(g);
        mtick(r, g, tap(SC_SYM), 1);
        msettle(r, g, 2);
        check("SER-08", "a modifier tapped on its own is shown to a frame",
              g.keystrokes() == std::vector<std::vector<int>>{{SC_SYM}},
              got(g.keystrokes()));
    }

    // --- SER-09: NextZXOS menu navigation (the second symptom of #120) ------
    // Menu input is arrows + ENTER, all ordinary non-modifier scancodes (the
    // arrows via the extended-key register, keyboard.cpp:146-149). An arrow and
    // ENTER fused into {DOWN,ENTER} is not a menu input at all, and two
    // different arrows fused is a diagonal the menu never asked for.
    {
        MatrixGuest g; MatrixRouter r; r.attach(g);
        mtick(r, g, tap(SC_DOWN) + tap(SC_ENTER), 1);
        msettle(r, g, 8);   // GH #386: see SER-01
        check("SER-09a", "an arrow tap and an ENTER tap never coincide",
              !g.ever_together(SC_DOWN, SC_ENTER) &&
                  g.keystrokes() == std::vector<std::vector<int>>{{SC_DOWN},
                                                                 {SC_ENTER}},
              got(g.keystrokes()));

        MatrixGuest g2; MatrixRouter r2; r2.attach(g2);
        mtick(r2, g2, tap(SC_DOWN) + tap(SC_UP), 1);
        msettle(r2, g2, 8);   // GH #386: see SER-01
        check("SER-09b", "two different arrows in one gap stay two moves",
              !g2.ever_together(SC_DOWN, SC_UP) &&
                  g2.keystrokes() == std::vector<std::vector<int>>{{SC_DOWN},
                                                                  {SC_UP}},
              got(g2.keystrokes()));
    }

    // --- SER-10: FRAME-RATE INDEPENDENCE ------------------------------------
    // The whole point of the issue: severity was controlled entirely by the
    // frame rate. Six keystrokes delivered one per gap (a host keeping up) and
    // the SAME six crammed into ONE gap (a host at 18 FPS, or a paste) must
    // reach the guest identically. Nothing may be lost or reordered by
    // bunching — only delayed.
    {
        const int seq[] = {SC_1, SC_2, SC_3, SC_4, SC_P, SC_O};

        MatrixGuest ga; MatrixRouter ra; ra.attach(ga);
        for (const int k : seq) mtick(ra, ga, tap(k), 1);
        msettle(ra, ga, 30);   // GH #386: a bunched backlog drains one key per 5 frames

        MatrixGuest gb; MatrixRouter rb; rb.attach(gb);
        Calls all;
        for (const int k : seq) all = all + tap(k);
        mtick(rb, gb, all, 1);
        msettle(rb, gb, 30);   // GH #386: see above

        check("SER-10a", "bunching six keystrokes into one gap loses nothing",
              ga.keystrokes() == gb.keystrokes(),
              got(ga.keystrokes()) + " vs " + got(gb.keystrokes()));
        check("SER-10b", "and that shared sequence is the CORRECT one",
              gb.keystrokes() == std::vector<std::vector<int>>{
                  {SC_1}, {SC_2}, {SC_3}, {SC_4}, {SC_P}, {SC_O}},
              got(gb.keystrokes()));
    }

    // --- SER-11: autorepeat is not a keystroke ------------------------------
    // sdl_input.cpp:12 forwards every SDL_EVENT_KEY_DOWN, repeat flag and all
    // (Qt filters them itself, main_window.cpp:2250). A repeat enqueued as a
    // keystroke would drain at one per frame — slower than the host emits them
    // on a slow machine — and the key would stay down for seconds after the
    // user let go. It must be dropped outright.
    {
        MatrixGuest g; MatrixRouter r; r.attach(g);
        Calls held{{KEY_A, true}};
        for (int i = 0; i < 100; ++i) held.push_back({KEY_A, true});
        mtick(r, g, held, 1);
        check("SER-11a", "100 autorepeats of a held key are one press",
              g.kb.calls == Calls{{KEY_A, true}}, got(g.kb));
        check("SER-11b", "and none of them are queued",
              r.pending() == 0, "pending=" + std::to_string(r.pending()));
        mtick(r, g, Calls{{KEY_A, false}}, 1);
        msettle(r, g, 2);
        check("SER-11c", "the key still comes up when the host releases it",
              g.down.empty() && g.kb.count(KEY_A, false) == 1, got(g.kb));
    }

    // --- SER-12: the queue is BOUNDED and can never strand a key ------------
    // 800 events with no frame at all — the debugger-paused-and-mashing case,
    // the only way to outrun a one-keystroke-per-frame drain. The bound must
    // hold, and the overflow path must leave the matrix agreeing with the
    // host's real fingers: a stuck key is a far worse bug than a lost one.
    {
        MatrixGuest g; MatrixRouter r; r.attach(g);
        for (int i = 0; i < 200; ++i)
            for (const int k : {SC_1, SC_2}) {
                r.on_host_key(k, true);
                r.on_host_key(k, false);
            }
        check("SER-12a", "the pending queue never exceeds its bound",
              r.pending() <= host_key_latch::MAX_PENDING,
              "pending=" + std::to_string(r.pending()));
        msettle(r, g, 400);
        check("SER-12b", "after the flood no key is left stranded down",
              g.down.empty() && r.pending() == 0, got(g.samples));
        r.on_host_key(SC_1, true);
        msettle(r, g, 3);
        check("SER-12c", "and the host's next real keypress still arrives",
              g.down == std::set<int>{SC_1}, got(g.kb));
    }

    // --- SER-13: a same-key double tap is TWO keystrokes ---------------------
    // Two taps of the SAME key inside one gap used to reach the guest as one
    // continuous press across two frames (issue #120's documented residue,
    // deliberately left by #268: a released frame between them halved the drain
    // rate). GH #386 closes it. A queued tap now follows the previous one by
    // TAP_SPACING_FRAMES, and the ROM needs exactly that: the same key seen
    // again while its key set is still busy is a K-REPEAT, not a keystroke
    // (48.rom 0x0310), so "11" typed during a stall used to arrive as "1". The
    // IDs are kept; the assertions are inverted on purpose (owner decision D3).
    {
        MatrixGuest g; MatrixRouter r; r.attach(g);
        mtick(r, g, tap(KEY_A) + tap(KEY_A), 1);
        msettle(r, g, 9);
        std::vector<int> seen;
        for (size_t i = 0; i < g.samples.size(); ++i)
            if (!g.samples[i].empty()) seen.push_back(static_cast<int>(i));
        check("SER-13a", "same-key double tap reaches the guest as TWO keystrokes",
              g.keystrokes() == std::vector<std::vector<int>>{{KEY_A}, {KEY_A}},
              got(g.keystrokes()));
        check("SER-13b", "with released frames between the two presses (4 of them, K-REPEAT)",
              seen == std::vector<int>{0, 5} && g.samples[1].empty() &&
                  g.samples[2].empty() && g.samples[3].empty() && g.samples[4].empty(),
              got(g.samples));
    }

    // --- SER-14: a tick that emulated NOTHING must not drain ----------------
    // The #120 gate, extended to the queue. A paused tick has shown the guest
    // nothing, so releasing the keystroke in flight and applying the next one
    // would put two keystrokes into the same frame — the very defect.
    {
        MatrixGuest g; MatrixRouter r; r.attach(g);
        mtick(r, g, tap(SC_1) + tap(SC_2), 0);       // debugger paused
        check("SER-14a", "a zero-frame tick drains nothing",
              g.down == std::set<int>{SC_1} && r.pending() == 2,
              got(g.kb) + " pending=" + std::to_string(r.pending()));
        mtick(r, g, Calls{}, 1);
        mtick(r, g, Calls{}, 1);
        msettle(r, g, 8);   // GH #386: see SER-01
        check("SER-14b", "and the first tick that emulates resumes the order",
              g.keystrokes() == std::vector<std::vector<int>>{{SC_1}, {SC_2}},
              got(g.keystrokes()));
    }

    // --- SER-15: attach() clears the queue ----------------------------------
    // Cold boot reconstructs the Keyboard. RT-08/RT-09 pin that for the latch's
    // deferred release; the queue is a second thing that could be replayed into
    // a machine that never saw the keypress — a phantom keystroke at boot, and
    // again after every cold boot.
    {
        MatrixGuest old_g, new_g; MatrixRouter r; r.attach(old_g);
        mtick(r, old_g, tap(SC_1) + tap(SC_2), 0);   // queue loaded, nothing drained
        check("SER-15a", "the queue really is loaded before the cold boot",
              r.pending() == 2, "pending=" + std::to_string(r.pending()));
        r.attach(new_g);
        for (int i = 0; i < 5; ++i) { new_g.run_frame(); r.on_tick_end(1); }
        check("SER-15b", "no queued keystroke is replayed into the new machine",
              new_g.kb.calls.empty() && r.pending() == 0, got(new_g.kb));
    }

    // --- SER-16: GAMES — held keys accumulate, and none is ever lost --------
    // The price the Router header states, pinned so it cannot quietly grow.
    // Three keys pressed inside ONE gap and HELD DOWN: the serialiser stages
    // them one frame apart instead of presenting them together, because at the
    // moment the second press arrives nothing distinguishes two fingers at once
    // from rollover while typing — and not staggering is exactly what loses
    // both characters in SER-06.
    //
    // What must NOT happen is the part a player would feel: a key going
    // missing, one key replacing another, a key coming up while the host still
    // holds it, or the staging failing to converge. The cost is bounded at one
    // frame per extra key (20 ms at 50 FPS) and the keys ACCUMULATE.
    {
        MatrixGuest g; MatrixRouter r; r.attach(g);
        mtick(r, g, Calls{{SC_1, true}, {SC_2, true}, {SC_3, true}}, 1);
        msettle(r, g, 3);
        check("SER-16a", "three keys held from one gap all end up down together",
              g.down == std::set<int>{SC_1, SC_2, SC_3}, got(g.kb));
        check("SER-16b", "and none of them is ever released while the host holds it",
              g.kb.count(SC_1, false) == 0 && g.kb.count(SC_2, false) == 0 &&
                  g.kb.count(SC_3, false) == 0,
              got(g.kb));
        check("SER-16c", "converging at exactly one extra key per frame",
              g.samples.size() >= 3 &&
                  g.samples[0] == std::vector<int>{SC_1} &&
                  g.samples[1] == std::vector<int>{SC_1, SC_2} &&
                  g.samples[2] == std::vector<int>{SC_1, SC_2, SC_3},
              got(g.samples));
    }

    // =======================================================================
    // Spacing of QUEUED keystrokes, re-assert after a load, host actions as
    // barriers in the key queue (GitHub issue #386).
    //
    // ORACLE. The Spectrum ROM, not the Router: 48.rom's KEYBOARD routine keeps
    // two key sets (KSTATE $5C00/$5C04); every interrupt decrements each busy
    // set's counter and frees it at 0 (0x02C6-0x02D6, DEC (HL) at 0x02CB); a
    // new key needs a free set, with none free RET Z at 0x02F0 throws the key
    // away; LD (HL),$05 at 0x02F4 sets the counter to 5; the same key seen
    // again while its set is busy is a REPEAT, not a keystroke (K-REPEAT,
    // 0x0310). So a backlog replayed one keystroke per frame loses the third
    // distinct key and every repeated one; one keystroke per 5 frames loses
    // neither. input_integration_test ROMKB-* run this against the real ROM.
    // =======================================================================

    // The index of the first frame that sampled `sc` down, or -1.
    auto first_seen = [](const MatrixGuest& g, int sc) {
        for (size_t i = 0; i < g.samples.size(); ++i)
            if (std::find(g.samples[i].begin(), g.samples[i].end(), sc) !=
                g.samples[i].end())
                return static_cast<int>(i);
        return -1;
    };

    // --- TAPSP-01: three taps in one gap, a distinct 5-frame slot each -------
    {
        MatrixGuest g; MatrixRouter r; r.attach(g);
        mtick(r, g, tap(SC_1) + tap(SC_2) + tap(SC_3), 1);
        msettle(r, g, 14);
        const int a = first_seen(g, SC_1), b = first_seen(g, SC_2), c = first_seen(g, SC_3);
        check("TAPSP-01", "tap(1) tap(2) tap(3) in one gap are first sampled at frames 0, 5 and 10, never together",
              a == 0 && b == 5 && c == 10 &&
                  !g.ever_together(SC_1, SC_2) && !g.ever_together(SC_2, SC_3),
              "first=" + std::to_string(a) + "," + std::to_string(b) + "," +
                  std::to_string(c) + " " + got(g.keystrokes()));
    }

    // --- TAPSP-02: the same key twice is two keystrokes, 5 frames apart ------
    {
        MatrixGuest g; MatrixRouter r; r.attach(g);
        mtick(r, g, tap(KEY_A) + tap(KEY_A), 1);
        msettle(r, g, 9);
        std::vector<int> seen;
        for (size_t i = 0; i < g.samples.size(); ++i)
            if (!g.samples[i].empty()) seen.push_back(static_cast<int>(i));
        // K-REPEAT: the ROM needs the key's set freed (5 interrupts) between them.
        check("TAPSP-02", "a same-key double tap in one gap is two keystrokes, first seen exactly 5 frames apart with released frames between",
              seen == std::vector<int>{0, 5} && g.samples[1].empty() &&
                  g.samples[4].empty(),
              got(g.samples));
    }

    // --- TAPSP-03: an IDLE Router keeps the host's own timing ----------------
    {
        MatrixGuest g; MatrixRouter r; r.attach(g);
        mtick(r, g, tap(SC_1), 1);          // a stretched tap: spacing armed
        mtick(r, g, Calls{}, 1);
        mtick(r, g, Calls{{SC_2, true}}, 1);  // the queue is empty: lands at once
        check("TAPSP-03", "a press on an idle Router 2 frames after a stretched tap lands at once (host timing kept)",
              g.samples.size() == 3 && g.samples[2] == std::vector<int>{SC_2},
              got(g.samples));
    }

    // --- TAPSP-04: the spacing counts FRAMES, not ticks ----------------------
    {
        MatrixGuest g; MatrixRouter r; r.attach(g);
        mtick(r, g, tap(SC_1) + tap(SC_2), 1);   // 4 frames of spacing left
        mtick(r, g, Calls{}, 3);                 // 3 frames in one tick: 1 left
        check("TAPSP-04a", "one tick that emulated 3 frames counts 3 toward the spacing",
              first_seen(g, SC_2) == -1 && r.pending() == 2, got(g.samples));
        mtick(r, g, Calls{}, 1);                 // the last one
        check("TAPSP-04b", "so the next queued press is applied after exactly 5 frames in all",
              first_seen(g, SC_2) == -1 && g.down == std::set<int>{SC_2},
              got(g.kb));
        mtick(r, g, Calls{}, 1);
        check("TAPSP-04c", "and is first sampled by frame 5",
              first_seen(g, SC_2) == 5, got(g.samples));

        MatrixGuest z; MatrixRouter rz; rz.attach(z);
        mtick(rz, z, tap(SC_1) + tap(SC_2), 1);
        for (int i = 0; i < 20; ++i) mtick(rz, z, Calls{}, 0);   // paused: no frames
        check("TAPSP-04d", "ticks that emulated no frame count nothing toward the spacing",
              rz.pending() == 2 && first_seen(z, SC_2) == -1, "pending=" + std::to_string(rz.pending()));
    }

    // --- TAPSP-05: a cold boot or a focus loss forgets the spacing -----------
    {
        // After the reset the queued press must wait only for the frame (gate
        // (c)), not for 5 more frames of a tap of the machine that is gone.
        MatrixGuest old_g, new_g; MatrixRouter r; r.attach(old_g);
        mtick(r, old_g, tap(SC_1), 1);               // spacing armed
        r.attach(new_g);
        r.on_host_key(SC_2, true);                   // applied; awaits a frame
        r.on_host_key(SC_3, true);                   // queued behind it
        new_g.run_frame();
        r.on_tick_end(1);
        check("TAPSP-05a", "attach() clears the spacing: a queued press after a cold boot is not held back",
              new_g.down == std::set<int>{SC_2, SC_3}, got(new_g.kb));

        MatrixGuest g; MatrixRouter r2; r2.attach(g);
        mtick(r2, g, tap(SC_1), 1);                  // spacing armed
        r2.release_all();
        r2.on_host_key(SC_2, true);
        r2.on_host_key(SC_3, true);
        g.run_frame();
        r2.on_tick_end(1);
        check("TAPSP-05b", "release_all() clears the spacing too",
              g.down == std::set<int>{SC_2, SC_3}, got(g.kb));
    }

    // --- TAPSP-06: held keys are not taps: no spacing armed ------------------
    {
        MatrixGuest g; MatrixRouter r; r.attach(g);
        mtick(r, g, Calls{{SC_1, true}, {SC_2, true}}, 1);
        msettle(r, g, 1);
        check("TAPSP-06", "two keys held from one gap still converge one frame apart (SER-16 price)",
              g.samples.size() >= 2 && g.samples[0] == std::vector<int>{SC_1} &&
                  g.samples[1] == std::vector<int>{SC_1, SC_2},
              got(g.samples));
    }

    // --- RSYNC-01: reassert() puts back what a load wiped --------------------
    {
        MatrixGuest g; MatrixRouter r; r.attach(g);
        r.on_host_key(KEY_A, true);
        r.on_host_key(KEY_A, false);                 // release deferred: no frame yet
        g.down.clear();                              // a snapshot load wiped the matrix
        r.reassert();
        g.run_frame();
        const bool seen = g.samples.size() == 1 && g.samples[0] == std::vector<int>{KEY_A};
        r.on_tick_end(1);
        check("RSYNC-01", "after a wipe, reassert() shows the held key to the next frame and its release lands after that frame",
              seen && g.down.empty() && g.kb.count(KEY_A, false) == 1,
              got(g.samples) + " " + got(g.kb));
    }

    // --- RSYNC-02: reassert() re-applies only what the Router holds ----------
    {
        MatrixGuest g; MatrixRouter r; r.attach(g);
        mtick(r, g, tap(KEY_A), 1);
        r.on_tick_end(1);
        const size_t before = g.kb.calls.size();
        r.reassert();
        check("RSYNC-02a", "reassert() re-presses nothing the Router already released",
              g.kb.calls.size() == before, got(g.kb));

        MatrixGuest old_g, new_g; MatrixRouter r2; r2.attach(old_g);
        r2.on_host_key(KEY_B, true);                 // held on the machine that goes away
        r2.attach(new_g);
        r2.reassert();
        check("RSYNC-02b", "nor a key pressed before attach() (the new machine never had it)",
              new_g.kb.calls.empty(), got(new_g.kb));
    }

    // --- RSYNC-03: reassert() does not apply what is still QUEUED -------------
    // A is applied and awaiting its frame; B is queued behind it. A load wipes
    // the matrix. Only A is down in the Router's sink: B must not be shown early
    // (two keys in one frame is the #268 defect) and must still arrive in order.
    {
        MatrixGuest g; MatrixRouter r; r.attach(g);
        r.on_host_key(SC_1, true);                   // applied, awaiting a frame
        r.on_host_key(SC_2, true);                   // queued behind it
        g.down.clear();                              // the load wipes the matrix
        r.reassert();
        g.run_frame();
        const bool only_a = g.samples.size() == 1 && g.samples[0] == std::vector<int>{SC_1};
        r.on_tick_end(1);                            // A has been shown: B may land
        check("RSYNC-03", "reassert() re-presses only what the Router has applied: a key still queued waits for its frame",
              only_a && g.kb.count(SC_2, true) == 1 && g.down == std::set<int>{SC_1, SC_2},
              got(g.samples) + " " + got(g.kb));
    }

    // --- HACT-*: host actions are barriers in the key queue ------------------
    {
        MatrixGuest g; MatrixRouter r; r.attach(g);
        int ran = 0;
        r.on_host_action([&ran]() { ++ran; });
        check("HACT-01a", "on an idle Router a host action runs before on_host_action() returns",
              ran == 1);
        r.on_host_key(KEY_A, true);
        check("HACT-01b", "and a key pressed right after it is queued, not applied (the barrier)",
              g.kb.calls.empty() && r.pending() == 1, got(g.kb));
    }

    {
        // Host order: B 2 ENTER, then the action. It runs only once ENTER has
        // been shown to a frame and released.
        MatrixGuest g; MatrixRouter r; r.attach(g);
        int ran = 0; bool enter_seen_when_run = false; bool enter_down_when_run = true;
        for (const auto& e : tap(SC_1) + tap(SC_2) + tap(SC_ENTER)) r.on_host_key(e.first, e.second);
        r.on_host_action([&]() {
            ++ran;
            enter_seen_when_run = first_seen(g, SC_ENTER) >= 0;
            enter_down_when_run = g.down.count(SC_ENTER) != 0;
        });
        bool early = false;
        for (int i = 0; i < 20; ++i) {
            const int before = ran;
            g.run_frame();
            r.on_tick_end(1);
            if (before == 0 && ran == 1 && first_seen(g, SC_ENTER) < 0) early = true;
        }
        check("HACT-02", "an action queued behind B 2 ENTER runs once, only after ENTER was sampled and released",
              ran == 1 && enter_seen_when_run && !enter_down_when_run && !early &&
                  g.keystrokes() == std::vector<std::vector<int>>{{SC_1}, {SC_2}, {SC_ENTER}},
              "ran=" + std::to_string(ran) + " " + got(g.keystrokes()));
    }

    {
        // Immediate dispatch.
        MatrixGuest g; MatrixRouter r; r.attach(g);
        r.on_host_action([]() {});
        for (int i = 0; i < 6; ++i) { g.run_frame(); r.on_tick_end(1); }
        r.on_host_key(KEY_A, true);
        r.on_host_key(KEY_A, false);
        for (int i = 0; i < 6; ++i) { g.run_frame(); r.on_tick_end(1); }
        const bool held = g.kb.calls.empty() && r.pending() == 2;
        // Dispatch from the queue: tap(B), action, then a key typed after it.
        MatrixGuest g2; MatrixRouter r2; r2.attach(g2);
        int ran = 0;
        for (const auto& e : tap(SC_1)) r2.on_host_key(e.first, e.second);
        r2.on_host_action([&ran]() { ++ran; });
        r2.on_host_key(KEY_A, true);
        for (int i = 0; i < 12; ++i) { g2.run_frame(); r2.on_tick_end(1); }
        check("HACT-03", "keys typed after a dispatched action (immediate or from the queue) stay unapplied across ticks until action_done()",
              held && ran == 1 && first_seen(g2, KEY_A) == -1 && r2.pending() == 1,
              got(g.kb) + " " + got(g2.kb));
    }

    {
        // attach() keeps what was queued behind the barrier.
        MatrixGuest old_g, new_g; MatrixRouter r; r.attach(old_g);
        r.on_host_action([]() {});
        for (const auto& e : tap(KEY_A)) r.on_host_key(e.first, e.second);
        const bool queued = r.pending() == 2;
        r.attach(new_g);                              // the Quick Load's cold boot
        const bool kept = r.pending() == 2;
        for (int i = 0; i < 4; ++i) { new_g.run_frame(); r.on_tick_end(1); }
        check("HACT-04a", "attach() with the barrier up keeps the keys typed after the action and delivers them to the NEW machine",
              queued && kept && old_g.kb.calls.empty() &&
                  new_g.keystrokes() == std::vector<std::vector<int>>{{KEY_A}},
              got(new_g.keystrokes()));
        // ... and the barrier is gone: a fresh key is applied directly.
        new_g.kb.calls.clear();
        r.on_host_key(KEY_B, true);
        check("HACT-04b", "attach() lifts the barrier",
              new_g.kb.count(KEY_B, true) == 1, got(new_g.kb));
        // No barrier: attach() clears as always.
        MatrixGuest g3, g4; MatrixRouter r3; r3.attach(g3);
        mtick(r3, g3, tap(SC_1) + tap(SC_2), 0);
        const bool loaded = r3.pending() == 2;
        r3.attach(g4);
        check("HACT-04c", "attach() with no barrier still clears the queue",
              loaded && r3.pending() == 0);
    }

    {
        MatrixGuest g; MatrixRouter r; r.attach(g);
        int ran = 0;
        mtick(r, g, tap(SC_1), 0);                   // paused: 1 applied, release deferred
        r.on_host_action([&ran]() { ++ran; });       // gates closed: queued
        for (int i = 0; i < 5; ++i) mtick(r, g, Calls{}, 0);
        const bool waited = ran == 0 && r.pending() == 1;
        mtick(r, g, Calls{}, 1);
        check("HACT-05", "a zero-frame tick does not run a queued action; the first tick that emulates a frame does",
              waited && ran == 1, "ran=" + std::to_string(ran));
    }

    {
        MatrixGuest g; MatrixRouter r; r.attach(g);
        int ran = 0;
        for (const auto& e : tap(SC_1) + tap(SC_2)) r.on_host_key(e.first, e.second);
        r.on_host_action([&ran]() { ++ran; });
        r.release_all();                              // focus loss
        const bool kept = r.pending() == 1 && ran == 0;
        mtick(r, g, Calls{}, 1);
        check("HACT-06", "release_all() drops the queued keys, keeps the action, and it runs at the next tick that emulates a frame",
              kept && ran == 1 && first_seen(g, SC_2) == -1, "ran=" + std::to_string(ran));
    }

    {
        MatrixGuest g; MatrixRouter r; r.attach(g);
        int ran = 0;
        r.on_host_key(KEY_A, true);                   // awaiting a frame: everything queues
        for (int i = 0; i < 10; ++i) { r.on_host_key(KEY_B, true); r.on_host_key(KEY_B, false); }
        r.on_host_action([&ran]() { ++ran; });
        for (int i = 0; i < 200; ++i) { r.on_host_key(SC_1, true); r.on_host_key(SC_1, false); }
        const bool once = ran == 1;
        const bool applied_before = g.kb.count(KEY_B, true) == 10;
        const bool held_after = g.kb.count(SC_1, true) == 0 && r.pending() > 0;
        for (int i = 0; i < 3; ++i) { g.run_frame(); r.on_tick_end(1); }
        r.action_done();
        for (int i = 0; i < 10; ++i) { g.run_frame(); r.on_tick_end(1); }
        check("HACT-07", "an overflow flush runs a queued action exactly once, in order, and keeps the keys behind it queued",
              once && applied_before && held_after && ran == 1,
              "ran=" + std::to_string(ran) + " B=" + std::to_string(g.kb.count(KEY_B, true)));
    }

    {
        MatrixGuest g; MatrixRouter r; r.attach(g);
        r.on_host_action([]() {});
        for (const auto& e : tap(KEY_A) + tap(KEY_B)) r.on_host_key(e.first, e.second);
        for (int i = 0; i < 4; ++i) { g.run_frame(); r.on_tick_end(1); }
        const bool held = g.kb.calls.empty();
        r.action_done();
        for (int i = 0; i < 14; ++i) { g.run_frame(); r.on_tick_end(1); }
        check("HACT-08", "action_done() lifts the barrier: the held keys drain from the next tick that emulates, in order",
              held && g.keystrokes() == std::vector<std::vector<int>>{{KEY_A}, {KEY_B}},
              got(g.keystrokes()));
    }

    {
        // The wiring function the Qt window uses: a request raised by the
        // window reaches the Router as an action and records itself in `pending`.
        struct Src {
            std::function<void(int)> cb;
            void set_host_action_callback(std::function<void(int)> f) { cb = std::move(f); }
        };
        MatrixGuest g; MatrixRouter r; r.attach(g);
        Src src; int pending = 0;
        wire_host_actions(src, r, pending);
        const bool wired = static_cast<bool>(src.cb);
        r.on_host_key(KEY_A, true);                   // a key typed before the request
        if (src.cb) src.cb(7);
        const bool waits = pending == 0;
        g.run_frame(); r.on_tick_end(1);
        check("HACT-09", "wire_host_actions(): a window request waits behind the typed keys, then records itself in `pending`",
              wired && waits && pending == 7, "pending=" + std::to_string(pending));
    }

    // --- HACT-10: an action waits for a key just applied to be SHOWN ---------
    // [X applied, A queued, action queued]: the drain applies A and must stop at
    // the action until a frame has sampled A.
    {
        MatrixGuest g; MatrixRouter r; r.attach(g);
        int ran = 0; bool a_seen_when_run = false;
        r.on_host_key(SC_1, true);                   // applied, awaiting a frame
        r.on_host_key(SC_2, true);                   // queued
        r.on_host_action([&]() { ++ran; a_seen_when_run = first_seen(g, SC_2) >= 0; });
        g.run_frame(); r.on_tick_end(1);             // drain applies SC_2, not the action
        const bool waited = ran == 0 && g.down.count(SC_2) == 1;
        g.run_frame(); r.on_tick_end(1);             // SC_2 has been sampled now
        check("HACT-10", "a queued action does not run in the tick that applies the key before it, only after a frame has sampled that key",
              waited && ran == 1 && a_seen_when_run, "ran=" + std::to_string(ran));
    }

    // --- HACT-11: attach() under a barrier keeps what the host holds ---------
    // The key B queued behind the barrier is still held by the host. Its
    // autorepeat after the cold boot is dropped (host_down_), not queued again.
    {
        MatrixGuest old_g, new_g; MatrixRouter r; r.attach(old_g);
        r.on_host_action([]() {});
        r.on_host_key(KEY_B, true);                  // queued behind the barrier
        r.attach(new_g);                             // the Quick Load's cold boot
        r.on_host_key(KEY_B, true);                  // SDL autorepeat
        check("HACT-11", "attach() under a barrier keeps the host's held keys: an autorepeat of a queued key is not queued again",
              r.pending() == 1, "pending=" + std::to_string(r.pending()));
    }

    // --- HACT-12: release_all() leaves the barrier up -------------------------
    // A focus loss between raising an action and servicing it must not let keys
    // reach the machine before the save or load.
    {
        MatrixGuest g; MatrixRouter r; r.attach(g);
        r.on_host_action([]() {});                   // dispatched: barrier up
        r.release_all();
        r.on_host_key(KEY_A, true);
        const bool held = g.kb.calls.empty() && r.pending() == 1;
        for (int i = 0; i < 3; ++i) { g.run_frame(); r.on_tick_end(1); }
        const bool still = g.kb.calls.empty();
        r.action_done();
        g.run_frame(); r.on_tick_end(1);
        check("HACT-12", "release_all() does not lift the barrier: a key pressed after it stays queued until action_done()",
              held && still && g.kb.count(KEY_A, true) == 1, got(g.kb));
    }

    // =======================================================================
    // Releasing everything when the keyboard goes away (GitHub issue #268,
    // third symptom).
    //
    // A Qt popup or a focus change takes the keyboard MID-KEYSTROKE, and the
    // key-up that follows is delivered to whatever took it, never to the
    // emulator window. Measured on the product: opening the File menu with
    // Alt+F swallowed both the `F` key-up and the `Alt` key-up, leaving the
    // guest with host Alt asserted for the rest of the session — after which
    // Keyboard::set_key reads E/G/C as their ALT variants (EDIT / GRAPH /
    // CAPS LOCK, keyboard.cpp:248-250) and those letters silently stop
    // appearing. With an ordinary letter stranded instead, the 48K ROM's own
    // auto-repeat fills the BASIC line with it.
    //
    // The frontend answers with release_all(). The rows below pin WHAT it
    // releases, and just as importantly what it does NOT.
    // =======================================================================

    // --- RLS-01: the key the sink is holding really is released -------------
    {
        FakeKeyboard kb; TestRouter r; r.attach(kb);
        r.on_host_key(SC_P, true);
        r.on_tick_end(1);                  // a frame has sampled it; still down
        kb.calls.clear();
        r.release_all();
        check("RLS-01", "losing the keyboard releases the key the guest is holding",
              kb.count(SC_P, false) == 1 && kb.count(SC_P, true) == 0, got(kb));
    }

    // --- RLS-02: the reported case — host Alt, whose key-up never came ------
    // A modifier is the damaging one precisely because it is invisible: no
    // character is stuck on screen, three letters just stop working.
    {
        FakeKeyboard kb; TestRouter r; r.attach(kb);
        r.on_host_key(SC_ALT, true);
        r.on_tick_end(1);
        kb.calls.clear();
        r.release_all();                   // the menu ate the Alt key-up
        check("RLS-02", "a stranded host modifier is released too",
              kb.count(SC_ALT, false) == 1, got(kb));
    }

    // --- RLS-03: a key the SINK never held is not "released" ----------------
    // Not mere tidiness. The three `s_compound[]` keys write two matrix bits
    // directly and all three share the Symbol Shift cell {7,1} — `/` is SS+V,
    // `-` is SS+J, `=` is SS+L (keyboard.cpp:280-282) — so clearing a `/` that
    // was never pressed would clear a Symbol Shift the user really is holding.
    // Only what was applied is undone, which is why the Router tracks the
    // SINK's state and not the host's.
    {
        FakeKeyboard kb; TestRouter r; r.attach(kb);
        r.on_host_key(SC_P, true);         // applied
        r.on_host_key(SC_O, true);         // queued: gate (c) is armed
        check("RLS-03a", "the second press really is still queued",
              r.pending() == 1 && kb.count(SC_O, true) == 0, got(kb));
        kb.calls.clear();
        r.release_all();
        check("RLS-03b", "only the applied key is released, never the queued one",
              kb.count(SC_P, false) == 1 && kb.count(SC_O, false) == 0 &&
                  kb.count(SC_O, true) == 0,
              got(kb));
        // ...and it must not arrive LATER either. A queued press was aimed at
        // the guest before the keyboard went away; draining it afterwards
        // types a character into a machine the user had already left.
        kb.calls.clear();
        r.on_tick_end(1);
        check("RLS-03c", "and the queued press is not drained in afterwards",
              kb.count(SC_O, true) == 0, got(kb));
    }

    // --- RLS-04: the Router is usable again immediately ---------------------
    // A release_all() that left ANY piece of its state behind turns one focus
    // change into a half-wedged keyboard, which is worse than the defect it
    // fixes. There is one row per piece, because a single row covering the lot
    // passes as soon as any one of them is right.
    {
        MatrixGuest g; MatrixRouter r; r.attach(g);
        mtick(r, g, Calls{{SC_P, true}}, 1);
        r.release_all();
        const size_t before = g.samples.size();
        mtick(r, g, tap(SC_O), 1);
        msettle(r, g, 3);
        bool saw_o = false, saw_p_again = false;
        for (size_t i = before; i < g.samples.size(); ++i) {
            for (int sc : g.samples[i]) {
                if (sc == SC_O) saw_o = true;
                if (sc == SC_P) saw_p_again = true;
            }
        }
        check("RLS-04a", "the next keystroke is shown to a frame as usual",
              saw_o && !saw_p_again, got(g.samples));
    }

    // The LATCH's deferred list, and — the row that matters — the key it
    // refers to. This is the ONE state in which the two bitsets disagree, and
    // it is why they are two:
    //
    //   press P   -> sink_down_[P]=1, host_down_[P]=1
    //   release P -> host_down_[P] is cleared UNCONDITIONALLY at the top of
    //                on_host_key, while latch_.on_release() DEFERS the sink
    //                release because no frame has run. sink_down_[P] is still 1.
    //   focus lost -> release_all() must find P through sink_down_.
    //
    // A release_all() that consulted host_down_ — the obvious "simplification"
    // of the split — skips P here, and because it also calls latch_.reset() the
    // deferred record is discarded with it. P is then down in the guest matrix
    // for the rest of the session with nothing left that could ever clear it:
    // the stuck key #120 and #268 are both about, reintroduced by the fix for
    // them. RLS-04f is what refuses it; asserting only has_deferred() passes
    // whichever bitset the loop reads.
    {
        FakeKeyboard kb; TestRouter r; r.attach(kb);
        r.on_host_key(SC_P, true);
        r.on_host_key(SC_P, false);        // no frame yet -> the Latch defers it
        check("RLS-04b", "the release really is deferred, and the sink has not had it",
              r.latch().has_deferred() && kb.count(SC_P, false) == 0, got(kb));
        kb.calls.clear();
        r.release_all();
        check("RLS-04c", "and losing the keyboard clears the deferred release",
              !r.latch().has_deferred(), got(kb));
        check("RLS-04f", "by RELEASING the key to the sink, not by forgetting it",
              kb.count(SC_P, false) == 1, got(kb));
    }

    // The HOST-held set. It is what suppresses autorepeat, so a key still
    // listed there swallows the host's next genuine key-DOWN for it.
    {
        FakeKeyboard kb; TestRouter r; r.attach(kb);
        r.on_host_key(SC_P, true);
        r.release_all();
        kb.calls.clear();
        r.on_host_key(SC_P, true);         // the host presses it again
        check("RLS-04d", "a key pressed again after the focus loss is not eaten as autorepeat",
              kb.count(SC_P, true) == 1, got(kb));
    }

    // Gate (c). Left armed, the first press after the focus loss is applied but
    // the SECOND one queues behind a keystroke that no longer exists.
    {
        FakeKeyboard kb; TestRouter r; r.attach(kb);
        r.on_host_key(SC_P, true);         // arms gate (c)
        r.release_all();
        r.on_host_key(SC_O, true);
        check("RLS-04e", "and the first press after it is applied, not queued",
              r.pending() == 0 && kb.count(SC_O, true) == 1, got(kb));
    }

    // --- RLS-05: before attach(), it does nothing at all --------------------
    // The frontend can lose focus before the first cold boot has bound a
    // Keyboard — MainWindow is shown and can be focused out well before
    // QtApp::init() reaches wire_host_keys(). A null sink must be a no-op that
    // leaves the Router usable, not a crash and not a wedge.
    {
        TestRouter r;
        r.release_all();                   // no sink yet
        FakeKeyboard kb; r.attach(kb);
        r.on_host_key(SC_P, true);
        check("RLS-05", "release_all before attach() leaves the Router usable",
              r.pending() == 0 && !r.latch().has_deferred() &&
                  kb.count(SC_P, true) == 1,
              got(kb));
    }

    // --- RLS-06: a key already UP is not released a second time -------------
    // A spurious set_key(sc, false) is not free: the `s_compound[]` keys share
    // the Symbol Shift cell, so re-clearing one that is already up can clear a
    // Symbol Shift that is legitimately held. There are two ways a key leaves
    // the sink — the release path and the Latch's discharge — and each has to
    // say so.
    {
        FakeKeyboard kb; TestRouter r; r.attach(kb);
        r.on_host_key(SC_P, true);
        r.on_tick_end(1);                  // a frame ran: the release is immediate
        r.on_host_key(SC_P, false);
        kb.calls.clear();
        r.release_all();
        check("RLS-06a", "a key released the ordinary way is not released again",
              kb.calls.empty(), got(kb));
    }
    {
        FakeKeyboard kb; TestRouter r; r.attach(kb);
        r.on_host_key(SC_P, true);
        r.on_host_key(SC_P, false);        // deferred by the Latch
        r.on_tick_end(1);                  // ...and discharged here
        kb.calls.clear();
        r.release_all();
        check("RLS-06b", "nor is one the Latch discharged",
              kb.calls.empty(), got(kb));
    }

    // =======================================================================
    // THE WIRING (GitHub issue #268). Ungated on purpose: host_hotkey_test is
    // Qt-only, and the SDL frontend needs the same guarantee.
    //
    // WHY THESE ROWS EXIST AT ALL. The policy above is proved to death and
    // that proves nothing about whether a frontend CALLS it. Measured, not
    // supposed: with the Qt keyboard-lost binding written inline in QtApp,
    // deleting it failed no row in any suite. wire_host_keys() exists so the
    // binding is a named function a test can drive, and these rows are what
    // make deleting a line of it fail.
    //
    // The residual, stated rather than hidden: a frontend that never calls
    // wire_host_keys() at all is not caught here. It cannot be — that needs a
    // live QApplication or a live SDL window. It IS caught elsewhere, and by
    // construction rather than by luck: the call binds the KEY path too, so
    // dropping it leaves the frontend with no keyboard, which is exactly what
    // the `qt-keypress-func` and `sdl-keypress-func` regression rows assert.
    // That is why the three-argument overload takes the key callback instead
    // of letting the caller bind it separately.
    // =======================================================================

    // A stand-in for a frontend's key surface: the two setters wire_host_keys()
    // uses, and nothing else. Deliberately NOT MainWindow or SdlInput — this is
    // about the wiring function, and either of those would drag a whole
    // frontend in to prove one binding.
    struct FakeSource {
        std::function<void(int, bool)> on_key;
        std::function<void()>          on_lost;
        void set_key_callback(std::function<void(int, bool)> cb) { on_key = std::move(cb); }
        void set_keyboard_lost_callback(std::function<void()> cb) { on_lost = std::move(cb); }
    };

    // --- HKW-01: the two-argument form binds BOTH directions ---------------
    {
        FakeKeyboard kb; TestRouter r; r.attach(kb);
        FakeSource src;
        wire_host_keys(src, r);
        check("HKW-01a", "the plain-forward form binds the key path",
              static_cast<bool>(src.on_key), "on_key unset");
        check("HKW-01b", "and the keyboard-loss path with it",
              static_cast<bool>(src.on_lost), "on_keyboard_lost unset");
    }

    // --- HKW-02: the three-argument form keeps the caller's key callback ---
    // The SDL frontend filters its host hotkeys (F1..F11, Ctrl+Alt) inside its
    // own callback, so it supplies one. The overload must install THAT and
    // still bind the loss path.
    {
        FakeKeyboard kb; TestRouter r; r.attach(kb);
        FakeSource src;
        int mine = 0;
        wire_host_keys(src, r, [&mine](int, bool) { ++mine; });
        if (src.on_key) src.on_key(SC_P, true);
        check("HKW-02a", "the caller's own key callback is the one installed",
              mine == 1 && kb.calls.empty(),
              "mine=" + std::to_string(mine) + " " + got(kb));
        check("HKW-02b", "and the keyboard-loss path is bound anyway",
              static_cast<bool>(src.on_lost), "on_keyboard_lost unset");
    }

    // --- HKW-03: what the loss callback actually does ----------------------
    // Binding something is not the claim; releasing the guest's keys is.
    {
        FakeKeyboard kb; TestRouter r; r.attach(kb);
        FakeSource src;
        wire_host_keys(src, r);
        // Both callbacks are INVOKED here, so both must be checked before the
        // call: a mutation that leaves one unbound has to FAIL this row, not
        // throw bad_function_call out of the suite. (Measured — it did.)
        if (src.on_key) src.on_key(SC_P, true);
        r.on_tick_end(1);
        kb.calls.clear();
        if (src.on_lost) src.on_lost();
        check("HKW-03", "firing it releases the key the guest is holding",
              static_cast<bool>(src.on_key) && static_cast<bool>(src.on_lost) &&
                  kb.count(SC_P, false) == 1,
              std::string("on_key=") + (src.on_key ? "set" : "UNSET") +
                  " on_lost=" + (src.on_lost ? "set" : "UNSET") + " " + got(kb));
    }

    // --- HKW-04: the SDL frontend really raises it -------------------------
    // Through the REAL SdlInput::poll() and a REAL SDL_EVENT_WINDOW_FOCUS_LOST
    // pushed onto SDL's own queue. Only the events subsystem is needed — no
    // window, no video driver — which is what lets this live in an ungated
    // suite. Without it the SDL side of #268 would rest on a hand-read `case`.
    {
        if (!SDL_Init(SDL_INIT_EVENTS)) {
            check("HKW-04a", "SdlInput reports a lost keyboard", false,
                  std::string("SDL_Init(EVENTS) failed: ") + SDL_GetError());
            check("HKW-04b", "and a key event still reaches on_key", false,
                  "SDL_Init(EVENTS) failed");
        } else {
            SdlInput in;
            int lost = 0, keys = 0;
            in.on_keyboard_lost = [&lost]() { ++lost; };
            in.on_key = [&keys](SDL_Scancode, bool) { ++keys; };

            SDL_Event ev{};
            ev.type = SDL_EVENT_WINDOW_FOCUS_LOST;
            ev.window.windowID = 1;
            const bool pushed = SDL_PushEvent(&ev);

            SDL_Event kev{};
            kev.type = SDL_EVENT_KEY_DOWN;
            kev.key.scancode = SDL_SCANCODE_P;
            const bool pushed_key = SDL_PushEvent(&kev);

            in.poll();
            // `pushed` is part of the condition: a push that silently failed
            // would leave lost == 0 and read exactly like a missing case.
            check("HKW-04a", "SdlInput reports a lost keyboard",
                  pushed && lost == 1,
                  "pushed=" + std::to_string((int)pushed) +
                      " lost=" + std::to_string(lost));
            check("HKW-04b", "and a key event still reaches on_key",
                  pushed_key && keys == 1,
                  "pushed=" + std::to_string((int)pushed_key) +
                      " keys=" + std::to_string(keys));
            SDL_Quit();
        }
    }

    // --- HKL-SK: the script host keys Alt+1..Alt+8 (GH #26 WP5) ------------
    // The SDL frontend's path, and the Qt window's: both feed this Router.
    {
        using namespace host_key_latch;
        const int LALT = SC_LALT, RALT = SC_RALT, LCTRL = SC_LCTRL, LSHIFT = SC_LSHIFT;
        auto digit = [](int n) { return n == 0 ? SC_DIGIT_8 + 2 : SC_DIGIT_1 + n - 1; };   // 0 is 39
        struct FakeBackend {
            std::vector<std::string> raised;
            void raise_host_event(int, const std::string& name) { raised.push_back(name); }
        };
        auto names = [](const std::vector<std::string>& v) {
            std::string s;
            for (const auto& x : v) s += x + " ";
            return s;
        };

        // HKL-SK-01: each of Alt+1..Alt+8 (left Alt for the odd keys, right
        // Alt for the even ones) raises scriptN through wire_script_keys, and
        // neither the digit's press nor its release reaches the guest.
        {
            FakeKeyboard kb;
            TestRouter r;
            r.attach(kb);
            FakeBackend be;
            wire_script_keys(r, be);
            bool clean = true;
            for (int n = 1; n <= 8; ++n) {
                const int alt = n % 2 ? LALT : RALT;
                r.on_host_key(alt, true);
                r.on_host_key(digit(n), true);
                r.on_host_key(digit(n), false);
                r.on_host_key(alt, false);
                r.on_tick_end(1);
                if (kb.count(digit(n), true) || kb.count(digit(n), false)) clean = false;
            }
            check("HKL-SK-01", "Alt+1..Alt+8 each raise `scriptN` once (left or right Alt) and the "
                               "digit's press and release never reach the guest",
                  clean && names(be.raised) == "script1 script2 script3 script4 script5 script6 script7 script8 ",
                  names(be.raised) + got(kb));
        }
        // HKL-SK-02: Alt+9, Alt+0, a plain digit, Ctrl+Alt+1 and Shift+Alt+1
        // are not the chord: they reach the guest and raise nothing.
        {
            FakeKeyboard kb;
            TestRouter r;
            r.attach(kb);
            FakeBackend be;
            wire_script_keys(r, be);
            auto tap = [&](std::vector<int> mods, int key) {
                for (int m : mods) r.on_host_key(m, true);
                r.on_host_key(key, true);
                r.on_tick_end(1);
                r.on_host_key(key, false);
                for (int m : mods) r.on_host_key(m, false);
                r.on_tick_end(1);
            };
            tap({LALT}, digit(9));
            tap({LALT}, digit(0));
            tap({}, digit(1));
            tap({LCTRL, LALT}, digit(2));
            tap({LSHIFT, LALT}, digit(3));
            check("HKL-SK-02", "Alt+9, Alt+0, a plain 1, Ctrl+Alt+2 and Shift+Alt+3 are not script keys: "
                               "each reaches the guest, pressed and released, and nothing is raised",
                  be.raised.empty() && kb.count(digit(9), true) == 1 && kb.count(digit(9), false) == 1 &&
                      kb.count(digit(0), true) == 1 && kb.count(digit(1), true) == 1 &&
                      kb.count(digit(2), true) == 1 && kb.count(digit(3), true) == 1 &&
                      kb.count(digit(3), false) == 1,
                  names(be.raised) + got(kb));
        }
        // HKL-SK-03: the release is swallowed even when Alt went up first; an
        // autorepeat of a held chord raises nothing more; release_all() forgets
        // a chord whose key-up went elsewhere, so the next Alt+N works.
        {
            FakeKeyboard kb;
            TestRouter r;
            r.attach(kb);
            std::vector<int> keys;
            r.set_script_key_callback([&keys](int n) { keys.push_back(n); });
            r.on_host_key(LALT, true);
            r.on_host_key(digit(4), true);
            r.on_host_key(digit(4), true);      // autorepeat
            r.on_host_key(LALT, false);
            r.on_host_key(digit(4), false);     // after Alt: still the host's
            r.on_tick_end(1);
            const bool step1 = keys == std::vector<int>{4} && kb.count(digit(4), true) == 0 &&
                               kb.count(digit(4), false) == 0;
            r.on_host_key(LALT, true);
            r.on_host_key(digit(5), true);
            r.release_all();                    // the key-up went to another window
            r.on_host_key(LALT, true);
            r.on_host_key(digit(5), true);
            check("HKL-SK-03", "the digit's release is swallowed even after Alt went up, an autorepeat "
                               "raises nothing more, and after release_all() the same chord raises again",
                  step1 && keys == std::vector<int>{4, 5, 5} && kb.count(digit(5), true) == 0,
                  got(keys) + " " + got(kb));
        }
        // HKL-SK-06: the RIGHT-hand Ctrl, Shift and GUI keys make a different
        // chord exactly as the left-hand ones do.
        {
            FakeKeyboard kb;
            TestRouter r;
            r.attach(kb);
            std::vector<int> keys;
            r.set_script_key_callback([&keys](int n) { keys.push_back(n); });
            const int RCTRL = SC_RCTRL, RSHIFT = SC_RSHIFT, RGUI = SC_RGUI, LGUI = SC_LGUI;
            int n = 3;
            for (int mod : {RCTRL, RSHIFT, RGUI, LGUI}) {
                r.on_host_key(mod, true);
                r.on_host_key(LALT, true);
                r.on_host_key(digit(n), true);
                r.on_tick_end(1);
                r.on_host_key(digit(n), false);
                r.on_host_key(LALT, false);
                r.on_host_key(mod, false);
                r.on_tick_end(1);
                ++n;
            }
            check("HKL-SK-06", "Right-Ctrl+Alt+3, Right-Shift+Alt+4, Right-GUI+Alt+5 and Left-GUI+Alt+6 are not "
                               "script keys: each digit reaches the guest and nothing is raised",
                  keys.empty() && kb.count(digit(3), true) == 1 && kb.count(digit(4), true) == 1 &&
                      kb.count(digit(5), true) == 1 && kb.count(digit(6), true) == 1,
                  got(keys) + " " + got(kb));
        }
        // HKL-SK-05: attach() (a cold boot rebinding the sink) forgets a chord
        // held across it, so the next Alt+N raises again.
        {
            FakeKeyboard kb;
            TestRouter r;
            r.attach(kb);
            std::vector<int> keys;
            r.set_script_key_callback([&keys](int n) { keys.push_back(n); });
            r.on_host_key(LALT, true);
            r.on_host_key(digit(6), true);
            r.attach(kb);
            r.on_host_key(LALT, true);
            r.on_host_key(digit(6), true);
            check("HKL-SK-05", "after attach() (a cold boot) a chord held across it raises again",
                  keys == std::vector<int>{6, 6}, got(keys));
        }
        // HKL-SK-04: with no callback (no backend) the chord is still swallowed.
        {
            FakeKeyboard kb;
            TestRouter r;
            r.attach(kb);
            r.on_host_key(LALT, true);
            r.on_host_key(digit(1), true);
            r.on_tick_end(1);
            r.on_host_key(digit(1), false);
            check("HKL-SK-04", "Alt+1 with no script-key callback is still swallowed: what Alt+1 does "
                               "never depends on whether anything listens",
                  kb.count(digit(1), true) == 0 && kb.count(digit(1), false) == 0, got(kb));
        }
    }

    // --- HKL-QS: the quick-snapshot chords Alt+Shift+F5 / Alt+Shift+F9 (GH #321)
    // Oracle: the owner decision (Alt+Shift+F5 = Quick Save, Alt+Shift+F9 = Quick
    // Load; plain Alt+F5/F9 are NOT claimed) and the exact-modifier policy of the
    // script keys; bare F5/F9 stay the guest's EmuFnKeys strobe and Multiface NMI.
    {
        using jnext::QuickChord;
        using jnext::QuickChordTracker;
        using jnext::quick_snapshot_chord;
        using jnext::quick_snapshot_chord_held;
        constexpr int F5 = 62, F9 = 66, LALT = 226, RALT = 230, LSHIFT = 225, RSHIFT = 229;
        // quick_snapshot_chord(scancode, alt, ctrl, shift, gui)
        check("HKL-QS-01", "Alt+Shift+F5 is Quick Save",
              quick_snapshot_chord(F5, true, false, true, false) == QuickChord::Save);
        check("HKL-QS-02", "Alt+Shift+F9 is Quick Load",
              quick_snapshot_chord(F9, true, false, true, false) == QuickChord::Load);
        check("HKL-QS-03", "bare F5/F9, Alt+F5/F9 and Shift+F5/F9 are not claimed",
              quick_snapshot_chord(F5, false, false, false, false) == QuickChord::None &&
              quick_snapshot_chord(F9, false, false, false, false) == QuickChord::None &&
              quick_snapshot_chord(F5, true, false, false, false) == QuickChord::None &&
              quick_snapshot_chord(F9, true, false, false, false) == QuickChord::None &&
              quick_snapshot_chord(F9, false, false, true, false) == QuickChord::None);
        check("HKL-QS-04", "Ctrl+Alt+Shift+F9 and Alt+Shift+GUI+F9 are not Quick Load",
              quick_snapshot_chord(F9, true, true, true, false) == QuickChord::None &&
              quick_snapshot_chord(F9, true, false, true, true) == QuickChord::None);
        check("HKL-QS-05", "Alt+Shift+F6, Alt+Shift+F4 and Alt+Shift+1 are not quick-snapshot chords",
              quick_snapshot_chord(63, true, false, true, false) == QuickChord::None &&
              quick_snapshot_chord(61, true, false, true, false) == QuickChord::None &&
              quick_snapshot_chord(30, true, false, true, false) == QuickChord::None);
        check("HKL-QS-06", "the scancodes the predicate tests are SDL's F5 and F9",
              jnext::kQuickSaveScancode == static_cast<int>(SDL_SCANCODE_F5) &&
              jnext::kQuickLoadScancode == static_cast<int>(SDL_SCANCODE_F9));
        check("HKL-QS-07", "the held-key mask form: right Alt and right Shift work, Alt alone or "
                           "Shift alone do not",
              quick_snapshot_chord_held(F5, (1u << 6) | (1u << 5)) == QuickChord::Save &&
              quick_snapshot_chord_held(F9, (1u << 2) | (1u << 1)) == QuickChord::Load &&
              quick_snapshot_chord_held(F9, 1u << 2) == QuickChord::None &&
              quick_snapshot_chord_held(F9, 1u << 1) == QuickChord::None &&
              quick_snapshot_chord_held(F9, 0) == QuickChord::None);
        // The press/release bookkeeping (QuickChordTracker). Oracle: a held
        // modifier is exactly the keys currently down, and one key press is one
        // action (autorepeat must not repeat a snapshot).
        {
            QuickChordTracker t;
            t.on_key(LALT, true);
            t.on_key(LSHIFT, true);
            const QuickChord a = t.on_key(F5, true);
            t.on_key(F5, false);
            t.on_key(LSHIFT, false);
            t.on_key(LALT, false);
            const QuickChord bare = t.on_key(F9, true);
            check("HKL-QS-08", "after Alt and Shift are released a bare F9 is not Quick Load (a "
                               "release clears the modifier)",
                  a == QuickChord::Save && bare == QuickChord::None);
        }
        {
            QuickChordTracker t;
            t.on_key(LALT, true);
            t.on_key(LSHIFT, true);
            const QuickChord first = t.on_key(F5, true);
            const QuickChord rep1  = t.on_key(F5, true);
            const QuickChord rep2  = t.on_key(F5, true);
            t.on_key(F5, false);
            const QuickChord again = t.on_key(F5, true);
            check("HKL-QS-09", "a held Alt+Shift+F5 acts once and its autorepeats are swallowed; a "
                               "fresh press acts again",
                  first == QuickChord::Save && rep1 == QuickChord::Repeat &&
                      rep2 == QuickChord::Repeat && again == QuickChord::Save);
        }
        {
            QuickChordTracker t;
            t.on_key(LALT, true);
            t.on_key(RALT, true);
            t.on_key(LSHIFT, true);
            t.on_key(LALT, false);             // left Alt up, right Alt still down
            const QuickChord one = t.on_key(F9, true);
            t.on_key(F9, false);
            t.on_key(RALT, false);
            const QuickChord none = t.on_key(F9, true);
            check("HKL-QS-10", "left and right Alt count separately: releasing one keeps the chord, "
                               "releasing both ends it",
                  one == QuickChord::Load && none == QuickChord::None);
        }
        {
            QuickChordTracker t;
            t.on_key(LALT, true);
            t.on_key(RSHIFT, true);
            t.on_key(LSHIFT, true);
            t.on_key(RSHIFT, false);           // right Shift up, left still down
            const QuickChord held = t.on_key(F5, true);
            t.on_key(F5, false);
            t.on_key(LSHIFT, false);
            const QuickChord noshift = t.on_key(F5, true);   // Alt+F5: not claimed
            check("HKL-QS-11", "Shift counts per side, and Alt+F5 without Shift is not Quick Save",
                  held == QuickChord::Save && noshift == QuickChord::None);
        }
    }

    // --- HKL-AF4: Alt+F4 quits, and F1/F4 never reset with Alt held (GH #380) --
    // No VHDL oracle for the host layer: the oracle is the owner's decision
    // (2026-10-17): with Alt held neither F1 nor F4 is a reset, Alt+F4 quits
    // through the normal quit path whether or not the mouse is captured, and the
    // plain keys are untouched. VHDL only for what a PLAIN F1 / F4 do:
    // zxnext.vhd:6340 hotkey_hard_reset (F1), :6343 hotkey_soft_reset (F4).
    // Driven through the real SdlInput::poll() over real SDL events (like HKW-04
    // and sdl_pointer_release_test), so only the events subsystem is needed. A
    // failed SDL_Init fails every row; it never skips them.
    {
        using namespace pointer_capture;
        constexpr SDL_Scancode F1 = SDL_SCANCODE_F1, F4 = SDL_SCANCODE_F4;
        constexpr SDL_Scancode LALT = SDL_SCANCODE_LALT, RALT = SDL_SCANCODE_RALT,
                               LCTRL = SDL_SCANCODE_LCTRL, LSHIFT = SDL_SCANCODE_LSHIFT,
                               LGUI = SDL_SCANCODE_LGUI;
        const bool sdl_ok = SDL_Init(SDL_INIT_EVENTS);
        const std::string sdl_err =
            sdl_ok ? std::string() : std::string("SDL_Init(EVENTS) failed: ") + SDL_GetError();

        // 01 — the case where SDL_GetModState() would already read "no Alt":
        // the whole chord in one poll batch.
        bool ok01 = false; std::string d01 = sdl_err;
        if (sdl_ok) {
            AltF4Rig r;
            const bool more = r.batch({{LALT, true}, {F4, true}, {F4, false}, {LALT, false}});
            ok01 = r.pushed && r.quits == 1 && !more && r.emu.hard == 0 && r.emu.soft == 0 &&
                   r.router.fkeys == 0 && r.router.keys == 2;
            d01 = r.state(more);
        }
        check("HKL-AF4-01", "Alt+F4 quits through SDL_EVENT_QUIT: on_quit runs once and the loop's "
                            "next poll() returns false; no reset; F4 never reaches the Router",
              sdl_ok && ok01, d01);

        // 02 — right Alt, and Alt with each other modifier.
        bool ok02 = sdl_ok; std::string d02 = sdl_err;
        if (sdl_ok) {
            struct Set { const char* name; std::vector<SDL_Scancode> mods; };
            const Set sets[] = {{"RALT", {RALT}}, {"LCTRL+LALT", {LCTRL, LALT}},
                                {"LALT+LSHIFT", {LALT, LSHIFT}}, {"LALT+LGUI", {LALT, LGUI}}};
            d02.clear();
            for (const Set& st : sets) {
                std::vector<std::pair<SDL_Scancode, bool>> ev;
                for (SDL_Scancode m : st.mods) ev.emplace_back(m, true);
                ev.emplace_back(F4, true);
                ev.emplace_back(F4, false);
                for (SDL_Scancode m : st.mods) ev.emplace_back(m, false);
                AltF4Rig r;
                const bool more = r.batch(ev);
                const bool one = r.pushed && r.quits == 1 && !more && r.emu.hard == 0 &&
                                 r.emu.soft == 0 && r.router.fkeys == 0;
                ok02 = ok02 && one;
                d02 += std::string(st.name) + ":" + (one ? "ok" : r.state(more)) + " ";
            }
        }
        check("HKL-AF4-02", "F4 with right Alt, or with Alt plus Ctrl, Shift or GUI, also quits",
              ok02, d02);

        // 03 — Alt+F1: nothing. Left or right Alt, alone or with each other modifier,
        // the F1 twin of 02 ("whatever else is held"): a fresh rig per set.
        bool ok03 = sdl_ok; std::string d03 = sdl_err;
        if (sdl_ok) {
            struct Set { const char* name; std::vector<SDL_Scancode> mods; };
            const Set sets[] = {{"LALT", {LALT}}, {"RALT", {RALT}}, {"LCTRL+LALT", {LCTRL, LALT}},
                                {"LALT+LSHIFT", {LALT, LSHIFT}}, {"LALT+LGUI", {LALT, LGUI}}};
            d03.clear();
            for (const Set& st : sets) {
                std::vector<std::pair<SDL_Scancode, bool>> ev;
                for (SDL_Scancode m : st.mods) ev.emplace_back(m, true);
                ev.emplace_back(F1, true);
                ev.emplace_back(F1, false);
                for (SDL_Scancode m : st.mods) ev.emplace_back(m, false);
                AltF4Rig r;
                const bool more = r.batch(ev);
                const bool none = r.pushed && more && r.quits == 0 && r.emu.hard == 0 &&
                                  r.emu.soft == 0 && r.router.fkeys == 0 &&
                                  r.router.keys == 2 * static_cast<int>(st.mods.size());
                ok03 = ok03 && none;
                d03 += std::string(st.name) + ":" + (none ? "ok" : r.state(more)) + " ";
            }
        }
        check("HKL-AF4-03", "Alt+F1, with left or right Alt or with Alt plus Ctrl, Shift or GUI, "
                            "neither resets nor quits, and F1 never reaches the Router",
              ok03, d03);

        // 04 — the positive control for 01-03: plain F1 and F4 still reset. One key
        // at a time, so each is told apart from the other: counting both together
        // would pass with the two dispatches swapped.
        bool ok04 = false; std::string d04 = sdl_err;
        if (sdl_ok) {
            AltF4Rig r;
            const bool more_f1 = r.batch({{F1, true}, {F1, false}});
            const int hard_after_f1 = r.emu.hard, soft_after_f1 = r.emu.soft;
            const bool more = r.batch({{F4, true}, {F4, false}});
            ok04 = r.pushed && more_f1 && more && r.quits == 0 && hard_after_f1 == 1 &&
                   soft_after_f1 == 0 && r.emu.hard == 1 && r.emu.soft == 1 &&
                   r.router.fkeys == 0 && r.router.keys == 0;
            d04 = r.state(more) + " after_F1:hard=" + std::to_string(hard_after_f1) +
                  " soft=" + std::to_string(soft_after_f1);
        }
        check("HKL-AF4-04", "Without Alt, F1 hard-resets and F4 soft-resets, once each, and neither "
                            "quits",
              sdl_ok && ok04, d04);

        // 05 — only Alt held AT THE PRESS counts, and only Alt: Ctrl, Shift or GUI
        // alone leave F1 and F4 as they were (the SDL frontend never tested them).
        bool ok05 = false; std::string d05 = sdl_err;
        if (sdl_ok) {
            AltF4Rig r;
            const bool m1 = r.batch({{LALT, true}, {LALT, false}, {F4, true}, {F4, false}});
            const bool m2 = r.batch({{F4, true}, {LALT, true}, {F4, false}, {LALT, false}});
            const bool m3 = r.batch({{LCTRL, true}, {F4, true}, {F4, false}, {LCTRL, false}});
            const bool m4 = r.batch({{LSHIFT, true}, {F1, true}, {F1, false}, {LSHIFT, false}});
            const bool m5 = r.batch({{LGUI, true}, {F4, true}, {F4, false}, {LGUI, false}});
            ok05 = r.pushed && m1 && m2 && m3 && m4 && m5 && r.quits == 0 && r.emu.soft == 4 &&
                   r.emu.hard == 1 && r.router.fkeys == 0;
            d05 = r.state(m5) + " m1..m4=" + std::to_string((int)m1) + std::to_string((int)m2) +
                  std::to_string((int)m3) + std::to_string((int)m4);
        }
        check("HKL-AF4-05", "Only Alt held at the F4 press counts: Alt released before F4, or pressed "
                            "after it, gives the soft reset and no quit, and Ctrl, Shift or GUI alone "
                            "change nothing about F1 and F4",
              sdl_ok && ok05, d05);

        // 06 — mouse captured, under every release method.
        bool ok06 = sdl_ok; std::string d06 = sdl_err;
        if (sdl_ok) {
            d06.clear();
            for (ReleaseMethod m : {ReleaseMethod::CtrlAlt, ReleaseMethod::MiddleClick,
                                    ReleaseMethod::Esc}) {
                AltF4Rig r(m);
                r.captured = true;
                r.mods = SDL_KMOD_LALT;   // what SDL_GetModState() says while Alt is down
                const bool more = r.batch({{LALT, true}, {F4, true}, {F4, false}, {LALT, false}});
                const bool one = r.pushed && r.quits == 1 && !more && r.captured &&
                                 r.emu.soft == 0 && r.emu.hard == 0 && r.router.fkeys == 0;
                ok06 = ok06 && one;
                d06 += std::string(release_method_name(m)) + ":" + (one ? "ok" : r.state(more)) + " ";
            }
        }
        check("HKL-AF4-06", "With the mouse captured, Alt+F4 quits under every release method "
                            "(ctrl-alt, middle-click, esc) and does not release the capture",
              ok06, d06);

        if (sdl_ok) SDL_Quit();
    }

    // --- HKL-MAC: the host modifier is GUI (Command) on macOS (GH #403) -----
    // Oracle: the issue and its owner decision (2026-10-25): on macOS the host
    // shortcuts ride Command - SDL's GUI key; SDL never swaps Control and
    // Command - while the guest keeps Control (Symbol Shift) and Option (Alt);
    // the Alt forms stay exactly what they were on every other platform. The
    // macOS branch is a PARAMETER of the real code, so it runs here on any OS.
    {
        using namespace host_key_latch;
        using jnext::QuickChord;
        using jnext::QuickChordTracker;
        using jnext::quick_snapshot_chord_held;
        const int LALT = SC_LALT, LGUI = SC_LGUI, RGUI = SC_RGUI, LCTRL = SC_LCTRL,
                  LSHIFT = SC_LSHIFT;
        auto digit = [](int n) { return SC_DIGIT_1 + n - 1; };
        struct FakeBackend {
            std::vector<std::string> raised;
            void raise_host_event(int, const std::string& name) { raised.push_back(name); }
        };
        auto names = [](const std::vector<std::string>& v) {
            std::string s;
            for (const auto& x : v) s += x + " ";
            return s;
        };

        // HKL-MAC-01: GUI+1..GUI+8 (left GUI for odd, right GUI for even) raise
        // scriptN and neither digit event reaches the guest.
        {
            FakeKeyboard kb;
            TestRouter r;
            r.attach(kb);
            r.set_script_chord_gui(true);
            FakeBackend be;
            wire_script_keys(r, be);
            bool clean = true;
            for (int n = 1; n <= 8; ++n) {
                const int gui = n % 2 ? LGUI : RGUI;
                r.on_host_key(gui, true);
                r.on_host_key(digit(n), true);
                r.on_host_key(digit(n), false);
                r.on_host_key(gui, false);
                r.on_tick_end(1);
                if (kb.count(digit(n), true) || kb.count(digit(n), false)) clean = false;
            }
            check("HKL-MAC-01", "with the host modifier GUI, Command+1..Command+8 each raise `scriptN` "
                                "once and the digit's press and release never reach the guest",
                  clean && names(be.raised) == "script1 script2 script3 script4 script5 script6 script7 script8 ",
                  names(be.raised) + got(kb));
        }
        // HKL-MAC-02: in GUI mode Alt+1 is the GUEST's (Option is not a host
        // key on macOS), and GUI with Alt, Ctrl or Shift is a different chord,
        // as is GUI+9: each reaches the guest and raises nothing.
        {
            FakeKeyboard kb;
            TestRouter r;
            r.attach(kb);
            r.set_script_chord_gui(true);
            FakeBackend be;
            wire_script_keys(r, be);
            auto tap = [&](std::vector<int> mods, int key) {
                for (int m : mods) r.on_host_key(m, true);
                r.on_host_key(key, true);
                r.on_tick_end(1);
                r.on_host_key(key, false);
                for (int m : mods) r.on_host_key(m, false);
                r.on_tick_end(1);
            };
            tap({LALT}, digit(1));
            tap({LGUI, LALT}, digit(2));
            tap({LGUI, LCTRL}, digit(3));
            tap({LGUI, LSHIFT}, digit(4));
            tap({LGUI}, SC_DIGIT_8 + 1);   // GUI+9
            check("HKL-MAC-02", "in GUI mode Alt+1, GUI+Alt+2, GUI+Ctrl+3, GUI+Shift+4 and GUI+9 are not "
                                "script keys: each digit reaches the guest, pressed and released",
                  be.raised.empty() && kb.count(digit(1), true) == 1 && kb.count(digit(1), false) == 1 &&
                      kb.count(digit(2), true) == 1 && kb.count(digit(3), true) == 1 &&
                      kb.count(digit(4), true) == 1 && kb.count(digit(4), false) == 1 &&
                      kb.count(SC_DIGIT_8 + 1, true) == 1 && kb.count(SC_DIGIT_8 + 1, false) == 1,
                  names(be.raised) + got(kb));
        }
        // HKL-MAC-03: the default Router keeps the Alt chord: GUI+1 is not it
        // (an unchanged platform, and a Mac build's existing Alt rows, mean
        // what they always did).
        {
            FakeKeyboard kb;
            TestRouter r;
            r.attach(kb);
            FakeBackend be;
            wire_script_keys(r, be);
            r.on_host_key(LGUI, true);
            r.on_host_key(digit(1), true);
            r.on_tick_end(1);
            r.on_host_key(digit(1), false);
            r.on_host_key(LGUI, false);
            r.on_tick_end(1);
            check("HKL-MAC-03", "by default the script chord is Alt: GUI+1 raises nothing and reaches "
                                "the guest",
                  be.raised.empty() && kb.count(digit(1), true) == 1, names(be.raised) + got(kb));
        }
        // HKL-MAC-04: the quick-snapshot chord with GUI as the host modifier
        // (bit 3 = LGui, bit 7 = RGui; bit 2 = LAlt; bit 1 = LShift; bit 0 = LCtrl).
        {
            constexpr int F5 = 62, F9 = 66;
            const unsigned gui = 1u << 3, rgui = 1u << 7, alt = 1u << 2, shift = 1u << 1, ctrl = 1u;
            check("HKL-MAC-04", "GUI+Shift+F5 / F9 are Quick Save / Load in GUI mode (left or right GUI); "
                                "Alt+Shift+F5, GUI+Alt+Shift+F5, Ctrl+GUI+Shift+F9 and GUI+F5 are not; "
                                "the default mode is unchanged (Alt+Shift+F5 saves, GUI+Shift+F5 does not)",
                  quick_snapshot_chord_held(F5, gui | shift, true) == QuickChord::Save &&
                  quick_snapshot_chord_held(F9, rgui | shift, true) == QuickChord::Load &&
                  quick_snapshot_chord_held(F5, alt | shift, true) == QuickChord::None &&
                  quick_snapshot_chord_held(F5, gui | alt | shift, true) == QuickChord::None &&
                  quick_snapshot_chord_held(F9, ctrl | gui | shift, true) == QuickChord::None &&
                  quick_snapshot_chord_held(F5, gui, true) == QuickChord::None &&
                  quick_snapshot_chord_held(F5, alt | shift) == QuickChord::Save &&
                  quick_snapshot_chord_held(F5, gui | shift) == QuickChord::None);
        }
        // HKL-MAC-05: the tracker, host modifier GUI: one press acts once,
        // autorepeat is swallowed, Alt+Shift+F5 is nothing.
        {
            QuickChordTracker t;
            t.set_host_is_gui(true);
            t.on_key(SC_LGUI, true);
            t.on_key(SC_LSHIFT, true);
            const QuickChord first = t.on_key(62, true);
            const QuickChord rep   = t.on_key(62, true);
            t.on_key(62, false);
            t.on_key(SC_LGUI, false);
            t.on_key(SC_LALT, true);
            const QuickChord alt_only = t.on_key(62, true);
            check("HKL-MAC-05", "QuickChordTracker in GUI mode: GUI+Shift+F5 acts once and repeats are "
                                "swallowed; Alt+Shift+F5 is not a chord there",
                  first == QuickChord::Save && rep == QuickChord::Repeat &&
                      alt_only == QuickChord::None && t.host_is_gui());
        }
        // HKL-MAC-06: sdl_reset_keys through the real poll(), host modifier GUI:
        // GUI+F4 quits and resets nothing, GUI+F1 resets nothing, and Option+F4 /
        // Option+F1 do nothing (Option is not a host modifier on macOS; the Qt
        // window does the same, HS403-32).
        {
            const bool sdl_ok = SDL_Init(SDL_INIT_EVENTS);
            const std::string sdl_err =
                sdl_ok ? std::string() : std::string("SDL_Init(EVENTS) failed: ") + SDL_GetError();
            bool ok = sdl_ok;
            std::string d = sdl_err;
            if (sdl_ok) {
                AltF4Rig q;
                q.chords.set_host_is_gui(true);
                const bool more_q = q.batch({{SDL_SCANCODE_LGUI, true}, {SDL_SCANCODE_F4, true},
                                             {SDL_SCANCODE_F4, false}, {SDL_SCANCODE_LGUI, false}});
                const bool q_ok = q.pushed && q.quits == 1 && !more_q && q.emu.soft == 0 &&
                                  q.emu.hard == 0 && q.router.fkeys == 0;
                AltF4Rig f1;
                f1.chords.set_host_is_gui(true);
                f1.batch({{SDL_SCANCODE_RGUI, true}, {SDL_SCANCODE_F1, true},
                          {SDL_SCANCODE_F1, false}, {SDL_SCANCODE_RGUI, false}});
                const bool f1_ok = f1.quits == 0 && f1.emu.hard == 0 && f1.emu.soft == 0;
                // Option is no host modifier: Option+F4 and Option+F1 do nothing at all
                // (no quit, no reset; the Qt window agrees), and Command wins over Option.
                AltF4Rig a;
                a.chords.set_host_is_gui(true);
                a.batch({{SDL_SCANCODE_LALT, true}, {SDL_SCANCODE_F4, true},
                         {SDL_SCANCODE_F4, false}, {SDL_SCANCODE_F1, true},
                         {SDL_SCANCODE_F1, false}, {SDL_SCANCODE_LALT, false}});
                const bool a_ok = a.quits == 0 && a.emu.soft == 0 && a.emu.hard == 0;
                AltF4Rig both;
                both.chords.set_host_is_gui(true);
                both.batch({{SDL_SCANCODE_LALT, true}, {SDL_SCANCODE_LGUI, true}, {SDL_SCANCODE_F4, true},
                            {SDL_SCANCODE_F4, false}, {SDL_SCANCODE_LGUI, false}, {SDL_SCANCODE_LALT, false}});
                const bool both_ok = both.quits == 1 && both.emu.soft == 0;
                ok = q_ok && f1_ok && a_ok && both_ok;
                d = "quit:" + q.state(more_q) + " f1:" + f1.state(false) + " alt:" + a.state(false);
            }
            check("HKL-MAC-06", "GUI mode: GUI+F4 quits (no reset), GUI+F1 resets nothing, Option+F4 and "
                                "Option+F1 do nothing, and GUI beats Option",
                  ok, d);
            if (sdl_ok) SDL_Quit();
        }
    }

    // --- WINV: SdlInput reports a window whose contents went stale (GH #428) --
    // Oracle: the GH #428 plan, section 2.4. The SDL loop no longer presents an
    // unchanged frame, so every window event that invalidates what is on screen
    // (exposed, resized, pixel size / display scale changed, fullscreen entered
    // or left, restored, shown) must reach SdlApp, which then forces a present;
    // input and focus events must not.
    {
        const bool sdl_ok = SDL_Init(SDL_INIT_EVENTS);
        auto count_for = [&](std::vector<SDL_EventType> types) {
            SDL_FlushEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST);
            SdlInput in;
            int n = 0;
            in.on_window_invalidated = [&n]() { ++n; };
            bool pushed = true;
            for (SDL_EventType t : types) {
                SDL_Event ev{};
                ev.type = t;
                pushed = SDL_PushEvent(&ev) && pushed;
            }
            in.poll();
            in.poll();
            return pushed ? n : -1;
        };
        const int stale = sdl_ok ? count_for({SDL_EVENT_WINDOW_EXPOSED, SDL_EVENT_WINDOW_RESIZED,
                                              SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED,
                                              SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED,
                                              SDL_EVENT_WINDOW_ENTER_FULLSCREEN,
                                              SDL_EVENT_WINDOW_LEAVE_FULLSCREEN,
                                              SDL_EVENT_WINDOW_RESTORED, SDL_EVENT_WINDOW_SHOWN})
                                : -2;
        const int quiet = sdl_ok ? count_for({SDL_EVENT_MOUSE_MOTION, SDL_EVENT_WINDOW_FOCUS_LOST,
                                              SDL_EVENT_KEY_DOWN, SDL_EVENT_WINDOW_MOUSE_ENTER})
                                 : -2;
        check("WINV-01", "each of the eight window events that invalidate the picture raises "
                         "on_window_invalidated once", stale == 8, "n=" + std::to_string(stale));
        check("WINV-02", "mouse motion, focus loss, a key and a mouse-enter raise nothing",
              quiet == 0, "n=" + std::to_string(quiet));
        if (sdl_ok) SDL_Quit();
    }

    run_tape_play_chord_rows();

    std::printf("\n====================================================\n");
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n",
                g_pass + g_fail, g_pass, g_fail, 0);
    return g_fail > 0 ? 1 : 0;
}
