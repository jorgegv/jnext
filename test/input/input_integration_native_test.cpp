// input_integration_test row GPA-03 (GH #311), which needs a joystick SDL does not map.
//
// The row drives GamepadHost's RAW path: a virtual stick of type UNKNOWN that SDL does
// not treat as a gamepad. The Emscripten SDL3 port ships a default gamepad mapping
// (SDL_gamepad_db.h `default,*,...` under SDL_JOYSTICK_EMSCRIPTEN), so SDL_IsGamepad() is
// true for every joystick there and the raw path cannot occur. The row moved, ID, fixture
// and assertion unchanged, into a suite that is `# os: native` in test/unit-tests.conf.
// The fixture it needs (attach three pads, enumerate, assign C to Joy 1) is the one
// test_gh311_gamepad_host() builds before GPA-03, helpers shared through gpa_fixture.h.
//
// GMAP-01..16 (GH #626): the user's controller mappings file (GamepadHost::load_mappings /
// reload_mappings). They need virtual raw sticks too, and file I/O, so they live here.
// Oracles: SDL's own API and rules (SDL_gamepad.c: priorities :94-96, :2165-2180; platform
// match :2363-2372; mapping change tracking :587-694) and the dispatcher's button table
// (SOUTH -> Fire1 0x010, EAST -> Fire2 0x020; joystick_dispatcher.cpp, raw button 0 -> Fire1).
//
// No VHDL oracle (host-side input; the FPGA only sees i_JOY_LEFT/RIGHT,
// zxnext.vhd:3441-3442).
//
// Run: ./build/test/input_integration_native_test

#include "input/joystick.h"
#include "input/joystick_dispatcher.h"
#include "input/gamepad_host.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include <SDL3/SDL.h>
#include <spdlog/sinks/ostream_sink.h>
#include "core/log.h"

#include "../row_id.h"
#include "gpa_fixture.h"

namespace {

int g_pass = 0, g_fail = 0, g_skip = 0;

void check(const char* id, const char* desc, bool cond, const std::string& detail = {}) {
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

void skip(const char* id, const char* reason) {
    report_row_id(id);
    ++g_skip;
    std::printf("  SKIP %s: %s\n", id, reason);
}

std::string detail(const char* f, int a, int b = 0) {
    char buf[160];
    std::snprintf(buf, sizeof(buf), f, a, b);
    return std::string(buf);
}

}  // namespace

static void test_gh311_gpa03() {
    if (!SDL_Init(SDL_INIT_JOYSTICK | SDL_INIT_GAMEPAD)) {
        skip("GPA-03", "SDL joystick subsystem unavailable on this host");
        return;
    }
    const SDL_JoystickID a1 = gpa_attach("jnext pad A", 0x1234, 0x0001, false);
    const SDL_JoystickID a2 = gpa_attach("jnext pad A", 0x1234, 0x0001, false);
    const SDL_JoystickID c  = gpa_attach("jnext stick C", 0x5678, 0x0002, true);
    if (!a1 || !a2 || !c) {
        skip("GPA-03", "SDL_AttachVirtualJoystick unavailable");
        SDL_Quit();
        return;
    }
    GamepadHost::set_virtual_only(true);

    const std::string H  = gpa_guid(c);

    Joystick joy; joy.reset();
    GamepadHost host(joy);
    host.enumerate_existing_devices();
    auto slot = [&](SDL_JoystickID i) { return host.dispatcher().slot_for_instance(i); };

    host.set_device(0, JoyDeviceRef{ H, "jnext stick C" });
    {
        SDL_Event b{};
        b.type = SDL_EVENT_JOYSTICK_BUTTON_DOWN;
        b.jbutton.which = c; b.jbutton.button = 0; b.jbutton.down = true;
        host.handle_event(b);
        check("GPA-03", "assigning C to Joy 1 binds it live; A2 keeps Joy 2 (sticky); C's button reaches Joy 1",
              slot(c) == 0 && slot(a2) == 1 && slot(a1) == -1 &&
              (host.dispatcher().bits12(0) & 0x010) != 0,
              detail("c/a2/a1=%d", slot(c) * 100 + slot(a2) * 10 + slot(a1)));
        b.type = SDL_EVENT_JOYSTICK_BUTTON_UP; b.jbutton.down = false;
        host.handle_event(b);
    }

    SDL_DetachVirtualJoystick(a1);
    SDL_DetachVirtualJoystick(a2);
    SDL_DetachVirtualJoystick(c);
    SDL_Quit();
}

// GPD-05 (GH #626): the raw path's debug trace. A raw virtual stick on Joy 1; the events are
// SDL_EVENT_JOYSTICK_* as in GPA-03. Oracle: the dispatcher's raw map (axis 1 = Y,
// button 3 = START), read back from the traced vector.
static void test_gh626_gpd05() {
    if (!SDL_Init(SDL_INIT_JOYSTICK | SDL_INIT_GAMEPAD)) {
        skip("GPD-05", "SDL joystick subsystem unavailable on this host");
        skip("GPD-10", "SDL joystick subsystem unavailable on this host");
        return;
    }
    const SDL_JoystickID c = gpa_attach("jnext stick C", 0x5678, 0x0002, true);
    if (!c) {
        skip("GPD-05", "SDL_AttachVirtualJoystick unavailable");
        skip("GPD-10", "SDL_AttachVirtualJoystick unavailable");
        SDL_Quit();
        return;
    }
    GamepadHost::set_virtual_only(true);
    auto& lg = Log::input();
    const auto saved_level = lg->level();
    lg->set_level(spdlog::level::debug);
    std::ostringstream cap;
    auto sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(cap);
    sink->set_pattern("%v");
    lg->sinks().push_back(sink);

    Joystick joy; joy.reset();
    GamepadHost host(joy);
    host.enumerate_existing_devices();
    SDL_Event e{};
    e.type = SDL_EVENT_JOYSTICK_AXIS_MOTION;
    e.jaxis.which = c; e.jaxis.axis = 1; e.jaxis.value = 32767;
    host.handle_event(e);
    SDL_Event b{};
    b.type = SDL_EVENT_JOYSTICK_BUTTON_DOWN;
    b.jbutton.which = c; b.jbutton.button = 3; b.jbutton.down = true;
    host.handle_event(b);
    SDL_Event bu = b;
    bu.type = SDL_EVENT_JOYSTICK_BUTTON_UP; bu.jbutton.down = false;
    host.handle_event(bu);
    const std::string t = cap.str();
    check("GPD-05", "debug: a raw stick's axis and button events are traced with their raw numbers and the vector; the connect line is the raw form",
          t.find("(raw joystick, no SDL gamepad mapping: 2 axes,") != std::string::npos &&
          t.find("Joy 1 <- raw axis 1 32767 -> bits 0x004") != std::string::npos &&
          t.find("Joy 1 <- raw button 3 down -> bits 0x084") != std::string::npos &&
          t.find("Joy 1 <- raw button 3 up -> bits 0x004") != std::string::npos,
          "log=" + t);

    // GPD-10: hats (the M30's d-pad may arrive as one). The dispatcher does not check
    // nhats, so a synthetic hat event on the 0-hat stick is fine, as button 3 is.
    {
        auto hat = [&](int v) {
            SDL_Event h{};
            h.type = SDL_EVENT_JOYSTICK_HAT_MOTION;
            h.jhat.which = c; h.jhat.hat = 0; h.jhat.value = static_cast<Uint8>(v);
            host.handle_event(h);
        };
        SDL_Event r{};
        r.type = SDL_EVENT_JOYSTICK_AXIS_MOTION;
        r.jaxis.which = c; r.jaxis.axis = 1; r.jaxis.value = 0;
        host.handle_event(r);                    // release D (START was already released above)
        SDL_Event bu2 = b;
        bu2.type = SDL_EVENT_JOYSTICK_BUTTON_UP; bu2.jbutton.down = false;
        host.handle_event(bu2);                  // already up; keeps the vector at 0x000
        cap.str("");
        hat(SDL_HAT_LEFT);
        hat(0);
        const std::string u = cap.str();
        check("GPD-10", "debug: a raw hat is traced with its hat index and bitmask value, then centred",
              u.find("Joy 1 <- raw hat 0 0x08 -> bits 0x002") != std::string::npos &&
              u.find("Joy 1 <- raw hat 0 0x00 -> bits 0x000") != std::string::npos,
              "log=" + u);
    }

    lg->sinks().pop_back();
    lg->set_level(saved_level);
    SDL_DetachVirtualJoystick(c);
    GamepadHost::set_virtual_only(false);
    SDL_Quit();
}

// ---- GMAP (GH #626) -------------------------------------------------------------------

namespace {

std::string u8(const std::filesystem::path& p) {
    const auto s = p.u8string();
    return std::string(s.begin(), s.end());
}

void write_file(const std::filesystem::path& p, const std::string& text) {
    std::ofstream o(p, std::ios::binary);
    o.write(text.data(), static_cast<std::streamsize>(text.size()));
}

int count_of(const std::string& hay, const std::string& needle) {
    int n = 0;
    for (size_t at = hay.find(needle); at != std::string::npos; at = hay.find(needle, at + 1)) ++n;
    return n;
}

// SDL's database entry for a device, "" when none.
std::string db_mapping(SDL_JoystickID iid) {
    char* m = SDL_GetGamepadMappingForGUID(SDL_GetJoystickGUIDForID(iid));
    std::string r = m ? m : "";
    SDL_free(m);
    return r;
}

void drain(GamepadHost& host) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) host.handle_event(e);
}

// Press and release button `n` of a virtual device through SDL (real events), return the
// connector's vector while it was down.
unsigned press(GamepadHost& host, SDL_JoystickID iid, int slot, int n) {
    SDL_Joystick* js = SDL_GetJoystickFromID(iid);
    if (!js) return 0xFFFF;
    SDL_SetJoystickVirtualButton(js, n, true);
    drain(host);
    const unsigned v = host.dispatcher().bits12(slot);
    SDL_SetJoystickVirtualButton(js, n, false);
    drain(host);
    return v;
}

// An info-level capture of Log::input() for the life of the object.
struct LogCapture {
    std::ostringstream cap;
    std::shared_ptr<spdlog::sinks::ostream_sink_mt> sink;
    spdlog::level::level_enum saved;
    LogCapture() : saved(Log::input()->level()) {
        Log::input()->set_level(spdlog::level::info);
        sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(cap);
        sink->set_pattern("%v");
        Log::input()->sinks().push_back(sink);
    }
    ~LogCapture() {
        Log::input()->sinks().pop_back();
        Log::input()->set_level(saved);
    }
    std::string str() const { return cap.str(); }
    void clear() { cap.str(""); }
};

}  // namespace

static void skip_gmap(const char* why) {
    for (const char* id : { "GMAP-01", "GMAP-02", "GMAP-03", "GMAP-04", "GMAP-05", "GMAP-06",
                            "GMAP-07", "GMAP-08", "GMAP-09", "GMAP-10", "GMAP-11", "GMAP-12",
                            "GMAP-13", "GMAP-14", "GMAP-15", "GMAP-16" })
        skip(id, why);
}

// One scenario with pad A (gamepad) only: GMAP-01, 03, 02.
static void test_gh626_gmap_pad_a(const std::filesystem::path& dir) {
    if (!SDL_Init(SDL_INIT_JOYSTICK | SDL_INIT_GAMEPAD)) {
        skip("GMAP-01", "SDL joystick subsystem unavailable on this host");
        skip("GMAP-02", "SDL joystick subsystem unavailable on this host");
        skip("GMAP-03", "SDL joystick subsystem unavailable on this host");
        return;
    }
    const SDL_JoystickID a = gpa_attach("jnext pad A", 0x1234, 0x0001, false);
    if (!a) {
        skip("GMAP-01", "SDL_AttachVirtualJoystick unavailable");
        skip("GMAP-02", "SDL_AttachVirtualJoystick unavailable");
        skip("GMAP-03", "SDL_AttachVirtualJoystick unavailable");
        SDL_Quit();
        return;
    }
    GamepadHost::set_virtual_only(true);
    LogCapture log;
    const std::string gA = gpa_guid(a);
    const std::string F  = u8(dir / "remap.txt");
    const std::string remapped = gA + ",jnext remapped pad,a:b1,b:b0,";
    write_file(dir / "remap.txt", remapped + "\n");
    Joystick joy; joy.reset();

    {
        // GMAP-01: control, SDL's own mapping.
        GamepadHost host(joy);
        host.enumerate_existing_devices();
        drain(host);
        const unsigned v = press(host, a, 0, 0);
        check("GMAP-01", "control: with no mappings file, pad A's button 0 is SOUTH and reaches Fire 1 (0x010)",
              v == 0x010, detail("bits=0x%03x", static_cast<int>(v)));

        // GMAP-03: run time, a pad that is already open as a gamepad.
        log.clear();
        host.reload_mappings(F);
        drain(host);
        std::string t = log.str();
        const unsigned v2 = press(host, a, 0, 0);
        const bool one_line = count_of(t, "Joystick 1 connected:") == 1;
        const bool user_map = t.find("SDL mapping: " + remapped) != std::string::npos;
        log.clear();
        host.reload_mappings("");
        drain(host);
        const std::string t2 = log.str();
        const unsigned v3 = press(host, a, 0, 0);
        check("GMAP-03", "run time: reload_mappings(F) re-opens the pad with the user's mapping (b0 = EAST = 0x020), reload_mappings(\"\") restores SDL's own (0x010)",
              one_line && user_map && v2 == 0x020 &&
              t2.find("Gamepad mappings: none; using SDL's own mappings") != std::string::npos &&
              count_of(t2, "Joystick 1 connected:") == 1 &&
              t2.find("SDL mapping: " + gA + ",jnext remapped pad") == std::string::npos &&
              v3 == 0x010,
              detail("v2=0x%03x v3=0x%03x", static_cast<int>(v2), static_cast<int>(v3)) + " log1=" + t + " log2=" + t2);
    }
    {
        // GMAP-02: startup order: the file is loaded BEFORE the first enumerate.
        log.clear();
        const GamepadHost::MappingsLoad r = GamepadHost::load_mappings(F);
        GamepadHost host(joy);
        host.enumerate_existing_devices();
        drain(host);
        const std::string t = log.str();
        const unsigned v = press(host, a, 0, 0);
        check("GMAP-02", "startup: load_mappings(F) before the first enumerate: 1 applied, summary logged, the connect line shows the user's mapping, b0 = EAST = 0x020",
              r.read && r.applied == 1 && r.other_platform == 0 && r.rejected == 0 &&
              t.find("Gamepad mappings '" + F + "': 1 applied, 0 for other platforms skipped, 0 rejected") != std::string::npos &&
              t.find("SDL mapping: " + remapped) != std::string::npos && v == 0x020,
              detail("bits=0x%03x", static_cast<int>(v)) + " log=" + t);
    }
    SDL_DetachVirtualJoystick(a);
    GamepadHost::set_virtual_only(false);
    SDL_Quit();
}

// One scenario with raw stick C: GMAP-04, 05.
static void test_gh626_gmap_stick_c(const std::filesystem::path& dir) {
    if (!SDL_Init(SDL_INIT_JOYSTICK | SDL_INIT_GAMEPAD)) {
        skip("GMAP-04", "SDL joystick subsystem unavailable on this host");
        skip("GMAP-05", "SDL joystick subsystem unavailable on this host");
        return;
    }
    const SDL_JoystickID c = gpa_attach("jnext stick C", 0x5678, 0x0002, true);
    if (!c) {
        skip("GMAP-04", "SDL_AttachVirtualJoystick unavailable");
        skip("GMAP-05", "SDL_AttachVirtualJoystick unavailable");
        SDL_Quit();
        return;
    }
    GamepadHost::set_virtual_only(true);
    LogCapture log;
    const std::string gC = gpa_guid(c);
    const std::string G  = u8(dir / "stick.txt");
    const std::string mapped = gC + ",jnext mapped stick,a:b1,b:b0,leftx:a0,lefty:a1,";
    write_file(dir / "stick.txt", mapped + "\n");
    Joystick joy; joy.reset();
    GamepadHost host(joy);
    host.enumerate_existing_devices();
    drain(host);
    const bool raw_first = log.str().find("(raw joystick, no SDL gamepad mapping") != std::string::npos;

    // GMAP-04: a device that moves from the raw path to the gamepad path.
    log.clear();
    host.reload_mappings(G);
    drain(host);
    const std::string t = log.str();
    const int slot_c = host.dispatcher().slot_for_instance(c);
    const unsigned v = press(host, c, 0, 0);
    check("GMAP-04", "run time: a raw stick whose id the file maps is re-opened as a gamepad on Joy 1 (b0 = EAST = 0x020, not raw 0x010)",
          raw_first && count_of(t, "Joystick 1 connected:") == 1 &&
          t.find("(gamepad, SDL mapping: " + mapped) != std::string::npos &&
          slot_c == 0 && v == 0x020,
          detail("slot=%d bits=0x%03x", slot_c, static_cast<int>(v)) + " log=" + t);

    // GMAP-05: clearing the mapping makes SDL send GAMEPAD_REMOVED for a pad that is still plugged in.
    log.clear();
    host.reload_mappings("");
    drain(host);
    const std::string t2 = log.str();
    const int slot_c2 = host.dispatcher().slot_for_instance(c);
    const unsigned v2 = press(host, c, 0, 0);
    check("GMAP-05", "R1: SDL_EVENT_GAMEPAD_REMOVED from a mapping reload does not unplug the pad: it stays on Joy 1 as a raw stick (0x010)",
          slot_c2 == 0 && t2.find("(raw joystick, no SDL gamepad mapping") != std::string::npos &&
          t2.find("disconnected") == std::string::npos && v2 == 0x010,
          detail("slot=%d bits=0x%03x", slot_c2, static_cast<int>(v2)) + " log=" + t2);

    SDL_DetachVirtualJoystick(c);
    GamepadHost::set_virtual_only(false);
    SDL_Quit();
}

// The file-text rows: GMAP-06..11, on pad A, no host needed (the database is SDL's).
static void test_gh626_gmap_files(const std::filesystem::path& dir) {
    if (!SDL_Init(SDL_INIT_JOYSTICK | SDL_INIT_GAMEPAD)) {
        for (const char* id : { "GMAP-06", "GMAP-07", "GMAP-08", "GMAP-09", "GMAP-10", "GMAP-11",
                                "GMAP-12", "GMAP-13" })
            skip(id, "SDL joystick subsystem unavailable on this host");
        return;
    }
    const SDL_JoystickID a = gpa_attach("jnext pad A", 0x1234, 0x0001, false);
    if (!a) {
        for (const char* id : { "GMAP-06", "GMAP-07", "GMAP-08", "GMAP-09", "GMAP-10", "GMAP-11",
                                "GMAP-12", "GMAP-13" })
            skip(id, "SDL_AttachVirtualJoystick unavailable");
        SDL_Quit();
        return;
    }
    GamepadHost::set_virtual_only(true);
    LogCapture log;
    const std::string gA = gpa_guid(a);
    const std::string plat = SDL_GetPlatform();
    auto put = [&](const char* name, const std::string& text) {
        write_file(dir / name, text);
        return u8(dir / name);
    };
    // SDL_IsGamepad creates the auto mapping lazily; make sure the entry exists.
    (void)SDL_IsGamepad(a);

    // GMAP-06: the platform filter.
    {
        const std::string f = put("plat.txt",
            gA + ",plat one,a:b1,b:b0,platform:" + plat + ",\n" +
            gA + ",plat two,a:b3,b:b2,platform:Android,\n");
        const auto r = GamepadHost::load_mappings(f);
        const std::string m = db_mapping(a);
        check("GMAP-06", "platform filter: a line for this platform is applied, one for another is skipped and not applied",
              r.read && r.applied == 1 && r.other_platform == 1 && m.find("a:b1,b:b0") != std::string::npos,
              detail("applied=%d other=%d", r.applied, r.other_platform) + " map=" + m);
    }
    // GMAP-07: the macOS alias.
    {
        SDL_ReloadGamepadMappings();
        (void)SDL_IsGamepad(a);
        const std::string f = put("macalias.txt", gA + ",mac alias,a:b2,b:b3,platform:Mac OS X,\n");
        const auto r = GamepadHost::load_mappings(f);
        const std::string m = db_mapping(a);
        const bool mac = plat == "macOS";
        check("GMAP-07", "platform 'Mac OS X' is this platform on macOS only",
              r.read && (mac ? (r.applied == 1 && r.other_platform == 0 && m.find("a:b2") != std::string::npos)
                             : (r.applied == 0 && r.other_platform == 1 && m.find("a:b2") == std::string::npos)),
              detail("applied=%d other=%d", r.applied, r.other_platform) + " map=" + m);
    }
    // GMAP-08: text forms: BOM, CRLF, trailing blanks, comment, empty and blank lines.
    {
        SDL_ReloadGamepadMappings();
        (void)SDL_IsGamepad(a);
        const std::string head = gA + ",jnext ma\xC3\xB1" "ana pad,a:b1,b:b0,";
        const std::string f = put("forms.txt",
            "\xEF\xBB\xBF" + head + "  \r\n# comment\r\n\r\n   \n");
        const auto r = GamepadHost::load_mappings(f);
        const std::string m = db_mapping(a);
        check("GMAP-08", "text forms: a BOM, CRLF, trailing blanks, a comment and blank lines are accepted; the stored line is clean",
              r.read && r.applied == 1 && r.rejected == 0 && r.other_platform == 0 &&
              m.compare(0, head.size(), head) == 0 && m.find('\r') == std::string::npos,
              detail("applied=%d rejected=%d", r.applied, r.rejected) + " map=" + m);
    }
    // GMAP-09: rejections.
    {
        SDL_ReloadGamepadMappings();
        (void)SDL_IsGamepad(a);
        log.clear();
        const std::string f = put("bad.txt",
            gA.substr(0, 31) + ",x,a:b0,\n" +
            gA + "#2,x,a:b0,\n" +
            "not a mapping\n" +
            gA + "\n" + gA + "\n" + gA + "\n" + gA + "\n" +
            gA + ",jnext good pad,a:b1,b:b0,\n");
        const auto r = GamepadHost::load_mappings(f);
        const std::string t = log.str();
        const std::string m = db_mapping(a);
        // The reason of the no-name line 4 is SDL's own non-empty text.
        const size_t l4 = t.find("line 4: ");
        const bool reason4 = l4 != std::string::npos &&
                             t.find('\n', l4) > l4 + 8;
        check("GMAP-09", "rejections: 7 bad lines counted, exactly 5 warned (lines 1-5, the first with the 32-hex-digit reason), the good line applied",
              r.read && r.applied == 1 && r.rejected == 7 &&
              count_of(t, "' line ") == 5 && t.find("line 5: ") != std::string::npos &&
              t.find("line 6: ") == std::string::npos &&
              t.find("line 1: the first field must be the controller's 32-hex-digit id") != std::string::npos &&
              reason4 && t.find("7 rejected") != std::string::npos &&
              m.find("jnext good pad") != std::string::npos,
              detail("applied=%d rejected=%d", r.applied, r.rejected) + " log=" + t);
    }
    // GMAP-10: files that cannot be read.
    {
        SDL_ReloadGamepadMappings();
        (void)SDL_IsGamepad(a);
        const std::string before = db_mapping(a);
        struct Case { std::string path; const char* reason; };
        std::vector<Case> cases;
        cases.push_back({ u8(dir / "no such {} file.txt"), "no such file" });
        cases.push_back({ u8(dir), "not a regular file" });
        {
            const auto big = dir / "big.txt";
            write_file(big, "");
            std::error_code ec;
            std::filesystem::resize_file(big, GamepadHost::kMappingsFileMax + 1, ec);
            cases.push_back({ u8(big), "larger than 16 MiB" });
            const auto edge = dir / "edge.txt";
            write_file(edge, "");
            std::filesystem::resize_file(edge, GamepadHost::kMappingsFileMax, ec);
            cases.push_back({ u8(edge), "contains NUL" });
        }
        cases.push_back({ put("utf16.txt", std::string("\xFF\xFE" "#\0 \0", 6)), "contains NUL" });
        bool all = true;
        std::string why;
        for (const Case& k : cases) {
            log.clear();
            const auto r = GamepadHost::load_mappings(k.path);
            const std::string t = log.str();
            const bool ok = !r.read && r.applied == 0 &&
                            count_of(t, "Gamepad mappings '" + k.path + "': cannot read it (") == 1 &&
                            t.find(k.reason) != std::string::npos &&
                            db_mapping(a) == before;
            if (!ok) { all = false; why += " [" + std::string(k.reason) + ": " + t + "]"; }
        }
        log.clear();
        const auto re = GamepadHost::load_mappings(put("empty.txt", ""));
        const bool empty_ok = re.read && re.applied == 0 && re.rejected == 0 &&
                              log.str().find("cannot read it") == std::string::npos;
        check("GMAP-10", "unreadable files (missing with '{}' in the name, a directory, over the cap, at the cap, UTF-16) log one error naming the path and change nothing; an empty file is read and applies nothing",
              all && empty_ok, why);
    }
    // GMAP-11: SDL_GAMECONTROLLERCONFIG (USER priority) beats the file (API).
    {
        SDL_SetHint(SDL_HINT_GAMECONTROLLERCONFIG, (gA + ",env pad,a:b2,b:b3,").c_str());
        SDL_ReloadGamepadMappings();
        log.clear();
        const std::string f = put("envprec.txt", gA + ",file pad,a:b1,b:b0,\n");
        const auto r = GamepadHost::load_mappings(f);
        const std::string m = db_mapping(a);
        check("GMAP-11", "precedence: SDL_GAMECONTROLLERCONFIG wins over the file's line for the same pad, and the log says so",
              r.read && r.applied == 1 && m.find("env pad,a:b2") != std::string::npos &&
              log.str().find("SDL_GAMECONTROLLERCONFIG is set") != std::string::npos,
              detail("applied=%d", r.applied) + " map=" + m + " log=" + log.str());
        SDL_ResetHint(SDL_HINT_GAMECONTROLLERCONFIG);
    }

    // GMAP-12: a rejected line after comments and blank lines is warned with its PHYSICAL line number.
    {
        SDL_ReloadGamepadMappings();
        (void)SDL_IsGamepad(a);
        log.clear();
        const std::string f = put("physline.txt",
            "# first comment\n\n   \n# second comment\nnot a mapping\n" +
            gA + ",jnext line pad,a:b1,b:b0,\n");
        const auto r = GamepadHost::load_mappings(f);
        const std::string t = log.str();
        check("GMAP-12", "a rejected line after comment and blank lines is warned with its physical line number (5)",
              r.read && r.applied == 1 && r.rejected == 1 &&
              t.find("line 5: the first field must be") != std::string::npos &&
              count_of(t, "' line ") == 1,
              "log=" + t);
    }
    // GMAP-13: an indented line (spaces and a tab) is applied.
    {
        SDL_ReloadGamepadMappings();
        (void)SDL_IsGamepad(a);
        const std::string head = gA + ",jnext indented pad,a:b1,b:b0,";
        const std::string f = put("indent.txt", "  \t " + head + "\n");
        const auto r = GamepadHost::load_mappings(f);
        const std::string m = db_mapping(a);
        check("GMAP-13", "an indented line (spaces and a tab) is applied, stored without the indent",
              r.read && r.applied == 1 && r.rejected == 0 && m.compare(0, head.size(), head) == 0,
              detail("applied=%d rejected=%d", r.applied, r.rejected) + " map=" + m);
    }

    SDL_DetachVirtualJoystick(a);
    GamepadHost::set_virtual_only(false);
    SDL_Quit();
}

// GMAP-14: a run-time reload re-opens a remapped pad held on Joy 2 (not only Joy 1).
// GMAP-15: Apply again after editing the same file re-applies; an unchanged file does not.
static void test_gh626_gmap_reload(const std::filesystem::path& dir) {
    if (!SDL_Init(SDL_INIT_JOYSTICK | SDL_INIT_GAMEPAD)) {
        skip("GMAP-14", "SDL joystick subsystem unavailable on this host");
        skip("GMAP-15", "SDL joystick subsystem unavailable on this host");
        skip("GMAP-16", "SDL joystick subsystem unavailable on this host");
        return;
    }
    const SDL_JoystickID a = gpa_attach("jnext pad A", 0x1234, 0x0001, false);
    const SDL_JoystickID c = gpa_attach("jnext stick C", 0x5678, 0x0002, true);
    if (!a || !c) {
        skip("GMAP-14", "SDL_AttachVirtualJoystick unavailable");
        skip("GMAP-15", "SDL_AttachVirtualJoystick unavailable");
        skip("GMAP-16", "SDL_AttachVirtualJoystick unavailable");
        if (a) SDL_DetachVirtualJoystick(a);
        if (c) SDL_DetachVirtualJoystick(c);
        SDL_Quit();
        return;
    }
    GamepadHost::set_virtual_only(true);
    LogCapture log;
    const std::string gA = gpa_guid(a), gC = gpa_guid(c);
    Joystick joy; joy.reset();
    {
        GamepadHost host(joy);
        host.enumerate_existing_devices();
        drain(host);
        const int sa = host.dispatcher().slot_for_instance(a);
        const int sc = host.dispatcher().slot_for_instance(c);
        const unsigned raw = press(host, c, sc, 0);
        const std::string F = u8(dir / "joy2.txt");
        write_file(dir / "joy2.txt", gC + ",jnext mapped stick,a:b1,b:b0,leftx:a0,lefty:a1,\n");
        host.reload_mappings(F);
        drain(host);
        const int sc2 = host.dispatcher().slot_for_instance(c);
        const unsigned mapped = press(host, c, sc2, 0);
        check("GMAP-14", "run time: a raw stick held on Joy 2 whose id the file maps is re-opened as a gamepad on Joy 2 (b0 = EAST = 0x020, was raw 0x010); pad A stays on Joy 1",
              sa == 0 && sc == 1 && sc2 == 1 && raw == 0x010 && mapped == 0x020 &&
              host.dispatcher().slot_for_instance(a) == 0,
              detail("sa=%d sc=%d", sa, sc) + detail(" sc2=%d", sc2) + detail(" raw=0x%03x", static_cast<int>(raw)) +
              detail(" mapped=0x%03x", static_cast<int>(mapped)));
        host.reload_mappings("");
        drain(host);
    }
    {
        GamepadHost::set_virtual_only(true);
        GamepadHost host(joy);
        host.enumerate_existing_devices();
        drain(host);
        const std::string F = u8(dir / "edit.txt");
        write_file(dir / "edit.txt", gA + ",jnext first,a:b1,b:b0,\n");
        log.clear();
        const bool first = host.reload_mappings_if_changed(F);
        drain(host);
        const unsigned v1 = press(host, a, 0, 0);
        log.clear();
        const bool again = host.reload_mappings_if_changed(F);
        drain(host);
        const bool quiet = log.str().find("Joystick 1 connected:") == std::string::npos &&
                           log.str().find("Gamepad mappings") == std::string::npos;
        write_file(dir / "edit.txt", gA + ",jnext second,a:b0,b:b1,\n# edited\n");
        log.clear();
        const bool edited = host.reload_mappings_if_changed(F);
        drain(host);
        const unsigned v2 = press(host, a, 0, 0);
        const bool shows = log.str().find("SDL mapping: " + gA + ",jnext second") != std::string::npos;
        check("GMAP-15", "Apply: a new path re-applies (b0 = EAST 0x020), the same unchanged file does not (nothing logged), the same path with an edited file does (b0 = SOUTH 0x010)",
              first && v1 == 0x020 && !again && quiet && edited && v2 == 0x010 && shows,
              detail("first=%d again=%d", first, again) + detail(" edited=%d", edited) +
              detail(" v1=0x%03x", static_cast<int>(v1)) + detail(" v2=0x%03x", static_cast<int>(v2)) + " log=" + log.str());

        // GMAP-16: the same-size edit (the guide's swap a:b0,b:b1 -> a:b1,b:b0) at the same path is
        // told apart by the last-write time only; set it two seconds on so the test does not depend on the clock.
        const auto fp = std::filesystem::u8path(F);
        std::error_code tec;
        const auto before_mt = std::filesystem::last_write_time(fp, tec);
        const auto size_before = std::filesystem::file_size(fp, tec);
        write_file(dir / "edit.txt", gA + ",jnext second,a:b1,b:b0,\n# edited\n");
        std::filesystem::last_write_time(fp, before_mt + std::chrono::seconds(2), tec);
        const bool same_size = std::filesystem::file_size(fp, tec) == size_before;
        log.clear();
        const bool swapped = host.reload_mappings_if_changed(F);
        drain(host);
        const unsigned v3 = press(host, a, 0, 0);
        check("GMAP-16", "Apply: a same-size edit of the same path (a:b0,b:b1 swapped to a:b1,b:b0, new write time) re-applies and the new mapping is live (b0 = EAST 0x020)",
              same_size && !tec && swapped && v3 == 0x020 &&
              log.str().find("SDL mapping: " + gA + ",jnext second,a:b1,b:b0,") != std::string::npos,
              detail("same_size=%d swapped=%d", same_size, swapped) + detail(" v3=0x%03x", static_cast<int>(v3)) + " log=" + log.str());
        host.reload_mappings("");
        drain(host);
    }
    SDL_DetachVirtualJoystick(a);
    SDL_DetachVirtualJoystick(c);
    GamepadHost::set_virtual_only(false);
    SDL_Quit();
}

static void test_gh626_gmap() {
    std::error_code ec;
    const auto dir = std::filesystem::temp_directory_path(ec) /
        std::filesystem::u8path("jnext-gmap " + std::to_string(SDL_GetTicksNS()) + " \xC3\xB1");
    std::filesystem::create_directories(dir, ec);
    if (ec) { skip_gmap("cannot create a scratch directory"); return; }
    test_gh626_gmap_pad_a(dir);
    test_gh626_gmap_stick_c(dir);
    test_gh626_gmap_files(dir);
    test_gh626_gmap_reload(dir);
    std::filesystem::remove_all(dir, ec);
}

int main() {
    std::printf("input_integration_native_test (GPA-03, GPD-05, GPD-10, GMAP-01..16: a joystick SDL does not map, the mappings file)\n");
    test_gh311_gpa03();
    test_gh626_gpd05();
    test_gh626_gmap();
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n",
                g_pass + g_fail + g_skip, g_pass, g_fail, g_skip);
    return g_fail ? 1 : 0;
}
