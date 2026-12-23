// Magic script port (GH #644): a program writes `exit [N]` to an opt-in port.
//
// Oracle: the grammar and behaviour in the issue's plan (a host feature: no VHDL
// counterpart, except that the example port 0xBEEF decodes to nothing on the Next,
// zxnext.vhd:2537-2582). MSCR-01..09 drive the pure line parser byte by byte;
// MSCR-10..18 a real ZX48K Emulator running a Z80 program that writes the line with
// OUT (C),A; MSCR-19 the frontends' shared exit rule (platform/guest_exit.h).
// MSCR-24..40 (GH #652) are `printf`: format rows against ISO C11 7.21.6.1 (the
// expected strings are literals here, never made by snprintf), the grammar rows
// against the plan's owner decisions, the machine rows against the program layout
// below and the core's PC semantics, measured: inside the port write of `OUT (C),A` PC is still the OUT's own address, 0x800A.
//
// Run: ./build/test/magic_script_test

#include "core/emulator.h"
#include "core/emulator_config.h"
#include "core/magic_script.h"
#include "debug/debugger.h"
#include "platform/emulator_boot.h"
#include "platform/guest_exit.h"
#include "platform/magic_printf.h"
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
constexpr uint16_t MSG_ADDR  = 0x8011;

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
        0x21, static_cast<uint8_t>(MSG_ADDR & 0xFF), static_cast<uint8_t>(MSG_ADDR >> 8),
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

// printf helpers: `fmt` is the C text between the quotes (escapes included); one
// `, 0` argument is appended per value, so the count check passes.
MagicScript::Result parse_fmt(const std::string& fmt, size_t nargs) {
    std::string line = "printf \"" + fmt + "\"";
    for (size_t i = 0; i < nargs; ++i) line += ", 0";
    return one(line + "\n");
}

uint8_t zero_peek(uint16_t) { return 0; }

// Render `fmt` over `vals`; `ok` says whether it rendered.
std::string fmt_vals(const std::string& fmt, const std::vector<int32_t>& vals, bool& ok,
                     const std::function<uint8_t(uint16_t)>& peek = zero_peek,
                     bool* capped = nullptr, std::string* err = nullptr) {
    auto r = parse_fmt(fmt, vals.size());
    std::string out, e;
    ok = r.kind == K::Printf && MagicScript::render(r, vals, peek, out, e, capped);
    if (err) *err = r.kind == K::Printf ? e : r.message;
    return out;
}

bool is_invalid_with(const std::string& line, const std::string& word) {
    auto r = one(line);
    return r.kind == K::Invalid && r.message.find(word) != std::string::npos;
}

std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::string temp_path(const char* tag) {
    static int n = 0;
    return (std::filesystem::temp_directory_path() /
            ("jnext-mscr-" + std::string(tag) + "-" + std::to_string(::JT_PID()) + "-" +
             std::to_string(++n))).string();
}

// A machine with the script port at 0xBEEF, the printf hook installed over a
// Debugger of its own, writing to a temp file.
struct PrintfRig {
    Emulator emu;
    std::unique_ptr<jnext::dbg::Debugger> dbg;
    MagicPrintfOutput out;
    std::string path = temp_path("out");
    explicit PrintfRig(bool install = true) {
        build(emu, 0xBEEF);
        dbg = std::make_unique<jnext::dbg::Debugger>(emu);
        std::string why;
        out.open(path, false, why);
        if (install) install_magic_printf(emu, *dbg, out);
    }
    ~PrintfRig() { out.close(); std::filesystem::remove(path); }
    std::string content() { return read_file(path); }
};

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


    // ── GH #652: printf ──────────────────────────────────────────────────

    // MSCR-24: the command word, blanks, and what a parse yields.
    {
        auto a = one("printf \"A=%02x\\n\", A\n");
        const bool shape = a.kind == K::Printf && a.args.size() == 1 && a.args[0] == "A" &&
            a.pieces.size() == 3 &&
            a.pieces[0].literal && a.pieces[0].text == "A=" &&
            !a.pieces[1].literal && a.pieces[1].conv == 'x' && a.pieces[1].flags == "0" &&
            a.pieces[1].width == 2 && a.pieces[1].precision == -1 &&
            a.pieces[2].literal && a.pieces[2].text == "\n";
        auto b = one("PRINTF \"hi\"\n");
        auto c = one("  printf  \"x\"  \n");
        check("MSCR-24", "`printf \"A=%02x\\n\", A` parses to 3 pieces and 1 argument; PRINTF and blanks are accepted",
              shape && b.kind == K::Printf && b.args.empty() && b.pieces.size() == 1 &&
              c.kind == K::Printf && c.pieces[0].text == "x");
    }

    // MSCR-25: the escapes, exactly five.
    {
        auto a = one(R"X(printf "\n\t\\\"\x41\x00\xff"
)X");
        const bool decoded = a.kind == K::Printf && a.pieces.size() == 1 &&
            a.pieces[0].text == std::string("\n\t\\\"A\0\xff", 7);
        auto b = one(R"X(printf "\x4a\x4A"
)X");
        const bool bad =
            is_invalid_with(R"X(printf "\r"
)X", "escape") &&
            is_invalid_with(R"X(printf "\0"
)X", "escape") &&
            is_invalid_with(R"X(printf "\q"
)X", "escape") &&
            one(R"X(printf "\x4"
)X").kind == K::Invalid &&
            one(R"X(printf "\xZZ"
)X").kind == K::Invalid &&
            one(R"X(printf "abc\"
)X").kind == K::Invalid;
        check("MSCR-25", "escapes \\n \\t \\\\ \\\" \\xHH decode to their bytes; \\r \\0 \\q \\x4 \\xZZ and an unclosed quote are invalid",
              decoded && b.kind == K::Printf && b.pieces[0].text == "JJ" && bad);
    }

    // MSCR-26: commas split arguments at top level only.
    {
        auto a = one("printf \"a,b %d %d\", phys[1, 2], mem[HL+1]\n");
        const bool split = a.kind == K::Printf && a.args.size() == 2 &&
            a.args[0] == "phys[1, 2]" && a.args[1] == "mem[HL+1]" &&
            a.pieces[0].text == "a,b ";
        const char* bad[] = {
            "printf \"%d\" A\n", "printf \"%d\", \n", "printf \"%d\",, A\n", "printf \"%d\", A,\n",
            "printf \"%d\", mem[1]]\n", "printf \"%d\", (1\n", "printf\n", "printf A\n",
        };
        bool all_bad = true;
        for (const char* b : bad) all_bad = all_bad && one(b).kind == K::Invalid;
        check("MSCR-26", "a comma in brackets or in the format does not split; a missing/extra comma, a bad bracket, no format are invalid",
              split && all_bad);
    }

    // MSCR-27: the argument count.
    check("MSCR-27", "conversions and arguments must match: `%d` with 0 args and `x` with 1 arg are invalid; `%d%%` with 1 and `%%` with 0 are fine",
          one("printf \"%d\"\n").kind == K::Invalid && one("printf \"x\", A\n").kind == K::Invalid &&
          one("printf \"%d%%\", A\n").kind == K::Printf && one("printf \"%%\"\n").kind == K::Printf);

    // MSCR-28: what a conversion may be.
    {
        const char* refused[] = {
            "%f", "%e", "%g", "%a", "%p", "%n", "%hd", "%ld", "%lld", "%zd", "%*d", "%.*d", "%'d",
            "%#d", "%#i", "%#u", "%#c", "%#s", "%0s", "%0c", "%.2c", "%q", "%F", "%E", "%G", "%A",
            "%C", "%S", "%jd", "%td", "%Ld", "%hhd", "%5%", "%65536d", "%.65536s", "%99999999999d",
        };
        bool all = true;
        std::string which;
        for (const char* f : refused) {
            auto r = parse_fmt(f, 1);
            if (r.kind != K::Invalid) { all = false; which += std::string(f) + " "; }
        }
        // A trailing '%' (inside the quotes).
        auto t = one("printf \"100%\"\n");
        const char* accepted[] = { "%-+ 0#x", "%65535d", "%.0s", "%5.3x", "%#o", "%+d", "% d" };
        bool acc = true;
        for (const char* f : accepted) acc = acc && parse_fmt(f, 1).kind == K::Printf;
        check("MSCR-28", "floats, p n, length modifiers, *, ', undefined flag combinations, a precision on c, a lone % and huge widths are invalid; C's flags are accepted",
              all && t.kind == K::Invalid && acc, which);
    }

    // MSCR-29: integer conversions (ISO C11 7.21.6.1).
    {
        struct Row { const char* fmt; int32_t v; const char* want; };
        const Row rows[] = {
            { "%d", -1, "-1" }, { "%i", 42, "42" }, { "%i", -1, "-1" }, { "%u", -1, "4294967295" },
            { "%x", 255, "ff" }, { "%x", -1, "ffffffff" }, { "%X", 0xBEEF, "BEEF" },
            { "%04x", 5, "0005" }, { "%-5d|", 42, "42   |" }, { "%+d", 5, "+5" }, { "% d", 5, " 5" },
            { "%#x", 255, "0xff" }, { "%#x", 0, "0" }, { "%#o", 8, "010" }, { "%o", 8, "10" },
            { "%.3d", 7, "007" }, { "%5.3x", 10, "  00a" }, { "%08.3d", 7, "     007" },
        };
        bool all = true;
        std::string bad;
        for (const Row& r : rows) {
            bool ok = false;
            const std::string got = fmt_vals(r.fmt, { r.v }, ok);
            if (!ok || got != r.want) { all = false; bad += std::string(r.fmt) + "->[" + got + "] "; }
        }
        check("MSCR-29", "%d %i %u %x %X %o with flags, width and precision give C's exact strings (32-bit)", all, bad);
    }

    // MSCR-30: %c and %%.
    {
        bool ok = false;
        const std::string a = fmt_vals("%c", { 65 }, ok);
        const bool oka = ok;
        const std::string b = fmt_vals("%c", { 0x141 }, ok);
        const std::string z = fmt_vals("%c", { 0 }, ok);
        const std::string w = fmt_vals("%3c", { 66 }, ok);
        const std::string l = fmt_vals("%-3c|", { 66 }, ok);
        const std::string hi = fmt_vals("%c", { 0xC1 }, ok);
        const std::string pc = fmt_vals("%%", {}, ok);
        auto nul = one("printf \"a\\x00b\"\n");
        check("MSCR-30", "%c is the low byte (a 0 is one NUL byte), width pads, %% is %, a \\x00 in the format is a byte",
              oka && a == "A" && b == "A" && hi == std::string("\xC1", 1) && z == std::string(1, '\0') && w == "  B" && l == "B  |" &&
              pc == "%" && nul.kind == K::Printf && nul.pieces[0].text == std::string("a\0b", 3));
    }

    // MSCR-31: %s reads memory.
    {
        std::vector<uint8_t> mem(65536, 0);
        auto put = [&](uint16_t a, const std::vector<uint8_t>& b) {
            for (size_t i = 0; i < b.size(); ++i) mem[static_cast<uint16_t>(a + i)] = b[i];
        };
        put(0x8100, { 'h', 'e', 'l', 'l', 'o', 0 });
        put(0x8200, { 1, 0x80, 0xFF, 0 });
        put(0xFFFE, { 'a', 'b' });
        put(0x0000, { 'c', 0 });
        auto peek = [&](uint16_t a) { return mem[a]; };
        bool ok = false;
        const std::string a = fmt_vals("%s", { 0x8100 }, ok, peek);
        const std::string b = fmt_vals("%.3s", { 0x8100 }, ok, peek);
        const std::string c = fmt_vals("%7s", { 0x8100 }, ok, peek);
        const std::string d = fmt_vals("%-7s|", { 0x8100 }, ok, peek);
        const std::string e = fmt_vals("%s", { 0x8200 }, ok, peek);
        const std::string f = fmt_vals("%s", { 0xFFFE }, ok, peek);
        const std::string g = fmt_vals("%.2s", { 0xFFFE }, ok, peek);
        check("MSCR-31", "%s stops at NUL or the precision, pads, copies bytes 01 80 FF raw, and wraps from 0xFFFF to 0",
              a == "hello" && b == "hel" && c == "  hello" && d == "hello  |" &&
              e == std::string("\x01\x80\xFF", 3) && f == "abc" && g == "ab");
    }

    // MSCR-32: the 64 KB cap and the address range.
    {
        std::vector<uint8_t> mem(65536, 'x');
        auto peek = [&](uint16_t a) { return mem[a]; };
        bool ok = false, capped = false;
        const std::string a = fmt_vals("%s", { 0x4000 }, ok, peek, &capped);
        const bool ok1 = ok;
        std::string e1, e2;
        fmt_vals("%s", { -1 }, ok, peek, nullptr, &e1);
        const bool ok2 = ok;
        fmt_vals("%s", { 0x10000 }, ok, peek, nullptr, &e2);
        const bool ok3 = ok;
        bool capped3 = true;
        const std::string p3 = fmt_vals("%.3s", { 0x4000 }, ok, peek, &capped3);
        check("MSCR-32", "a string with no NUL gives exactly 65536 bytes and `capped`; `%.3s` of it is `xxx` and not capped; addresses -1 and 0x10000 are errors",
              ok1 && a.size() == 65536 && capped && ok && p3 == "xxx" && !capped3 &&
              !ok2 && !ok3 && !e1.empty() && !e2.empty());
    }

    // MSCR-33: no newline is added.
    {
        auto r = one("printf \"ab\"\n");
        std::string out, err;
        const bool ok = MagicScript::render(r, {}, zero_peek, out, err);
        check("MSCR-33", "`printf \"ab\"` renders exactly 2 bytes", ok && out == "ab", out);
    }

    // MSCR-34: arguments are read at the OUT, not at the frame end.
    {
        PrintfRig rig;
        const std::string line = "printf \"%02X %04X %04X %04X\", A, BC, HL, PC";
        load_program(rig.emu, 0xBEEF, line + "\n");
        run(rig.emu);
        char want[64];
        std::snprintf(want, sizeof want, "0A BEEF %04X 800A", MSG_ADDR + static_cast<unsigned>(line.size()));
        check("MSCR-34", "A, BC, HL and PC are those of the OUT that writes the LF: A=0A, PC=800A the OUT's own address (not the frame end's)",
              rig.content() == want && !rig.emu.take_magic_script_failure(), rig.content());
    }

    // MSCR-35: any failure prints nothing for its line and fails the run.
    {
        PrintfRig rig;
        const std::string lines =
            "printf \"%d\", NOPE\n"
            "printf \"%d\", 1/0\n"
            "printf \"%d\", mem[0x10000]\n"
            "printf \"%d\", @nosuch\n"
            "printf \"%s\", 0x10000\n"
            "printf \"%d %d\", 1, 1/0\n"
            "printf \"ok\"\n";
        load_program(rig.emu, 0xBEEF, lines);
        run(rig.emu);
        const bool failed = rig.emu.take_magic_script_failure();
        const uint16_t pc = rig.emu.cpu().get_registers().PC;
        // The reason a line failed is the hook's own: ask it for one (the log goes to
        // spdlog's stderr sink, which a dup2 of fd 2 does not reach on Windows).
        std::string why;
        const bool hook_ok = rig.emu.on_magic_printf(one("printf \"%d\", NOPE\n"), why);
        check("MSCR-35", "six failing printf lines print nothing, not even a partial `1 `; `ok` after them prints; the run is failed and reached the HALT",
              rig.content() == "ok" && failed && pc >= 0x8010 && pc <= 0x8011 &&
              !hook_ok && why.find("printf argument 1 'NOPE'") != std::string::npos,
              rig.content() + " | " + why);
    }

    // MSCR-36: symbols resolve; cvar without a source map is refused.
    {
        PrintfRig rig;
        const std::string sym = temp_path("sym") + ".sym";
        {
            std::ofstream f(sym);
            f << "buf: EQU 0x00008100\n" << "other: EQU 0x00008200\n";
        }
        std::string why;
        auto loaded = rig.dbg->load_map(sym, jnext::dbg::MapFormat::Z88dkOrSjasmplus, &why);
        const uint8_t str[] = { 'h', 'i', 0 };
        for (size_t i = 0; i < sizeof str; ++i) rig.emu.mmu().write(static_cast<uint16_t>(0x8100 + i), str[i]);
        port_write(rig.emu, 0xBEEF, "printf \"%s=%d\", @buf, mem[@buf]\n");
        const std::string after_ok = rig.content();
        port_write(rig.emu, 0xBEEF, "printf \"%d\", cvar(x)\n");
        const bool failed = rig.emu.take_magic_script_failure();
        std::string err;
        rig.emu.on_magic_printf(one("printf \"%d\", cvar(x)\n"), err);
        std::filesystem::remove(sym);
        check("MSCR-36", "`@buf` from a loaded map prints `hi=104`; `cvar(x)` with no source map is an invalid line and prints nothing",
              loaded && after_ok == "hi=104" && rig.content() == after_ok && failed &&
              err.find("printf argument 1") != std::string::npos, after_ok + " | " + err);
    }

    // MSCR-37: a replay prints nothing.
    {
        PrintfRig rig;
        rig.emu.set_replay_mode(true);
        port_write(rig.emu, 0xBEEF, "printf \"x\"\n");
        rig.emu.set_replay_mode(false);
        check("MSCR-37", "a printf written while replaying rewound frames prints nothing and fails nothing",
              rig.content().empty() && !rig.emu.take_magic_script_failure());
    }

    // MSCR-38: the hook survives a cold boot.
    {
        PrintfRig rig;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZX48K;
        cfg.magic_script_port_enabled = true;
        cfg.magic_script_port_address = 0xBEEF;
        emulator_cold_boot(rig.emu, cfg);
        rig.dbg->on_cold_boot_done();
        load_program(rig.emu, 0xBEEF, "printf \"after\"\n");
        run(rig.emu);
        check("MSCR-38", "after emulator_cold_boot the printf hook still prints",
              rig.content() == "after" && !rig.emu.take_magic_script_failure(), rig.content());
    }

    // MSCR-39: no hook, no silent drop.
    {
        PrintfRig rig(false);
        const std::string err = capture_stderr([&] { port_write(rig.emu, 0xBEEF, "printf \"x\"\n"); });
        // A sink that cannot write makes the line invalid (a closed sink stands in
        // for a full disk, portably).
        PrintfRig closed;
        closed.out.close();
        port_write(closed.emu, 0xBEEF, "printf \"x\"\n");
        const bool closed_failed = closed.emu.take_magic_script_failure();
        check("MSCR-39", "a printf line with no hook installed, or whose sink cannot write, is a failed line, never silently dropped",
              rig.emu.take_magic_script_failure() && rig.content().empty() && closed_failed);
    }

    // MSCR-40: the sink.
    {
        const std::string path = temp_path("sink");
        { std::ofstream f(path, std::ios::binary); f << "old"; }
        MagicPrintfOutput o;
        std::string why;
        const bool opened = o.open(path, false, why);
        const bool wrote = o.write("a\n", why);
        const std::string mid = read_file(path);              // not closed: flushed
        o.close();
        MagicPrintfOutput o2;
        const bool opened2 = o2.open(path, true, why) && o2.write("b", why);
        const std::string app = read_file(path);
        o2.close();
        MagicPrintfOutput o3;
        std::string why3;
        const bool bad = !o3.open((std::filesystem::path(path + "-dir") / "no" / "f").string(), false, why3);
        std::filesystem::remove(path);
        check("MSCR-40", "the sink truncates, writes bytes exactly (a \\n is 1 byte) and flushes; append keeps; an uncreatable file fails with a reason",
              opened && wrote && mid == "a\n" && mid.size() == 2 && opened2 && app == "a\nb" &&
              bad && !why3.empty(), mid + "|" + app);
    }

    // MSCR-41: a conversion cut off by the closing quote or the end of the line is "format ends inside a
    // conversion" (the shared conversion parser's `quote` argument; GH #653), not an unsupported conversion.
    {
        MagicScript m;
        auto v = feed_all(m, "printf \"%\"\nprintf \"ab%5\"\n");
        check("MSCR-41", "`printf \"%\"` and `printf \"ab%5\"` are Invalid with `printf: format ends inside a conversion`",
              v.size() == 2 && v[0].kind == K::Invalid && v[0].message == "printf: format ends inside a conversion" &&
                  v[1].kind == K::Invalid && v[1].message == "printf: format ends inside a conversion",
              v.size() == 2 ? v[0].message + " | " + v[1].message : std::string("rows"));
    }

    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n", g_total, g_pass, g_fail, 0);
    return g_fail == 0 ? 0 : 1;
}
