// Magic script port (GH #644): a program writes `exit [N]` to an opt-in port.
//
// Oracle: the grammar and behaviour in the issue's plan (a host feature: no VHDL
// counterpart, except that the example port 0xBEEF decodes to nothing on the Next,
// zxnext.vhd:2537-2582). MSCR-01..09 drive the pure line parser byte by byte;
// MSCR-10..18 a real ZX48K Emulator running a Z80 program that writes the line with
// OUT (C),A; MSCR-19 the frontends' shared exit rule (platform/guest_exit.h).
//
// Run: ./build/test/magic_script_test

#include "core/emulator.h"
#include "core/emulator_config.h"
#include "core/magic_script.h"
#include "platform/guest_exit.h"
#include "../row_id.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#ifdef _WIN32
#include <io.h>
#include <process.h>
#define JT_DUP _dup
#define JT_DUP2 _dup2
#define JT_FILENO _fileno
#define JT_PID _getpid
#else
#include <unistd.h>
#define JT_DUP dup
#define JT_DUP2 dup2
#define JT_FILENO fileno
#define JT_PID getpid
#endif

namespace {

int g_total = 0, g_pass = 0, g_fail = 0;

void check(const char* id, const char* desc_, bool cond, const std::string& detail = {}) {
    const std::string d = std::string(desc_) + (detail.empty() ? "" : " [got: " + detail + "]");
    const char* desc = d.c_str();
    report_row_id(id);
    ++g_total;
    if (cond) ++g_pass;
    else { ++g_fail; std::printf("  FAIL %s: %s\n", id, desc);
        if (!detail.empty()) std::printf("  FAIL %s: got [%s]\n", id, detail.c_str()); }
}

using K = MagicScript::Result::Kind;

// Feed `s` (every byte, including any NULs it spells with \0 escapes via the
// length) and return the results that are not None, in order.
std::vector<MagicScript::Result> feed_all(MagicScript& m, const std::string& s) {
    std::vector<MagicScript::Result> out;
    for (unsigned char c : s) {
        auto r = m.feed(c);
        if (r.kind != K::None) out.push_back(r);
    }
    return out;
}

// One line through a fresh parser: its single result (None when there is none).
MagicScript::Result one(const std::string& s) {
    MagicScript m;
    auto v = feed_all(m, s);
    return v.empty() ? MagicScript::Result{} : v.back();
}

bool is_exit(const MagicScript::Result& r, int code) { return r.kind == K::Exit && r.code == code; }

// ── Emulator helpers ──────────────────────────────────────────────────

constexpr uint16_t PROG = 0x8000;
constexpr uint16_t MSG  = 0x8011;

// A ZX48K machine; `script_port` < 0 leaves the option off.
void build(Emulator& emu, int script_port, int magic_port = -1) {
    EmulatorConfig cfg;
    cfg.type = MachineType::ZX48K;
    if (script_port >= 0) {
        cfg.magic_script_port_enabled = true;
        cfg.magic_script_port_address = static_cast<uint16_t>(script_port);
    }
    if (magic_port >= 0) {
        cfg.magic_port_enabled = true;
        cfg.magic_port_address = static_cast<uint16_t>(magic_port);
        cfg.magic_port_mode = EmulatorConfig::MagicPortMode::LINE;
    }
    emu.init(cfg);
}

// Load: LD BC,port / LD HL,msg / loop: LD A,(HL) / OR A / JR Z,done /
// OUT (C),A / INC HL / JR loop / done: DI / HALT, then `msg` (NUL-terminated).
void load_program(Emulator& emu, uint16_t port, const std::string& msg) {
    std::vector<uint8_t> p = {
        0x01, static_cast<uint8_t>(port & 0xFF), static_cast<uint8_t>(port >> 8),
        0x21, static_cast<uint8_t>(MSG & 0xFF), static_cast<uint8_t>(MSG >> 8),
        0x7E, 0xB7, 0x28, 0x05, 0xED, 0x79, 0x23, 0x18, 0xF7, 0xF3, 0x76,
    };
    for (unsigned char c : msg) p.push_back(c);
    p.push_back(0);
    for (size_t i = 0; i < p.size(); ++i)
        emu.mmu().write(static_cast<uint16_t>(PROG + i), p[i]);
    Z80Registers r = emu.cpu().get_registers();
    r.PC = PROG;
    r.SP = 0xFF00;
    r.IFF1 = 0;
    r.IFF2 = 0;
    emu.cpu().set_registers(r);
}

void run(Emulator& emu, int frames = 3) {
    for (int i = 0; i < frames; ++i) emu.run_frame();
}

void port_write(Emulator& emu, uint16_t port, const std::string& s) {
    for (unsigned char c : s) emu.port().write(port, c);
}

template <class F>
std::string capture_stderr(F fn) {
    static int n = 0;
    const std::string path = (std::filesystem::temp_directory_path() /
        ("jnext-mscr-" + std::to_string(::JT_PID()) + "-" + std::to_string(++n) + ".txt")).string();
    std::fflush(stderr);
    const int saved = JT_DUP(JT_FILENO(stderr));
    std::FILE* f = std::fopen(path.c_str(), "wb");
    JT_DUP2(JT_FILENO(f), JT_FILENO(stderr));
    fn();
    std::fflush(stderr);
    JT_DUP2(saved, JT_FILENO(stderr));
    std::fclose(f);
    std::string out;
    {
        std::ifstream in(path, std::ios::binary);
        out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    std::filesystem::remove(path);
    return out;
}

}  // namespace

int main() {
    std::printf("Magic script port tests (GH #644)\n");

    // MSCR-01: exit\n -> Exit(0) on the LF byte, None before.
    {
        MagicScript m;
        bool early = false;
        for (char c : std::string("exit")) if (m.feed(static_cast<uint8_t>(c)).kind != K::None) early = true;
        auto r = m.feed('\n');
        check("MSCR-01", "`exit` + LF is one Exit(0), on the LF byte only", !early && is_exit(r, 0));
    }

    // MSCR-02: argument.
    check("MSCR-02", "`exit 7`, `exit 255`, `exit 0`, `exit 007` give 7, 255, 0, 7",
          is_exit(one("exit 7\n"), 7) && is_exit(one("exit 255\n"), 255) &&
          is_exit(one("exit 0\n"), 0) && is_exit(one("exit 007\n"), 7));

    // MSCR-03: terminators; the empty line of CRLF is ignored.
    {
        MagicScript m;
        auto a = feed_all(m, "exit 1\r");
        auto b = feed_all(m, "exit 2\n");
        auto c = feed_all(m, std::string("exit 3\0", 7));
        auto d = feed_all(m, "exit 4\r\n");
        check("MSCR-03", "CR, LF and NUL end a line; CRLF's second half is an empty line, ignored",
              a.size() == 1 && is_exit(a[0], 1) && b.size() == 1 && is_exit(b[0], 2) &&
              c.size() == 1 && is_exit(c[0], 3) && d.size() == 1 && is_exit(d[0], 4));
    }

    // MSCR-04: blanks and case.
    check("MSCR-04", "leading/trailing blanks and TAB are ignored; the command word is case-insensitive",
          is_exit(one("  EXIT\t3  \n"), 3) && is_exit(one("Exit 5\n"), 5));

    // MSCR-05: bad arguments.
    {
        const char* bad[] = { "exit 256\n", "exit -1\n", "exit +1\n", "exit 3x\n", "exit 1 2\n",
                              "exit 0x10\n", "exit 99999999999999999999\n" };
        bool all = true;
        for (const char* b : bad) all = all && one(b).kind == K::Invalid;
        check("MSCR-05", "256, signs, junk, two arguments, 0x prefix and an overflowing number are invalid", all);
    }

    // MSCR-06: recovers on the next line.
    {
        MagicScript m;
        auto v = feed_all(m, "quit\nexit 9\n");
        check("MSCR-06", "an unknown command is invalid and the next line still works",
              v.size() == 2 && v[0].kind == K::Invalid && is_exit(v[1], 9));
    }

    // MSCR-07: the 255-byte cap, one error per line.
    {
        MagicScript m1;
        auto v1 = feed_all(m1, "exit" + std::string(251, ' ') + "\n");           // 255 bytes
        MagicScript m2;
        auto v2 = feed_all(m2, "exit" + std::string(252, ' ') + "\nexit 5\n");    // exactly 256 bytes
        MagicScript m3;
        auto v3 = feed_all(m3, "exit" + std::string(252, ' ') + "junk junk junk\nexit 2\n");  // longer still
        check("MSCR-07", "255 bytes is a line; 256 and more are ONE Invalid for the whole line, then the next works",
              v1.size() == 1 && is_exit(v1[0], 0) &&
              v2.size() == 2 && v2[0].kind == K::Invalid && is_exit(v2[1], 5) &&
              v3.size() == 2 && v3[0].kind == K::Invalid && is_exit(v3[1], 2));
    }

    // MSCR-08: bytes outside printable ASCII.
    auto bad_byte = [](const std::string& s) {
        auto r = one(s);
        return r.kind == K::Invalid && r.message.find("printable") != std::string::npos;
    };
    check("MSCR-08", "0x01, 0x80 and 0xFF in a line make it invalid, for that reason",
          bad_byte("exit\x01\n") && bad_byte("exit\x80\n") && bad_byte("ex\xFF" "it\n"));

    // MSCR-09: a line split across calls.
    {
        MagicScript m;
        auto a = feed_all(m, "ex");
        auto b = feed_all(m, "it 4");
        auto c = feed_all(m, "\n");
        check("MSCR-09", "a line written in pieces (across frames) is one command",
              a.empty() && b.empty() && c.size() == 1 && is_exit(c[0], 4));
    }

    // MSCR-10: a Z80 program writes `exit 9` to the port.
    {
        Emulator emu;
        build(emu, 0xBEEF);
        load_program(emu, 0xBEEF, "exit 9\n");
        run(emu);
        auto first = emu.take_guest_exit_request();
        auto second = emu.take_guest_exit_request();
        check("MSCR-10", "a program's OUT (C),A of `exit 9` + LF is taken once as 9, no failure",
              first && *first == 9 && !second && !emu.take_magic_script_failure());
    }

    // MSCR-11: option off -> nothing.
    {
        Emulator emu;
        build(emu, -1);
        load_program(emu, 0xBEEF, "exit 9\n");
        run(emu);
        check("MSCR-11", "with the option off the same program leaves no request and no failure",
              !emu.take_guest_exit_request() && !emu.take_magic_script_failure());
    }

    // MSCR-12: full 16-bit decode.
    {
        Emulator emu;
        build(emu, 0xBEEF);
        port_write(emu, 0xBEEE, "exit 1\n");
        port_write(emu, 0xBFEF, "exit 1\n");
        port_write(emu, 0x00EF, "exit 1\n");
        check("MSCR-12", "writes to 0xBEEE, 0xBFEF and 0x00EF (one part of the address off) are not the port",
              !emu.take_guest_exit_request());
    }

    // MSCR-13: invalid line -> failure latched once.
    {
        Emulator emu;
        build(emu, 0xBEEF);
        load_program(emu, 0xBEEF, "exti 9\n");
        run(emu);
        const bool f1 = emu.take_magic_script_failure();
        const bool f2 = emu.take_magic_script_failure();
        check("MSCR-13", "an invalid line gives no exit request and one failure, consumed once",
              !emu.take_guest_exit_request() && f1 && !f2);
    }

    // MSCR-14: rewind replay does not feed the parser.
    {
        Emulator emu;
        build(emu, 0xBEEF);
        emu.set_replay_mode(true);
        port_write(emu, 0xBEEF, "exit 1\n");
        emu.set_replay_mode(false);
        check("MSCR-14", "a write while replaying rewound frames is not fed to the parser",
              !emu.take_guest_exit_request());
    }

    // MSCR-15: each port sees only its own bytes.
    {
        Emulator emu;
        build(emu, 0xBEEF, 0xCAFE);
        const std::string err = capture_stderr([&] { port_write(emu, 0xCAFE, "exit 1\n"); });
        check("MSCR-15", "`exit 1` written to the magic port is printed there, not run as a command",
              !emu.take_guest_exit_request() && err == "exit 1\n", err);
    }

    // MSCR-16: the warm-start recorder has the port off.
    {
        EmulatorConfig live;
        live.type = MachineType::ZXN_ISSUE2;
        live.magic_script_port_enabled = true;
        live.magic_script_port_address = 0xBEEF;
        const EmulatorConfig b = Emulator::warm_start_boot_config(live);
        check("MSCR-16", "warm_start_boot_config drops the script port and keeps the machine",
              !b.magic_script_port_enabled && b.type == MachineType::ZXN_ISSUE2);
    }

    // MSCR-17: the magic port's line buffer is per instance.
    {
        std::string err;
        {
            auto first = std::make_unique<Emulator>();
            build(*first, -1, 0xCAFE);
            err += capture_stderr([&] { port_write(*first, 0xCAFE, "Hel"); });
            first.reset();
            Emulator second;
            build(second, -1, 0xCAFE);
            err += capture_stderr([&] { port_write(second, 0xCAFE, "lo\n"); });
        }
        check("MSCR-17", "a partial magic-port line is not carried into the next Emulator",
              err == "lo\n", err);
    }

    // MSCR-18: first exit wins within a frame.
    {
        Emulator emu;
        build(emu, 0xBEEF);
        load_program(emu, 0xBEEF, "exit 3\nexit 4\n");
        run(emu);
        auto r = emu.take_guest_exit_request();
        check("MSCR-18", "two exits in one frame: the first wins", r && *r == 3);
    }

    // MSCR-19: the frontends' exit rule.
    {
        struct Case { int prior; const char* line; int want_code; bool want_ret; };
        const Case cases[] = {
            { 0, "exit 0\n", 0, true },
            { 1, "exit 0\n", 1, true },
            { 1, "exit 7\n", 7, true },
            { 0, "exti 0\n", 1, false },
        };
        bool ok = true;
        for (const Case& c : cases) {
            Emulator emu;
            build(emu, 0xBEEF);
            port_write(emu, 0xBEEF, c.line);
            int code = c.prior;
            RunEnd end;
            const bool ret = take_guest_exit(emu, code, end);
            ok = ok && ret == c.want_ret && code == c.want_code;
        }
        // An invalid line AND an exit 0 in one frame: status 1, and the exit is taken.
        {
            Emulator emu;
            build(emu, 0xBEEF);
            port_write(emu, 0xBEEF, "exti 1\nexit 0\n");
            int code = 0;
            RunEnd end;
            const bool ret = take_guest_exit(emu, code, end);
            ok = ok && ret && code == 1;
            ok = ok && end.cause_or("none").find("magic script exit") != std::string::npos;
        }
        check("MSCR-19", "take_guest_exit: a non-zero status is kept, 0 never hides a failure, an invalid line gives 1",
              ok);
    }

    // MSCR-20: a soft reset drops a partial script line (init resets the parser).
    {
        Emulator emu;
        build(emu, 0xBEEF);
        port_write(emu, 0xBEEF, "ex");
        emu.soft_reset();
        port_write(emu, 0xBEEF, "exit 7\n");
        auto r = emu.take_guest_exit_request();
        check("MSCR-20", "`ex`, a soft reset, then `exit 7`: exit 7 and no invalid line",
              r && *r == 7 && !emu.take_magic_script_failure());
    }

    // MSCR-21: a soft reset drops a partial magic-port line.
    {
        Emulator emu;
        build(emu, -1, 0xCAFE);
        std::string err;
        err += capture_stderr([&] { port_write(emu, 0xCAFE, "Hel"); });
        emu.soft_reset();
        err += capture_stderr([&] { port_write(emu, 0xCAFE, "lo\n"); });
        check("MSCR-21", "`Hel`, a soft reset, then `lo` on the magic port prints `lo`, not `Hello`",
              err == "lo\n", err);
    }

    // MSCR-22: a bad byte spoils its own line only.
    {
        MagicScript m;
        auto v = feed_all(m, "ex\x01it\nexit 4\n");
        check("MSCR-22", "a line with a bad byte is Invalid and the next line on the same parser still exits",
              v.size() == 2 && v[0].kind == K::Invalid && is_exit(v[1], 4));
    }

    // MSCR-23: blank-only lines are ignored silently.
    {
        MagicScript m;
        auto v = feed_all(m, "   \n\t\n \t \r\n\nexit 2\n");
        check("MSCR-23", "blank-only lines give no result and no error; `exit 2` on the same parser still works",
              v.size() == 1 && is_exit(v[0], 2));
    }

    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n", g_total, g_pass, g_fail, 0);
    return g_fail == 0 ? 0 : 1;
}
