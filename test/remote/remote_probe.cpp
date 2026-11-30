#include "remote_probe.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "../nex_writer.h"
#include "debug/debugger.h"
#include "remote/dzrp/dzrp_protocol.h"
#include "remote/dzrp/nex_upload.h"
#include "remote/dzrp/remote_session.h"
#include "remote/tcp_link.h"
#include "version.h"

namespace jnext {
namespace remote {
namespace dzrp {

namespace {

using Clock = std::chrono::steady_clock;
using dbg::Capability;
using dbg::Debugger;
using dbg::EventKind;
using dbg::MemSpace;
using dbg::PauseReason;
using dbg::PumpBudget;
using dbg::RegId;
using dbg::Result;
using Bytes = std::vector<std::uint8_t>;

// The scenario's program, written at 0x8000 (19 bytes; 0x800A-0x800F stay zero):
//   8000 F3        di
//   8001 21 00 90  ld hl,0x9000
//   8004 34        inc (hl)          ; counter A at 0x9000
//   8005 CD 10 80  call 0x8010
//   8008 18 F7     jr 0x8001         ; 0x800A + (-9)
//   8010 23        inc hl
//   8011 34        inc (hl)          ; counter B at 0x9001
//   8012 C9        ret
const Bytes kProgram = {0xF3, 0x21, 0x00, 0x90, 0x34, 0xCD, 0x10, 0x80, 0x18, 0xF7,
                        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x23, 0x34, 0xC9};

/// Where Step Over by source line lands from $8DD9 in master/sccz80-cvars (the local facade's own landing, RTPS-01 pins it).
constexpr std::uint16_t kSourceOverLanding = 0x8DE1;
/// Scenario dezogif-source, from the stop in sum on its third call (vars.c:41): where Step Out by source line lands, the landings of the
/// Into steps that follow (the last one is sum's entry line, vars.c:29, kSourceIntoLine), and where the one instruction Step Into after it lands.
/// Taken from the reference machine's LOCAL source steps (remote_target_test RTP-DZS-01 compares them again every run).
constexpr std::uint16_t kSourceOutLanding      = 0x8DD9;
constexpr std::uint16_t kSourceIntoLandings[]  = {0x8DE1, 0x8D9D, 0x8DAC, 0x8CB9};
constexpr int           kSourceIntoLine        = 29;
constexpr std::uint16_t kRefreshLanding        = 0x8B64;

struct Options {
    std::string uri;
    std::string scenario;
    std::string work_dir;
    std::string program;   ///< scenario source: the NEX (its map and sources lie beside it)
    int         timeout_ms         = 2000;
    int         connect_timeout_ms = 5000;
    int         stop_timeout_ms    = 10000;
    bool        quickack           = false;   ///< --quickack on|off: the immediate-ACK knob of the TCP link
    bool        split_reads        = false;   ///< --split-reads on|off: dezogif_ng line fetches as pieces of at most 240 bytes
    std::string wire_log;                  ///< --wire-log FILE: one line per frame written or read (headers only, never a payload)
    std::shared_ptr<std::FILE> wire;       ///< the opened file (parse_args: a path that cannot be opened is a usage error)
};

void usage(std::FILE* out) {
    std::fputs(
        "usage: remote_target_probe [OPTIONS] --scenario NAME tcp:HOST:PORT\n"
        "  Drives a remote's DZRP server through the debugger's own remote stack\n"
        "  (RemoteSession, DzrpTarget, Debugger). Every landing is checked against the\n"
        "  Z80 encodings of the program the probe wrote.\n"
        "  jnext: another jnext (jnext --headless --dzrp-port N, paused or not): connect,\n"
        "  inspect, set a program, run, stop, step, watch, disconnect, reconnect.\n"
        "  dezogif: a dezogif_ng WiFi stub that is stopped (the NMI button pressed): connect,\n"
        "  upload a NEX the probe builds in --work-dir, breakpoints, stepping, edits while\n"
        "  running, Pause, the send gate, disconnect, reconnect.\n"
        "  source: a jnext that holds a z88dk program stopped at its NEX entry: load the program's sidecars,\n"
        "  break at a source line, read the call stack, the C frames, locals and globals, write a local, step\n"
        "  out and by source line, disconnect (needs --program FILE, the NEX).\n"
        "  dezogif-source: a dezogif_ng WiFi stub that is stopped: upload the z88dk program (a NEX) with its sidecars, read\n"
        "  it back over the wire, then the source scenario's checks and the rest of the debugger's C session (conditions,\n"
        "  source Into / Out, register write, ports, sprites, the NextREG panel), disconnect (needs --program FILE).\n"
        "  --scenario NAME          jnext | dezogif | source | dezogif-source\n"
        "  --program FILE           the NEX of scenario source and dezogif-source (required by them)\n"
        "  --wire-log FILE          one line per frame written (TX) or chunk read (RX) on the link: milliseconds,\n"
        "                           the byte count and, for a TX frame, its 6 header bytes (length, seq, id); an RX chunk that starts a\n"
        "                           frame shows its 5 header bytes (length, seq), any other RX chunk only its count: never a payload byte.\n"
        "                           The times run from the start of the probe, across reconnects. Exact at window 1, approximate when\n"
        "                           frames share a read.\n"
        "  --work-dir DIR           an existing directory (required by dezogif: the NEX goes there)\n"
        "  --timeout-ms N           response timeout (default 2000)\n"
        "  --connect-timeout-ms N   (default 5000)\n"
        "  --stop-timeout-ms N      the longest wait for a stop (default 10000)\n"
        "  --quickack on|off        acknowledge every segment at once (TCP_QUICKACK; default off)\n"
        "  --split-reads on|off     dezogif_ng: fetch a cache line as reads of at most 240 bytes (default off)\n"
        "  --help\n"
        "Exit: 0 every step passed; 1 a step failed (or the connect failed); 2 usage error.\n",
        out);
}

// 0 = parsed, 1 = --help, 2 = usage error
int parse_args(int argc, char** argv, Options& o, std::FILE* out) {
    auto bad = [&](const std::string& why) {
        std::fprintf(out, "remote_target_probe: %s\n", why.c_str());
        usage(out);
        return 2;
    };
    bool have_uri = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto need = [&](std::string& v) {
            if (i + 1 >= argc) return false;
            v = argv[++i];
            return true;
        };
        std::string   v;
        unsigned long n = 0;
        if (a == "--help") {
            usage(out);
            return 1;
        } else if (a == "--scenario") {
            if (!need(v)) return bad(a + " needs a value");
            o.scenario = v;
        } else if (a == "--program") {
            if (!need(v)) return bad(a + " needs a value");
            o.program = v;
        } else if (a == "--wire-log") {
            if (!need(v)) return bad(a + " needs a value");
            o.wire_log = v;
        } else if (a == "--quickack" || a == "--split-reads") {
            if (!need(v)) return bad(a + " needs a value");
            if (v != "on" && v != "off") return bad(a + " takes on or off: " + v);
            (a == "--quickack" ? o.quickack : o.split_reads) = v == "on";
        } else if (a == "--work-dir") {
            if (!need(v)) return bad(a + " needs a value");
            o.work_dir = v;
        } else if (a == "--timeout-ms" || a == "--connect-timeout-ms" || a == "--stop-timeout-ms") {
            if (!need(v)) return bad(a + " needs a value");
            if (!parse_number(v, 10, 3600000, n) || n == 0) return bad("bad number for " + a + ": " + v);
            (a == "--timeout-ms" ? o.timeout_ms : a == "--connect-timeout-ms" ? o.connect_timeout_ms
                                                                              : o.stop_timeout_ms) = static_cast<int>(n);
        } else if (a.size() > 1 && a[0] == '-') {
            return bad("unknown option " + a);
        } else {
            if (have_uri) return bad("more than one address");
            o.uri    = a;
            have_uri = true;
        }
    }
    if (!have_uri) return bad("no address (expected tcp:HOST:PORT)");
    if (o.scenario.empty()) return bad("no --scenario");
    if (o.scenario != "jnext" && o.scenario != "dezogif" && o.scenario != "source" && o.scenario != "dezogif-source")
        return bad("unknown scenario: " + o.scenario);
    if (o.scenario == "source" || o.scenario == "dezogif-source") {
        std::error_code ec;
        if (o.program.empty()) return bad("--scenario " + o.scenario + " needs --program FILE");
        if (!std::filesystem::is_regular_file(o.program, ec)) return bad("--program is not an existing file: " + o.program);
    }
    if (o.scenario == "dezogif") {
        std::error_code ec;
        if (o.work_dir.empty()) return bad("--scenario dezogif needs --work-dir DIR");
        if (!std::filesystem::is_directory(o.work_dir, ec)) return bad("--work-dir is not an existing directory: " + o.work_dir);
    }
    if (!o.wire_log.empty()) {
        std::FILE* f = std::fopen(o.wire_log.c_str(), "w");
        if (!f) return bad("--wire-log cannot be opened for writing: " + o.wire_log);
        o.wire.reset(f, [](std::FILE* x) { std::fclose(x); });
    }
    return 0;
}

std::string hex(unsigned v, int digits = 4) {
    char b[16];
    std::snprintf(b, sizeof b, "%0*X", digits, v);
    return b;
}

/// Remote-supplied text on ONE line: every byte outside printable ASCII becomes `?`.
std::string one_line(const std::string& s) {
    std::string r = s.substr(0, 80);
    for (char& c : r)
        if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7E) c = '?';
    return r;
}

struct StopListener final : dbg::Listener {
    std::vector<dbg::PausedInfo> paused;
    void on_paused(const dbg::PausedInfo& p) override { paused.push_back(p); }
    void on_resumed(dbg::ClientId) override {}
    void on_reset(dbg::ResetKind) override {}
    void on_frame_ended(std::uint32_t) override {}
    void on_subscriptions_changed(dbg::EventKindMask) override {}
    void on_exit_requested(int) override {}
    std::vector<std::string> logs;
    void on_log(dbg::LogLevel, const std::string& t) override { logs.push_back(t); }
};

using Ms = std::chrono::milliseconds;

/// --wire-log: a link that appends one line per frame written and per non-empty read: milliseconds since the probe
/// started, TX or RX, the byte count and, for a TX frame, its 6 header bytes (length, seq, id); for an RX chunk that STARTS a
/// frame its 5 header bytes (length, seq: a reply has no id), and for any other RX chunk the count only. So no payload byte, and
/// no memory content, can reach a log. A read can hold several frames or half of one: RX lines are exact only at window 1.
class WireLogLink final : public ClientLink {
public:
    WireLogLink(std::unique_ptr<ClientLink> inner, std::shared_ptr<std::FILE> f,
                std::function<Clock::time_point()> clock, Clock::time_point t0)
        : in_(std::move(inner)), f_(std::move(f)), clock_(std::move(clock)), t0_(t0) {}
    bool open() override { return in_->open(); }
    void poll(int w) override { in_->poll(w); }
    LinkState state() const override { return in_->state(); }
    std::size_t read(std::uint8_t* b, std::size_t cap) override {
        const std::size_t n = in_->read(b, cap);
        if (n > 0) {
            // Bytes are shown only for a chunk that STARTS a frame (its header); a continuation chunk is payload: counts only.
            const bool starts = hdr_n_ == 0 && rem_ == 0;
            line("RX", b, n, -1, starts ? 5 : 0);
            track(b, n);
        }
        return n;
    }
    bool write(const std::uint8_t* p, std::size_t n) override {
        const double t = stamp();
        const bool ok  = in_->write(p, n);
        if (ok) line("TX", p, n, t, 6);
        return ok;
    }
    void close() override { in_->close(); }
    LinkKind kind() const override { return in_->kind(); }
    std::string describe() const override { return in_->describe(); }
    const std::string& last_error() const override { return in_->last_error(); }

private:
    double stamp() const {
        return std::chrono::duration<double, std::milli>((clock_ ? clock_() : Clock::now()) - t0_).count();
    }
    // Where the frames of the RX stream start: a 4-byte little-endian length, then that many bytes. A length above 1 MiB cannot be
    // a DZRP frame (the largest is 8 KiB): it is used for nothing, the tracker restarts at the next byte.
    void track(const std::uint8_t* p, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i) {
            if (hdr_n_ < 4) {
                len_ |= static_cast<std::uint32_t>(p[i]) << (8 * hdr_n_);
                if (++hdr_n_ == 4) {
                    rem_ = len_ > (1u << 20) ? 0 : len_;
                    if (rem_ == 0) {
                        hdr_n_ = 0;
                        len_   = 0;
                    }
                }
            } else if (--rem_ == 0) {
                hdr_n_ = 0;
                len_   = 0;
            }
        }
    }
    void line(const char* dir, const std::uint8_t* p, std::size_t n, double t, std::size_t show) {
        if (t < 0) t = stamp();
        std::string h;
        char        b[4];
        for (std::size_t i = 0; i < n && i < show; ++i) {
            std::snprintf(b, sizeof b, "%02X ", p[i]);
            h += b;
        }
        if (!h.empty()) h.pop_back();
        std::fprintf(f_.get(), "%10.3f %s %zu%s%s\n", t, dir, n, h.empty() ? "" : " ", h.c_str());
        std::fflush(f_.get());
    }
    std::unique_ptr<ClientLink>        in_;
    std::shared_ptr<std::FILE>         f_;
    std::function<Clock::time_point()> clock_;
    Clock::time_point                  t0_;
    unsigned                           hdr_n_ = 0;   // length bytes of the current RX frame seen (0..3), 4 = in the body
    std::uint32_t                      len_ = 0, rem_ = 0;
};

class Scenario {
public:
    Scenario(const Options& o, const ProbeEnv& env, std::FILE* out, const LinkSpec& spec)
        : o_(o), env_(env), out_(out), spec_(spec) {}

    int run() {
        std::fprintf(out_, "remote_target_probe: %s scenario %s\n", o_.uri.c_str(), o_.scenario.c_str());
        const std::vector<Step> steps = o_.scenario == "dezogif"          ? dezogif_steps()
                                        : o_.scenario == "source"         ? source_steps()
                                        : o_.scenario == "dezogif-source" ? dezogif_source_steps()
                                                                          : jnext_steps();
        bool disconnected = false;
        for (const Step& st : steps) {
            if (run_step(st.name, st.fn)) {
                if (std::string(st.name) == "disconnect") disconnected = true;
                continue;
            }
            // The first failed step ends the scenario (the target's state is unknown); the session is still closed.
            if (std::string(st.name) != "disconnect" && !disconnected && session_)
                run_step("disconnect", [&](std::string& d) { return s_disconnect(d); });
            break;
        }
        std::fprintf(out_, "remote_target_probe: scenario %s: %d steps, %d failed\n", o_.scenario.c_str(), steps_, failed_);
        print_timing();
        return failed_ == 0 ? 0 : 1;
    }

private:
    struct Step {
        const char*                       name;
        std::function<bool(std::string&)> fn;
    };

    std::vector<Step> jnext_steps() {
        return {
            {"connect", [&](std::string& d) { return s_connect(d); }},
            {"capabilities", [&](std::string& d) { return s_capabilities(d); }},
            {"paused-at-connect", [&](std::string& d) { return s_paused(d); }},
            {"slots", [&](std::string& d) { return s_slots(d); }},
            {"load", [&](std::string& d) { return s_load(d); }},
            {"breakpoint", [&](std::string& d) { return s_breakpoint(d); }},
            {"step-into-call", [&](std::string& d) { return s_step_into_call(d); }},
            {"step-into", [&](std::string& d) { return s_step_into(d); }},
            {"step-out", [&](std::string& d) { return s_step_out(d); }},
            {"step-into-jr", [&](std::string& d) { return s_step_into_jr(d); }},
            {"step-over", [&](std::string& d) { return s_step_over(d); }},
            {"run-to-cursor", [&](std::string& d) { return s_run_to(d); }},
            {"condition", [&](std::string& d) { return s_condition(d); }},
            {"watchpoint", [&](std::string& d) { return s_watchpoint(d); }},
            {"run-pause", [&](std::string& d) { return s_run_pause(d); }},
            {"disconnect", [&](std::string& d) { return s_disconnect(d); }},
            {"resumed-after-disconnect", [&](std::string& d) { return s_resumed(d); }},
        };
    }

    // ==== scenario source ==============================================================================
    // The program is z88dk's master/sccz80-cvars (test/fixtures/z88dk/src/vars.c), stopped at its NEX entry: main calls sum(0, -5, &lp,
    // 'x') for the first time. Every expected value is the program's own (the C source, the map): the first call has i = 0, g_int = -5,
    // c = 'x', so t = 0 - 5 + 120 + 7 = 122 and acc = 345; main's `big` is 100000.
    std::vector<Step> source_steps() {
        return {
            {"connect", [&](std::string& d) { return s_connect(d); }},
            {"sidecars", [&](std::string& d) { return c_sidecars(d); }},
            {"line-bp", [&](std::string& d) { return c_line_bp(d); }},
            {"run-to-line", [&](std::string& d) { return c_run_to_line(d); }},
            {"call-stack", [&](std::string& d) { return c_call_stack(d); }},
            {"c-frames", [&](std::string& d) { return c_c_frames(d); }},
            {"c-locals", [&](std::string& d) { return c_c_locals(d); }},
            {"c-global", [&](std::string& d) { return c_c_global(d); }},
            {"c-write", [&](std::string& d) { return c_c_write(d); }},
            {"step-out", [&](std::string& d) { return c_step_out(d); }},
            {"source-step", [&](std::string& d) { return c_source_step(d); }},
            {"disconnect", [&](std::string& d) { return s_disconnect(d); }},
        };
    }

    std::string c_value(size_t frame, const char* name) const {
        const auto r = remote_->read_c_value(frame, name);
        return r.ok ? r.value : "!" + r.why;
    }

    bool c_sidecars(std::string& d) {
        const auto r = remote_->load_program_sidecars(o_.program);
        if (r.sources <= 0 || remote_->source_map_status().state != Debugger::SourceMapStatus::State::Attached) {
            d = "sidecars: " + std::to_string(r.sources) + " source ranges, " + one_line(r.problem);
            return false;
        }
        // The identity was VERIFIED against the target: the same map loaded by hand judges it and says so in its note (a map attached
        // unchecked says "not checked"). The program's own file names what the note must say it matches.
        std::filesystem::path map = o_.program;
        map.replace_extension(".map");
        const auto m = remote_->load_source_map(map.string(), false, false, false);
        const std::string want = "matches '" + std::filesystem::path(o_.program).filename().string() + "'";
        if (m.count <= 0 || m.identity_note.find(want) == std::string::npos) {
            d = "the map is attached but the target's build was not verified: " + one_line(m.error.empty() ? m.identity_note : m.error);
            return false;
        }
        d = std::to_string(r.sources) + " source ranges, " + std::to_string(r.symbols) + " symbols, attached";
        return true;
    }

    bool c_line_bp(std::string& d) {
        dbg::Subscription like;
        like.kind = EventKind::Execute;
        const auto g = remote_->subscribe_source_line(cid_, "vars.c:41", like);
        if (!g) {
            d = "subscribe_source_line refused (result " + std::to_string(static_cast<int>(g.status)) + ")";
            return false;
        }
        line_group_ = g.value;
        d = "vars.c:41";
        return true;
    }

    bool c_run_to_line(std::string& d) {
        if (!verb([&] { return remote_->run(cid_); }, d) || !landed(0x8D3E, d)) return false;
        d = "PC 8D3E (vars.c:41)";
        return true;
    }

    bool c_call_stack(std::string& d) {
        const auto& f = remote_->call_stack();   // oldest first
        struct Want { std::uint16_t caller, target, sp; };
        static const Want want[2] = {{0x8032, 0x8D54, 0xFF56}, {0x8DD6, 0x8CB9, 0xFF33}};
        if (f.size() != 2) {
            d = std::to_string(f.size()) + " frames, want 2";
            return false;
        }
        for (int i = 0; i < 2; ++i)
            if (f[static_cast<size_t>(i)].caller_pc != want[i].caller || f[static_cast<size_t>(i)].target_pc != want[i].target ||
                f[static_cast<size_t>(i)].sp_at_call != want[i].sp || !f[static_cast<size_t>(i)].reconstructed) {
                d = "frame " + std::to_string(i) + ": CALL " + hex(f[static_cast<size_t>(i)].caller_pc) + "->" + hex(f[static_cast<size_t>(i)].target_pc) +
                    " @" + hex(f[static_cast<size_t>(i)].sp_at_call);
                return false;
            }
        d = "CALL 8032->8D54 @FF56, CALL 8DD6->8CB9 @FF33";
        return true;
    }

    bool c_c_frames(std::string& d) {
        const auto f = remote_->c_frames();
        if (f.size() < 2 || f[0].fp != 0xFF31 || f[1].fp != 0xFF54 || !f[1].line || f[1].line->line != 56) {
            d = std::to_string(f.size()) + " C frames" + (f.size() >= 2 ? ", fp " + hex(f[0].fp) + " / " + hex(f[1].fp) : "");
            return false;
        }
        d = "sum fp FF31, main fp FF54 at line 56";
        return true;
    }

    bool c_c_locals(std::string& d) {
        const std::string t = c_value(0, "t"), acc = c_value(0, "acc"), b = c_value(0, "b"), k = c_value(0, "k");
        if (t != "122" || acc != "345" || b != "-5" || k != "120 'x'") {
            d = "t " + t + " acc " + acc + " b " + b + " k " + k;
            return false;
        }
        d = "t 122, acc 345, b -5, k 120 'x'";
        return true;
    }

    bool c_c_global(std::string& d) {
        const std::string g = c_value(0, "g_int"), big = c_value(1, "big");
        if (g != "-5" || big != "100000") {
            d = "g_int " + g + " big " + big;
            return false;
        }
        d = "g_int -5, main's big 100000";
        return true;
    }

    bool c_c_write(std::string& d) {
        dbg::CNewValue nv;
        nv.text = "7";
        const auto w = remote_->write_c_value(cid_, 0, "t", nv);
        if (!w.ok() || c_value(0, "t") != "7") {
            d = "write refused or not read back: " + one_line(w.why) + " now " + c_value(0, "t");
            return false;
        }
        d = "t = 7, read back";
        return true;
    }

    bool c_step_out(std::string& d) {
        if (!verb([&] { return remote_->step_out(cid_); }, d) || !landed(0x8DD9, d)) return false;
        if (remote_->registers().SP != 0xFF35) {
            d = "SP " + hex(remote_->registers().SP) + ", want FF35";
            return false;
        }
        d = "PC 8DD9 (after CALL 8DD6), SP FF35";
        return true;
    }

    bool c_source_step(std::string& d) {
        if (!verb([&] { return remote_->source_step(cid_, Debugger::SourceStep::Over); }, d)) return false;
        const std::uint16_t pc = remote_->registers().PC;
        if (pc != kSourceOverLanding) {
            d = "PC " + hex(pc) + ", want " + hex(kSourceOverLanding);
            return false;
        }
        d = "PC " + hex(pc) + visible_ms();
        return true;
    }

    // ==== scenario dezogif-source ====================================================================
    // The `source` scenario's program (z88dk's master/sccz80-cvars) UPLOADED to a dezogif_ng stub that is stopped with no program, then the
    // steps of `source` and the rest of what a C session does on a stop. Expected values: vars.c, the map, the NEX header, and the REFERENCE
    // machine's own local source step from the same stops (remote_target_test pins every landing below against it).
    //
    // The raw reads (the read-back of the uploaded banks, CMD_GET_REGISTERS, CMD_GET_TBBLUE_REG) go through the client, past the facade's cache.
    std::vector<Step> dezogif_source_steps() {
        return {
            {"connect", [&](std::string& d) { return z_connect(d); }},
            {"no-debuggee", [&](std::string& d) { return z_no_debuggee(d); }},
            {"upload-program", [&](std::string& d) { return c_upload_program(d); }},
            {"sidecars", [&](std::string& d) { return c_sidecars(d); }},
            {"line-bp", [&](std::string& d) { return c_line_bp(d); }},
            {"run-to-line", [&](std::string& d) { return c_run_to_line(d); }},
            {"call-stack", [&](std::string& d) { return c_call_stack(d); }},
            {"c-frames", [&](std::string& d) { return c_c_frames(d); }},
            {"c-locals", [&](std::string& d) { return c_c_locals(d); }},
            {"c-global", [&](std::string& d) { return c_c_global(d); }},
            {"c-write", [&](std::string& d) { return c_c_write(d); }},
            {"step-out", [&](std::string& d) { return c_step_out(d); }},
            {"source-step", [&](std::string& d) { return c_source_step(d); }},
            {"condition", [&](std::string& d) { return c_condition(d); }},
            {"source-out", [&](std::string& d) { return c_source_out(d); }},
            {"source-into", [&](std::string& d) { return c_source_into(d); }},
            {"refresh", [&](std::string& d) { return c_refresh(d); }},
            {"register-write", [&](std::string& d) { return c_register_write(d); }},
            {"ports-sprites", [&](std::string& d) { return c_ports_sprites(d); }},
            {"disconnect", [&](std::string& d) { return s_disconnect(d); }},
        };
    }

    dbg::GroupId line_group_ = 0;

    /// A raw command through the client: false (and `d`) when it is not answered Ok or the reply has not `want` bytes.
    bool raw(std::uint8_t id, Bytes payload, std::size_t want, Bytes& out, std::string& d) {
        const Reply r = tgt().client().request(id, std::move(payload));
        if (r.status != Status::Ok) {
            d = std::string(command_name(id)) + ": " + status_name(r.status);
            return false;
        }
        if (r.payload.size() != want) {
            d = std::string(command_name(id)) + " answered " + std::to_string(r.payload.size()) + " bytes, want " + std::to_string(want);
            return false;
        }
        out = r.payload;
        return true;
    }
    bool raw_reg(std::uint8_t reg, std::uint8_t& v, std::string& d) {
        Bytes b;
        if (!raw(CMD_GET_TBBLUE_REG, {reg}, 1, b, d)) return false;
        v = b[0];
        return true;
    }

    bool c_upload_program(std::string& d) {
        NexLoader nl;
        if (!nl.load(o_.program)) {
            d = "the NEX does not parse as the upload parses it: " + o_.program;
            return false;
        }
        const NexEntryState es = nl.entry_state();
        const Clock::time_point t0 = Clock::now();
        const UploadOutcome o = upload_program(*remote_, tgt(), o_.program);
        const double up_ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
        if (!o.ok) {
            d = "upload refused: " + one_line(o.error);
            return false;
        }
        if (!o.warnings.empty()) {
            d = std::to_string(o.warnings.size()) + " warnings (want 0): " + one_line(o.warnings[0]);
            return false;
        }
        const auto caps = remote_->capabilities();
        for (Capability c : {Capability::Run, Capability::InstructionStep, Capability::RunToCursor})
            if (!caps.has(c) || !remote_->why_unavailable(c).empty()) {
                d = "Run, InstructionStep or RunToCursor is not available after the upload";
                return false;
            }
        const Z80Registers r = remote_->registers();
        if (!remote_->register_validity().valid(dbg::RegisterValidity::Field::Core) || r.PC != es.regs.pc || r.SP != es.regs.sp) {
            d = "entry registers PC " + hex(r.PC) + " SP " + hex(r.SP) + ", want PC " + hex(es.regs.pc) + " SP " + hex(es.regs.sp);
            return false;
        }
        const auto slots = remote_->mmu_slots();
        for (int i = 0; i < 8; ++i)
            if (slots[static_cast<std::size_t>(i)].nr_page != es.slot_pages[static_cast<std::size_t>(i)]) {
                d = "slot " + std::to_string(i) + " is page " + hex(slots[static_cast<std::size_t>(i)].nr_page, 2) + ", want " +
                    hex(es.slot_pages[static_cast<std::size_t>(i)], 2);
                return false;
            }
        // Every 8K page of every bank the NEX loads that the uploaded slots map, read back through the RAW client (256 bytes a
        // request, past the facade's cache) and compared with the file. The two bytes below SP are the entry PC the upload pushed.
        std::size_t checked = 0, banks = 0;
        std::string skipped;
        for (int bank = 0; bank < 112; ++bank) {
            const std::uint8_t* data = nl.bank_data(bank);
            if (!data) continue;
            ++banks;
            for (int half = 0; half < 2; ++half) {
                const int page = bank * 2 + half;
                int slot = -1;
                for (int s2 = 0; s2 < 8; ++s2)
                    if (es.slot_pages[static_cast<std::size_t>(s2)] == page) slot = s2;
                if (slot < 0) {
                    skipped += (skipped.empty() ? "" : ", ") + std::string("page ") + std::to_string(page);
                    continue;
                }
                for (unsigned off = 0; off < 0x2000; off += 256) {
                    const std::uint16_t addr = static_cast<std::uint16_t>(slot * 0x2000 + off);
                    Bytes got;
                    if (!raw(CMD_READ_MEM, {0, static_cast<std::uint8_t>(addr), static_cast<std::uint8_t>(addr >> 8), 0, 1}, 256, got, d))
                        return false;
                    for (unsigned i = 0; i < 256; ++i) {
                        const std::uint16_t a = static_cast<std::uint16_t>(addr + i);
                        if (a == static_cast<std::uint16_t>(es.regs.sp - 2) || a == static_cast<std::uint16_t>(es.regs.sp - 1)) continue;
                        const std::uint8_t want = data[half * 0x2000 + off + i];
                        if (got[i] != want) {
                            d = "bank " + std::to_string(bank) + " read back differs at " + hex(a) + ": " + hex(got[i], 2) + ", the NEX has " + hex(want, 2);
                            return false;
                        }
                    }
                }
                checked += 0x2000;
            }
        }
        if (banks == 0 || checked == 0) {
            d = "no loaded bank is mapped by the uploaded slots";
            return false;
        }
        char b[200];
        std::snprintf(b, sizeof b, "%zu pages, %zu bytes of %zu bank(s) read back equal (RAW CMD_READ_MEM), upload %.1f ms (%.1f KB/s)", o.pages, checked, banks,
                      up_ms, up_ms > 0 ? static_cast<double>(o.pages) * 8.0 / (up_ms / 1000.0) : 0.0);
        d = std::string(b) + ", PC " + hex(r.PC) + " SP " + hex(r.SP) + (skipped.empty() ? "" : ", not mapped, skipped: " + skipped);
        return true;
    }

    std::uint32_t evals_c_ = 0;

    bool c_condition(std::string& d) {
        if (line_group_ != 0) remote_->unsubscribe_group(cid_, line_group_);
        line_group_ = 0;
        // The condition is true on the SECOND evaluation: the third call of sum (the first stop was call 1, already passed). A condition that
        // was ignored stops on the second call with one evaluation.
        evals_c_ = 0;
        dbg::Subscription like;
        like.kind      = EventKind::Execute;
        like.condition = [this](const dbg::Event&, const Debugger&) { return ++evals_c_ == 2; };
        const auto g = remote_->subscribe_source_line(cid_, "vars.c:41", like);
        if (!g) {
            d = "subscribe_source_line refused (result " + std::to_string(static_cast<int>(g.status)) + ")";
            return false;
        }
        line_group_ = g.value;
        const std::size_t before = lis_.paused.size();
        if (!verb([&] { return remote_->run(cid_); }, d)) return false;
        remote_->unsubscribe_group(cid_, line_group_);
        line_group_ = 0;
        if (lis_.paused.size() != before + 1) {
            d = std::to_string(lis_.paused.size() - before) + " stops, want 1";
            return false;
        }
        if (!stop_kind(PauseReason::Kind::Breakpoint, d) || !landed(0x8D3E, d)) return false;
        const std::string t = c_value(0, "t");
        if (t != "124" || evals_c_ != 2) {
            d = "t " + t + " (want 124), " + std::to_string(evals_c_) + " evaluations (want 2)";
            return false;
        }
        d = "one stop at 8D3E (vars.c:41), t 124 (the third call), 2 evaluations";
        return true;
    }

    bool c_source_out(std::string& d) {
        if (!verb([&] { return remote_->source_step(cid_, Debugger::SourceStep::Out); }, d)) return false;
        const std::uint16_t pc = remote_->registers().PC;
        if (pc != kSourceOutLanding) {
            d = "PC " + hex(pc) + ", want " + hex(kSourceOutLanding);
            return false;
        }
        d = "PC " + hex(pc) + visible_ms();
        return true;
    }

    bool c_source_into(std::string& d) {
        std::string path, into_times;
        for (std::size_t i = 0; i < sizeof kSourceIntoLandings / sizeof kSourceIntoLandings[0]; ++i) {
            if (!verb([&] { return remote_->source_step(cid_, Debugger::SourceStep::Into); }, d)) return false;
            const std::uint16_t pc = remote_->registers().PC;
            path += (path.empty() ? "" : " -> ") + hex(pc);
            into_times += (into_times.empty() ? "" : "; ") + visible_ms().substr(2);
            if (pc != kSourceIntoLandings[i]) {
                d = "PC " + hex(pc) + " at Into " + std::to_string(i + 1) + ", want " + hex(kSourceIntoLandings[i]);
                return false;
            }
        }
        const auto* loc = remote_->source_location(remote_->registers().PC);
        if (!loc || loc->line != kSourceIntoLine) {
            d = "the last landing is not at vars.c:" + std::to_string(kSourceIntoLine) + " (" + (loc ? std::to_string(loc->line) : std::string("no line")) + ")";
            return false;
        }
        d = "PC " + path + " (vars.c:" + std::to_string(kSourceIntoLine) + ", inside sum), " + into_times;
        return true;
    }

    bool c_refresh(std::string& d) {
        auto since = [](const Clock::time_point& a) { return std::chrono::duration<double, std::milli>(Clock::now() - a).count(); };
        const Clock::time_point ta = Clock::now();
        if (!verb([&] { return remote_->step_into(cid_); }, d) || !landed(kRefreshLanding, d)) return false;
        const double a_ms = since(ta);
        // What a debugger window reads on a stop: the registers, the disassembly and stack views, the slots, the call stack, the C frames.
        const Clock::time_point tb = Clock::now();
        const Z80Registers r = remote_->registers();
        Bytes code(0x50), stack(0x20);
        const auto c1 = remote_->peek(MemSpace::cpu(), static_cast<std::uint16_t>(r.PC - 0x10), code.size(), code.data());
        const auto c2 = remote_->peek(MemSpace::cpu(), r.SP, stack.size(), stack.data());
        const auto slots = remote_->mmu_slots();
        const std::size_t frames = remote_->call_stack().size();
        const std::size_t cframes = remote_->c_frames().size();
        const double b_ms = since(tb);
        if (c1.status != Result::Ok || c1.value != code.size() || c2.status != Result::Ok || c2.value != stack.size() || slots.size() != 8 ||
            frames == 0 || cframes == 0) {
            d = "a window read failed (code " + std::to_string(static_cast<int>(c1.status)) + ", stack " + std::to_string(static_cast<int>(c2.status)) +
                ", " + std::to_string(frames) + " call-stack frames, " + std::to_string(cframes) + " C frames)";
            return false;
        }
        const Clock::time_point tc = Clock::now();
        int nr0 = -1;
        unsigned nr_count = 0;
        for (unsigned reg = 0; reg < 256; ++reg) {
            const int v = remote_->nextreg_peek(static_cast<std::uint8_t>(reg));
            ++nr_count;
            if (reg == 0) nr0 = v;
            if (lost()) {
                d = "the link was lost reading the NextREG panel at NR " + hex(reg, 2);
                return false;
            }
        }
        const double c_ms = since(tc);
        std::uint8_t raw0 = 0;
        if (!raw_reg(0x00, raw0, d)) return false;
        if (nr0 != raw0) {
            d = "NR 0x00 through the facade " + hex(static_cast<unsigned>(nr0), 2) + ", raw " + hex(raw0, 2);
            return false;
        }
        char b[160];
        std::snprintf(b, sizeof b, "PC %s, step %.1f ms, window reads %.1f ms, NextREG panel (%u) %.1f ms", hex(r.PC).c_str(), a_ms, b_ms, nr_count, c_ms);
        d = b;
        return true;
    }

    bool c_register_write(std::string& d) {
        auto de2 = [&](std::uint16_t& v) {
            Bytes b;
            if (!raw(CMD_GET_REGISTERS, {}, 29 + 8, b, d)) return false;
            v = static_cast<std::uint16_t>(b[20] | (b[21] << 8));
            return true;
        };
        std::uint16_t saved = 0, now2 = 0;
        if (!de2(saved)) return false;
        const std::uint16_t value = static_cast<std::uint16_t>(saved ^ 0xA5A5);
        if (remote_->set_register(cid_, RegId::DE2, value) != Result::Ok || !de2(now2)) {
            d = d.empty() ? "set_register refused" : d;
            return false;
        }
        if (now2 != value) {
            d = "DE' " + hex(now2) + " after the write, want " + hex(value);
            return false;
        }
        std::uint16_t back = 0;
        const Result rr = remote_->set_register(cid_, RegId::DE2, saved);
        if (rr != Result::Ok || !de2(back) || back != saved) {
            d = "DE' not restored: " + hex(back) + ", want " + hex(saved);
            return false;
        }
        d = "DE' " + hex(saved) + " -> " + hex(value) + " read back by a raw CMD_GET_REGISTERS, restored";
        return true;
    }

    bool c_ports_sprites(std::string& d) {
        if (remote_->port_out(cid_, 0x243B, 0x0F) != Result::Ok) {
            d = "port_out(0x243B) refused";
            return false;
        }
        const auto v = remote_->port_in(cid_, 0x253B);
        std::uint8_t w = 0;
        if (!v) {
            d = "port_in(0x253B) refused (result " + std::to_string(static_cast<int>(v.status)) + ")";
            return false;
        }
        if (!raw_reg(0x0F, w, d)) return false;
        if (v.value != w) {
            d = "port 0x253B after selecting NR 0x0F reads " + hex(v.value, 2) + ", CMD_GET_TBBLUE_REG reads " + hex(w, 2);
            return false;
        }
        const dbg::ClipWindow clip = remote_->sprite_clip();
        if (clip.x1 > clip.x2 || clip.y1 > clip.y2) {
            d = "the sprite clip window is malformed: " + std::to_string(clip.x1) + "," + std::to_string(clip.x2) + "," + std::to_string(clip.y1) + "," +
                std::to_string(clip.y2);
            return false;
        }
        int identity = 0;
        for (unsigned i = 0; i < 256; ++i) {
            const auto p = remote_->sprite_palette_rgb333(0, static_cast<std::uint8_t>(i));
            if (!p || p.value > 0x1FF) {
                d = "sprite palette entry " + std::to_string(i) + " refused or above 9 bits";
                return false;
            }
            if (p.value == static_cast<std::uint16_t>((i << 1) | (((i >> 1) | i) & 1))) ++identity;
        }
        if (lost()) {
            d = "the link was lost";
            return false;
        }
        d = "port 0x253B after NR 0x0F = " + hex(v.value, 2) + " (= CMD_GET_TBBLUE_REG), clip " + std::to_string(clip.x1) + "," + std::to_string(clip.x2) + "," +
            std::to_string(clip.y1) + "," + std::to_string(clip.y2) + ", 256 palette entries, " + std::to_string(identity) + " of them the reset (identity) value";
        return true;
    }

    std::vector<Step> dezogif_steps() {
        return {
            {"connect", [&](std::string& d) { return z_connect(d); }},
            {"no-debuggee", [&](std::string& d) { return z_no_debuggee(d); }},
            {"slots-at-connect", [&](std::string& d) { return z_slots(d); }},
            {"upload", [&](std::string& d) { return z_upload(d); }},
            {"breakpoint", [&](std::string& d) { return z_breakpoint(d); }},
            {"continue-from-breakpoint", [&](std::string& d) { return z_continue(d); }},
            {"step-into-call", [&](std::string& d) { return z_step_into_call(d); }},
            {"step-into", [&](std::string& d) { return z_step_into(d); }},
            {"step-out", [&](std::string& d) { return z_step_out(d); }},
            {"step-into-jr", [&](std::string& d) { return z_step_into_jr(d); }},
            {"step-over-onto-breakpoint", [&](std::string& d) { return z_step_over_onto_bp(d); }},
            {"step-over-call", [&](std::string& d) { return z_step_over_call(d); }},
            {"run-to-cursor", [&](std::string& d) { return z_run_to(d); }},
            {"edit-while-running", [&](std::string& d) { return z_edit_while_running(d); }},
            {"pause-running", [&](std::string& d) { return z_pause_running(d); }},
            {"gate-unsupported", [&](std::string& d) { return z_gate_unsupported(d); }},
            {"gate-running", [&](std::string& d) { return z_gate_running(d); }},
            {"disconnect", [&](std::string& d) { return s_disconnect(d); }},
            {"reconnect", [&](std::string& d) { return z_reconnect(d); }},
        };
    }

    const Options&  o_;
    const ProbeEnv& env_;
    std::FILE*      out_;
    LinkSpec        spec_;

    std::unique_ptr<RemoteSession> session_;
    std::unique_ptr<Debugger>      remote_;
    StopListener                   lis_;
    dbg::ClientId                  cid_ = 0;

    int steps_ = 0, failed_ = 0;
    std::vector<double> step_ms_;
    std::string         slowest_;
    double              slowest_ms_ = 0;
    double              stop_wait_max_ms_ = 0;
    // between steps
    std::uint8_t pair_[2]      = {0, 0};   // (A, B) read at the end of the run-pause step
    dbg::EventId bp_id_        = 0;
    int          evals_        = 0;

    Clock::time_point now() const { return env_.base.clock ? env_.base.clock() : Clock::now(); }
    Clock::time_point wire_t0_ = env_.base.clock ? env_.base.clock() : Clock::now();   // one origin for the whole run, reconnects included (a fake clock is read by the link itself)

    bool run_step(const char* name, const std::function<bool(std::string&)>& fn) {
        std::string detail;
        const auto  t0 = Clock::now();
        const bool  ok = fn(detail);
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
        ++steps_;
        if (ok) {
            std::fprintf(out_, "RTP %s ok  %.1f ms  %s\n", name, ms, detail.c_str());
            // resumed-after-disconnect waits 50 ms on purpose, so it says nothing about a round trip
            if (std::string(name) != "resumed-after-disconnect") step_ms_.push_back(ms);
            if (ms > slowest_ms_ && std::string(name) != "resumed-after-disconnect") {
                slowest_ms_ = ms;
                slowest_    = name;
            }
            if (env_.after_step) env_.after_step(name);
        } else {
            ++failed_;
            std::fprintf(out_, "RTP %s FAILED  %s\n", name, detail.c_str());
        }
        return ok;
    }

    void print_timing() {
        if (step_ms_.empty()) return;
        std::vector<double> s = step_ms_;
        std::sort(s.begin(), s.end());
        std::fprintf(out_, "remote_target_probe: timing: median step %.1f ms, slowest step %s %.1f ms, longest stop wait %.1f ms (steps without resumed-after-disconnect, which waits 50 ms)\n",
                     s[s.size() / 2], slowest_.c_str(), slowest_ms_, stop_wait_max_ms_);
    }

    // -- the loop every wait runs ----------------------------------------------------------------

    void turn() {
        if (remote_) remote_->pump(PumpBudget{});
        if (session_) session_->tick();
        if (env_.wait_hook) env_.wait_hook();
        else std::this_thread::sleep_for(Ms(1));
    }

    bool lost() const { return session_ && session_->state() == RemoteSession::State::Lost; }

    template <class F>
    bool wait_until(F&& cond, int ms) {
        const auto deadline = now() + Ms(ms);
        for (;;) {
            turn();
            if (cond()) return true;
            if (lost() || now() >= deadline) return false;
        }
    }

    // -- sessions ---------------------------------------------------------------------------------

    bool open_session(std::unique_ptr<RemoteSession>& s, std::string& why) {
        RemoteSettings st;
        st.spec             = spec_;
        st.connect_timeout  = Ms(o_.connect_timeout_ms);
        st.response_timeout = Ms(o_.timeout_ms);
        st.ack_every_segment = o_.quickack;
        st.split_reads       = o_.split_reads;
        RemoteSeams seams;
        seams.session_token = env_.base.session_token;
        seams.clock         = env_.base.clock;
        if (env_.make_link || o_.wire) {
            auto mk    = env_.make_link;
            auto wire  = o_.wire;
            auto clock = env_.base.clock;
            const Clock::time_point t0 = wire_t0_;
            seams.link = [mk, wire, clock, t0](const LinkSpec& sp, const TcpLinkOptions& to) {
                std::unique_ptr<ClientLink> l = mk ? mk(sp) : std::unique_ptr<ClientLink>(new TcpLink(sp.host, sp.port, to));
                if (wire) l.reset(new WireLogLink(std::move(l), wire, clock, t0));
                return l;
            };
        }
        s = std::make_unique<RemoteSession>(st, env_.wait_hook, seams);
        if (!s->start()) {
            why = "connect failed: " + one_line(s->error());
            return false;
        }
        const auto deadline = now() + Ms(o_.connect_timeout_ms + 2 * o_.timeout_ms + 500);
        for (;;) {
            const RemoteSession::State st2 = s->tick();
            if (st2 == RemoteSession::State::Ready) return true;
            if (st2 == RemoteSession::State::Failed || st2 == RemoteSession::State::Lost) {
                why = "connect failed: " + one_line(s->error());
                return false;
            }
            if (now() >= deadline) {
                why = "connect failed: no session within " + std::to_string(o_.connect_timeout_ms + 2 * o_.timeout_ms + 500) + " ms";
                return false;
            }
            if (env_.wait_hook) env_.wait_hook();
            else std::this_thread::sleep_for(Ms(1));
        }
    }

    /// The identity every session of the scenario must show; empty = fine.
    std::string identity_problem(RemoteSession& s) const {
        const RemoteInfo& ri = s.target()->client().remote();
        if (o_.scenario == "dezogif" || o_.scenario == "dezogif-source") {
            if (ri.name != "dezogif v2.2.1") return "remote is \"" + one_line(ri.name) + "\", expected \"dezogif v2.2.1\"";
            if (ri.version[0] != 2 || ri.version[1] != 1 || ri.version[2] != 0)
                return "DZRP " + std::to_string(ri.version[0]) + "." + std::to_string(ri.version[1]) + "." +
                       std::to_string(ri.version[2]) + ", expected 2.1.0";
            if (s.target()->client().profile() != Profile::DezogifNg) return "profile is not dezogif_ng";
            return {};
        }
        const std::string want = std::string("jnext v") + JNEXT_VERSION_STRING;
        if (ri.name != want) return "remote is \"" + one_line(ri.name) + "\", expected \"" + want + "\"";
        if (ri.version[0] != 2 || ri.version[1] != 2 || ri.version[2] != 0)
            return "DZRP " + std::to_string(ri.version[0]) + "." + std::to_string(ri.version[1]) + "." +
                   std::to_string(ri.version[2]) + ", expected 2.2.0";
        if (s.target()->client().profile() != Profile::Jnext) return "profile is not jnext";
        return {};
    }

    void build_facade() {
        remote_ = std::make_unique<Debugger>(*session_->target());
        remote_->add_service(*session_->target());
        dbg::ClientInfo ci;
        ci.name = "remote_target_probe";
        ci.kind = dbg::ClientKind::CommandLine;
        cid_    = remote_->attach(ci).value;
        remote_->set_listener(cid_, &lis_);
        remote_->pump(PumpBudget{});   // primes the edge detector on the paused target
    }

    // -- small helpers ----------------------------------------------------------------------------

    bool peek(std::uint16_t addr, std::size_t n, Bytes& out) const {
        out.assign(n, 0);
        const auto r = remote_->peek(MemSpace::cpu(), addr, n, out.data());
        return r.status == Result::Ok && r.value == n;
    }
    bool read_pair(std::uint8_t (&p)[2]) const {
        Bytes b;
        if (!peek(0x9000, 2, b)) return false;
        p[0] = b[0];
        p[1] = b[1];
        return true;
    }
    int byte_at(std::uint16_t addr) const {
        Bytes b;
        return peek(addr, 1, b) ? b[0] : -1;
    }

    /// One verb, then the stop it ends in: false with `d` set when the verb is refused or no stop comes.
    double last_verb_ms_ = 0;   ///< the whole of the last verb: the call (a source step is synchronous) and the wait for its stop

    /// What a debugger window reads at a stop (the registers, the code under the PC, the stack, the slots, the call stack, the C frames),
    /// as text: "verb V ms + window W ms = T ms", the time a user sees a step take.
    std::string visible_ms() {
        const double v = last_verb_ms_;
        const Clock::time_point tb = Clock::now();
        const Z80Registers r = remote_->registers();
        Bytes code(0x50), stack(0x20);
        (void)remote_->peek(MemSpace::cpu(), static_cast<std::uint16_t>(r.PC - 0x10), code.size(), code.data());
        (void)remote_->peek(MemSpace::cpu(), r.SP, stack.size(), stack.data());
        (void)remote_->mmu_slots();
        (void)remote_->call_stack();
        (void)remote_->c_frames();
        const double w = std::chrono::duration<double, std::milli>(Clock::now() - tb).count();
        char b[96];
        std::snprintf(b, sizeof b, ", verb %.1f ms + window %.1f ms = %.1f ms", v, w, v + w);
        return b;
    }

    bool verb(const std::function<Result()>& call, std::string& d) {
        const std::size_t n0 = lis_.paused.size();
        const auto tv        = Clock::now();
        const Result r       = call();
        if (r != Result::Ok) {
            d = "the verb was refused (result " + std::to_string(static_cast<int>(r)) + ")";
            return false;
        }
        const auto t0 = Clock::now();
        const bool got = wait_until([&] { return lis_.paused.size() > n0; }, o_.stop_timeout_ms);
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
        stop_wait_max_ms_ = std::max(stop_wait_max_ms_, ms);
        last_verb_ms_     = std::chrono::duration<double, std::milli>(Clock::now() - tv).count();
        if (!got) {
            d = lost() ? "the link was lost before the stop: " + one_line(session_->error())
                       : "no stop within " + std::to_string(o_.stop_timeout_ms) + " ms";
            return false;
        }
        return true;
    }

    bool landed(std::uint16_t pc, std::string& d) const {
        const std::uint16_t got = remote_->registers().PC;
        if (got != pc) {
            d = "PC " + hex(got) + ", want " + hex(pc);
            return false;
        }
        return true;
    }

    bool stop_kind(PauseReason::Kind k, std::string& d) const {
        const auto& r = lis_.paused.back().reason;
        if (r.kind != k) {
            d = "stop reason " + std::to_string(static_cast<int>(r.kind)) + ", want " + std::to_string(static_cast<int>(k)) +
                " (by client " + std::to_string(r.by) + ", this one is " + std::to_string(cid_) + "; event " +
                std::to_string(r.id) + ", " + std::to_string(lis_.paused.back().matched.size()) + " matched, text \"" +
                one_line(r.text) + "\", PC " + hex(lis_.paused.back().pc) + ")";
            return false;
        }
        return true;
    }

    static dbg::Subscription exec_sub(std::uint16_t addr) {
        dbg::Subscription s;
        s.kind      = EventKind::Execute;
        s.filter.lo = s.filter.hi = addr;
        return s;
    }

    // -- the steps ---------------------------------------------------------------------------------

    bool s_connect(std::string& d) {
        if (!open_session(session_, d)) {
            session_.reset();   // nothing to close
            return false;
        }
        const std::string why = identity_problem(*session_);
        build_facade();
        if (!why.empty()) {
            d = why;
            return false;
        }
        if (remote_->target_info().kind != dbg::TargetKind::Remote) {
            d = "the facade does not report a remote target";
            return false;
        }
        const RemoteInfo& ri = session_->target()->client().remote();
        d = "\"" + one_line(ri.name) + "\" DZRP 2.2.0 profile jnext";
        return true;
    }

    bool s_capabilities(std::string& d) {
        static const std::pair<Capability, const char*> need[] = {
            {Capability::Run, "Run"}, {Capability::Pause, "Pause"}, {Capability::ExecuteBreakpoints, "ExecuteBreakpoints"},
            {Capability::Watchpoints, "Watchpoints"}, {Capability::InstructionStep, "InstructionStep"},
            {Capability::RunToCursor, "RunToCursor"}, {Capability::Memory, "Memory"},
            {Capability::RegisterWrite, "RegisterWrite"}, {Capability::MmuSlots, "MmuSlots"}};
        const auto caps = remote_->capabilities();
        for (const auto& n : need)
            if (!caps.has(n.first)) {
                d = std::string(n.second) + " is absent";
                return false;
            }
        for (Capability c : {Capability::Rewind, Capability::CycleExact}) {
            if (caps.has(c)) {
                d = "a capability a remote cannot serve is present";
                return false;
            }
            if (remote_->why_unavailable(c).empty()) {
                d = "an absent capability has no reason";
                return false;
            }
        }
        const auto v = remote_->register_validity();
        if (!v.valid(dbg::RegisterValidity::Field::Core) || v.valid(dbg::RegisterValidity::Field::IFF1)) {
            d = "register validity: Core must be valid and IFF1 not";
            return false;
        }
        d = "9 present, Rewind and CycleExact absent with reasons, IFF1 invalid";
        return true;
    }

    bool s_paused(std::string& d) {
        if (!remote_->state().paused) {
            d = "the target is running after CMD_INIT";
            return false;
        }
        d = "paused";
        return true;
    }

    bool s_slots(std::string& d) {
        static const std::uint8_t pages[8] = {0xFF, 0xFF, 0x0A, 0x0B, 0x04, 0x05, 0x00, 0x01};
        const auto slots = remote_->mmu_slots();
        for (int i = 0; i < 8; ++i) {
            const auto& s = slots[static_cast<std::size_t>(i)];
            if (s.nr_page != pages[i] || s.is_rom != (i < 2)) {
                d = "slot " + std::to_string(i) + " is page " + hex(s.nr_page, 2) + (s.is_rom ? " (ROM)" : "") +
                    ", want " + hex(pages[i], 2);
                return false;
            }
        }
        d = "0:ROM 1:ROM 2:0A 3:0B 4:04 5:05 6:00 7:01";
        return true;
    }

    bool s_load(std::string& d) {
        const auto w = remote_->poke(cid_, MemSpace::cpu(), 0x8000, kProgram.size(), kProgram.data());
        const std::uint8_t zero[2] = {0, 0};
        const auto z = remote_->poke(cid_, MemSpace::cpu(), 0x9000, 2, zero);
        if (w.status != Result::Ok || w.value != kProgram.size() || z.status != Result::Ok || z.value != 2) {
            d = "poke refused or short (program " + std::to_string(w.value) + "/19, counters " + std::to_string(z.value) + "/2)";
            return false;
        }
        if (remote_->set_register(cid_, RegId::PC, 0x8000) != Result::Ok ||
            remote_->set_register(cid_, RegId::SP, 0xA000) != Result::Ok) {
            d = "set_register refused";
            return false;
        }
        const Z80Registers r = remote_->registers();
        Bytes back;
        if (r.PC != 0x8000 || r.SP != 0xA000 || !peek(0x8000, kProgram.size(), back) || back != kProgram) {
            d = "read back PC " + hex(r.PC) + " SP " + hex(r.SP) + (back == kProgram ? "" : ", program bytes differ");
            return false;
        }
        d = "19 program bytes, PC 8000 SP A000";
        return true;
    }

    bool s_breakpoint(std::string& d) {
        dbg::Subscription s = exec_sub(0x8005);
        s.once              = true;
        const auto e        = remote_->subscribe(cid_, s);
        if (!e) {
            d = "subscribe refused";
            return false;
        }
        bp_id_ = e.value;
        if (!verb([&] { return remote_->run(cid_); }, d)) return false;
        if (!stop_kind(PauseReason::Kind::Breakpoint, d) || !landed(0x8005, d)) return false;
        if (lis_.paused.back().reason.id != bp_id_) {
            d = "the stop names another subscription";
            return false;
        }
        const int a = byte_at(0x9000);
        if (a != 1 || remote_->registers().HL != 0x9000) {
            d = "counter A is " + std::to_string(a) + " (want 1), HL " + hex(remote_->registers().HL) + " (want 9000)";
            return false;
        }
        // `once` disables the entry after its first accepted hit (it stays listed); a live one would stop the
        // Step Over of step-over at this address again, which that step checks by its stop reason.
        for (const auto& i : remote_->subscriptions(false))
            if (i.id == bp_id_ && (i.enabled || i.live)) {
                d = "the once breakpoint is still live after its hit";
                return false;
            }
        d = "stopped at 8005, A=1, the once breakpoint disabled";
        return true;
    }

    bool s_step_into_call(std::string& d) {
        if (!verb([&] { return remote_->step_into(cid_); }, d) || !landed(0x8010, d)) return false;
        Bytes ret;
        if (remote_->registers().SP != 0x9FFE || !peek(0x9FFE, 2, ret) || ret[0] != 0x08 || ret[1] != 0x80) {
            d = "SP " + hex(remote_->registers().SP) + " (want 9FFE) or the return address is not 8008";
            return false;
        }
        d = "PC 8010, SP 9FFE, return address 8008";
        return true;
    }

    bool s_step_into(std::string& d) {
        if (!verb([&] { return remote_->step_into(cid_); }, d) || !landed(0x8011, d)) return false;
        if (remote_->registers().HL != 0x9001) {
            d = "HL " + hex(remote_->registers().HL) + ", want 9001";
            return false;
        }
        d = "PC 8011, HL 9001";
        return true;
    }

    bool s_step_out(std::string& d) {
        if (!verb([&] { return remote_->step_out(cid_); }, d) || !landed(0x8008, d)) return false;
        if (remote_->registers().SP != 0xA000 || byte_at(0x9001) != 1) {
            d = "SP " + hex(remote_->registers().SP) + " (want A000), counter B " + std::to_string(byte_at(0x9001)) + " (want 1)";
            return false;
        }
        d = "PC 8008, SP A000, B=1";
        return true;
    }

    bool s_step_into_jr(std::string& d) {
        if (!verb([&] { return remote_->step_into(cid_); }, d) || !landed(0x8001, d)) return false;
        d = "PC 8001";
        return true;
    }

    bool s_step_over(std::string& d) {
        if (!verb([&] { return remote_->step_over(cid_); }, d) || !landed(0x8004, d) ||
            !stop_kind(PauseReason::Kind::Step, d))
            return false;
        // 8005 is where the once breakpoint of step 6 sat: it must not stop this step again.
        if (!verb([&] { return remote_->step_over(cid_); }, d) || !landed(0x8005, d) ||
            !stop_kind(PauseReason::Kind::Step, d))
            return false;
        if (byte_at(0x9000) != 2) {
            d = "counter A " + std::to_string(byte_at(0x9000)) + ", want 2";
            return false;
        }
        if (!verb([&] { return remote_->step_over(cid_); }, d) || !landed(0x8008, d) ||
            !stop_kind(PauseReason::Kind::Step, d))
            return false;
        if (byte_at(0x9001) != 2 || remote_->registers().SP != 0xA000) {
            d = "after the CALL: counter B " + std::to_string(byte_at(0x9001)) + " (want 2), SP " + hex(remote_->registers().SP) + " (want A000)";
            return false;
        }
        d = "8001 -> 8004 -> 8005 -> over the CALL to 8008, A=2 B=2, SP A000";
        return true;
    }

    bool s_run_to(std::string& d) {
        if (!verb([&] { return remote_->run_to(cid_, 0x8011); }, d)) return false;
        if (!stop_kind(PauseReason::Kind::RunTo, d) || !landed(0x8011, d)) return false;
        if (byte_at(0x9000) != 3) {
            d = "counter A " + std::to_string(byte_at(0x9000)) + ", want 3";
            return false;
        }
        d = "RunTo 8011, A=3";
        return true;
    }

    bool s_condition(std::string& d) {
        evals_ = 0;
        dbg::Subscription s = exec_sub(0x8005);
        s.condition = [this](const dbg::Event&, const Debugger& dbgr) {
            ++evals_;
            Bytes b(1, 0);
            dbgr.peek(MemSpace::cpu(), 0x9000, 1, b.data());
            return b[0] == 6;
        };
        const auto e = remote_->subscribe(cid_, s);
        if (!e) {
            d = "subscribe refused";
            return false;
        }
        const std::size_t before = lis_.paused.size();
        const bool        ran    = verb([&] { return remote_->run(cid_); }, d);
        remote_->unsubscribe(cid_, e.value);
        if (!ran) return false;
        if (lis_.paused.size() != before + 1) {
            d = "the condition produced " + std::to_string(lis_.paused.size() - before) + " stops, want 1";
            return false;
        }
        if (!stop_kind(PauseReason::Kind::Breakpoint, d) || !landed(0x8005, d)) {
            d += " [evaluations " + std::to_string(evals_) + ", A=" + std::to_string(byte_at(0x9000)) + "]";
            return false;
        }
        if (byte_at(0x9000) != 6) {
            d = "stopped with counter A " + std::to_string(byte_at(0x9000)) + ", want 6";
            return false;
        }
        d = "one stop at 8005 with A=6 after " + std::to_string(evals_) + " evaluations";
        return true;
    }

    bool s_watchpoint(std::string& d) {
        const int b0 = byte_at(0x9001);
        dbg::Subscription s;
        s.kind      = EventKind::Mem;
        s.filter.lo = s.filter.hi = 0x9001;
        s.access    = dbg::Access::Write;
        const auto e = remote_->subscribe(cid_, s);
        if (!e) {
            d = "subscribe refused";
            return false;
        }
        const bool ran = verb([&] { return remote_->run(cid_); }, d);
        remote_->unsubscribe(cid_, e.value);
        if (!ran) return false;
        const auto& r = lis_.paused.back().reason;
        if (r.kind != PauseReason::Kind::Watch || r.addr != 0x9001 || r.access != dbg::Access::Write) {
            d = "stop reason " + std::to_string(static_cast<int>(r.kind)) + " at " + hex(r.addr) + ", want a write watch at 9001";
            return false;
        }
        if (!landed(0x8012, d)) return false;
        if (byte_at(0x9001) != ((b0 + 1) & 0xFF)) {
            d = "counter B " + std::to_string(byte_at(0x9001)) + ", want " + std::to_string((b0 + 1) & 0xFF);
            return false;
        }
        d = "write watch 9001 stopped at 8012, B incremented";
        return true;
    }

    bool s_run_pause(std::string& d) {
        // A pair that wrapped to the same values between two stops would read as a stale cache: three tries.
        for (int attempt = 0; attempt < 3; ++attempt) {
            std::uint8_t before[2];
            if (!read_pair(before)) {
                d = "read of the counters refused";
                return false;
            }
            if (remote_->run(cid_) != Result::Ok) {
                d = "run refused";
                return false;
            }
            std::uint8_t first[2], now2[2];
            bool have_first = false;
            const bool moved = wait_until([&] {
                if (!read_pair(now2)) return false;
                if (!have_first) {
                    first[0] = now2[0];
                    first[1] = now2[1];
                    have_first = true;
                    return false;
                }
                return now2[0] != first[0] || now2[1] != first[1];
            }, o_.stop_timeout_ms);
            if (!moved) {
                d = lost() ? "the link was lost while running" : "the counters never changed while the target ran";
                return false;
            }
            if (!verb([&] { return remote_->pause(cid_); }, d)) return false;
            if (!stop_kind(PauseReason::Kind::User, d)) return false;
            if (!read_pair(pair_)) {
                d = "read of the counters refused";
                return false;
            }
            if (pair_[0] != before[0] || pair_[1] != before[1]) {
                d = "ran and paused: counters " + hex(before[0], 2) + "," + hex(before[1], 2) + " -> " + hex(pair_[0], 2) + "," + hex(pair_[1], 2);
                return true;
            }
        }
        d = "the counters read after the pause equal those read before the run, three times (a stale cache)";
        return false;
    }

    bool s_disconnect(std::string& d) {
        if (remote_) {
            remote_->detach(cid_);
            remote_.reset();
        }
        session_.reset();
        d = "facade detached, CMD_CLOSE sent";
        return true;
    }

    bool s_resumed(std::string& d) {
        // The server releases a pause its closed client held: the target runs on its own now. Time to run.
        const auto until = now() + Ms(50);
        while (now() < until) {
            if (env_.wait_hook) env_.wait_hook();
            else std::this_thread::sleep_for(Ms(1));
        }
        for (int attempt = 0; attempt < 6; ++attempt) {
            std::unique_ptr<RemoteSession> s2;
            if (!open_session(s2, d)) return false;
            const std::string why = identity_problem(*s2);
            if (!why.empty()) {
                d = why;
                return false;
            }
            std::uint8_t pair2[2];
            {
                Debugger peeker(*s2->target());
                Bytes    b(2, 0);
                const auto r = peeker.peek(MemSpace::cpu(), 0x9000, 2, b.data());
                if (r.status != Result::Ok || r.value != 2) {
                    d = "read of the counters refused in the second session";
                    return false;
                }
                pair2[0] = b[0];
                pair2[1] = b[1];
            }
            s2.reset();
            if (pair2[0] != pair_[0] || pair2[1] != pair_[1]) {
                d = "the target ran between the sessions (reading " + std::to_string(attempt + 1) + "): counters " + hex(pair_[0], 2) + "," + hex(pair_[1], 2) + " -> " +
                    hex(pair2[0], 2) + "," + hex(pair2[1], 2);
                return true;
            }
            // A running target advances in whole frames, so equal waits can return the counters to the same pair
            // (seen: A3 -> BA -> A3): each look waits a different time.
            const auto again = now() + Ms(50 + 41 * (attempt + 1));
            while (now() < again) {
                if (env_.wait_hook) env_.wait_hook();
                else std::this_thread::sleep_for(Ms(1));
            }
        }
        d = "the target was not resumed after the disconnect: the counters are those of the last stop in six sessions";
        return false;
    }

    // ==== scenario dezogif ===========================================================================
    //
    // A dezogif_ng WiFi stub that is STOPPED when the probe connects (the NMI button was pressed): no
    // debuggee, so the probe uploads one. The program is the same 19 bytes as the jnext scenario's, put in a
    // NEX the probe builds itself (test/nex_writer.h) and uploads with the product's own upload_program, so
    // every address below follows from the Z80 encodings (UM0080) and the NEX header the probe wrote, not
    // from what the stub says. The two counters are at 0x9000 (A) and 0x9001 (B).

    std::string   nex_path_;
    dbg::EventId  bp1_ = 0, bp2_ = 0;
    std::uint16_t pc_gate_ = 0;

    DzrpTarget& tgt() { return *session_->target(); }

    bool settle(int ms) {
        wait_until([] { return false; }, ms);
        return !lost();
    }

    static std::string reg_text(const Z80Registers& r) {
        return "PC " + hex(r.PC) + " SP " + hex(r.SP) + " HL " + hex(r.HL);
    }

    bool z_connect(std::string& d) {
        if (!open_session(session_, d)) {
            session_.reset();
            return false;
        }
        const std::string why = identity_problem(*session_);
        build_facade();
        if (!why.empty()) {
            d = why;
            return false;
        }
        if (remote_->target_info().kind != dbg::TargetKind::Remote) {
            d = "the facade does not report a remote target";
            return false;
        }
        d = "\"dezogif v2.2.1\" DZRP 2.1.0 profile dezogif_ng";
        return true;
    }

    bool z_no_debuggee(std::string& d) {
        static const char* const kNone = "no program loaded: upload one";
        const auto caps = remote_->capabilities();
        for (Capability c : {Capability::Run, Capability::InstructionStep, Capability::RunToCursor}) {
            if (caps.has(c) || remote_->why_unavailable(c) != kNone) {
                d = "a run or step capability is present, or its reason is \"" + one_line(remote_->why_unavailable(c)) + "\"";
                return false;
            }
        }
        for (Capability c : {Capability::Pause, Capability::ExecuteBreakpoints, Capability::RegisterWrite, Capability::Memory,
                             Capability::MmuSlots})
            if (!caps.has(c)) {
                d = "Pause, ExecuteBreakpoints, RegisterWrite, Memory or MmuSlots is absent";
                return false;
            }
        for (Capability c : {Capability::Watchpoints, Capability::PhysicalMemory, Capability::SpriteData, Capability::Rewind,
                             Capability::CycleExact})
            if (caps.has(c) || remote_->why_unavailable(c).empty()) {
                d = "a capability the stub cannot serve is present or has no reason";
                return false;
            }
        if (remote_->register_validity().valid(dbg::RegisterValidity::Field::Core)) {
            d = "register validity has Core before any upload";
            return false;
        }
        if (remote_->run(cid_) != Result::Unsupported) {
            d = "run() is not Unsupported";
            return false;
        }
        d = "Run, InstructionStep, RunToCursor absent (\"no program loaded: upload one\"), Watchpoints, PhysicalMemory, SpriteData, Rewind, CycleExact absent with reasons, no Core, run() Unsupported";
        return true;
    }

    bool slots_are_cmd_init_defaults(Debugger& dbgr, std::string& d) {
        static const std::uint8_t pages[8] = {0xFF, 0xFF, 0x0A, 0x0B, 0x04, 0x05, 0x00, 0x01};
        const auto slots = dbgr.mmu_slots();
        for (int i = 0; i < 8; ++i) {
            const auto& sl = slots[static_cast<std::size_t>(i)];
            if (sl.nr_page != pages[i] || sl.is_rom != (i < 2)) {
                d = "slot " + std::to_string(i) + " is page " + hex(sl.nr_page, 2) + (sl.is_rom ? " (ROM)" : "") + ", want " + hex(pages[i], 2);
                return false;
            }
        }
        return true;
    }

    bool z_slots(std::string& d) {
        if (!slots_are_cmd_init_defaults(*remote_, d)) return false;
        const int nr57 = remote_->nextreg_peek(0x57);
        if (nr57 != 0x01) {
            d = "NR 0x57 reads " + hex(static_cast<unsigned>(nr57), 2) + ", want 01";
            return false;
        }
        d = "0:ROM 1:ROM 2:0A 3:0B 4:04 5:05 6:00 7:01, NR 0x57 = 01";
        return true;
    }

    bool write_nex(std::string& d) {
        nexw::Spec spec;
        spec.version    = "V1.2";
        spec.banks      = {2};
        spec.pc         = 0x8000;
        spec.sp         = 0xA000;
        spec.entry_bank = 0;
        // bank 2 is the only bank: its 16K start at file offset 512 and are 0x8000-0xBFFF
        for (std::size_t i = 0; i < kProgram.size(); ++i) spec.raw.push_back({512 + i, kProgram[i]});
        spec.raw.push_back({512 + 0x1000, 0});
        spec.raw.push_back({512 + 0x1001, 0});
        nex_path_ = (std::filesystem::path(o_.work_dir) / "rtp-dezogif.nex").string();
        if (!nexw::write(nex_path_, spec)) {
            d = "cannot write " + nex_path_;
            return false;
        }
        return true;
    }

    bool z_upload(std::string& d) {
        if (!write_nex(d)) return false;
        const UploadOutcome o = upload_program(*remote_, tgt(), nex_path_);
        if (!o.ok) {
            d = "upload refused: " + one_line(o.error);
            return false;
        }
        if (o.pages != 2 || !o.warnings.empty()) {
            d = std::to_string(o.pages) + " pages (want 2), " + std::to_string(o.warnings.size()) + " warnings (want 0)";
            return false;
        }
        const auto caps = remote_->capabilities();
        for (Capability c : {Capability::Run, Capability::InstructionStep, Capability::RunToCursor})
            if (!caps.has(c) || !remote_->why_unavailable(c).empty()) {
                d = "Run, InstructionStep or RunToCursor is not available after the upload";
                return false;
            }
        if (!remote_->register_validity().valid(dbg::RegisterValidity::Field::Core)) {
            d = "register validity lacks Core after the upload";
            return false;
        }
        const Z80Registers r = remote_->registers();
        if (r.PC != 0x8000 || r.SP != 0xA000 || r.IY != 0x5C3A || r.AF != 0x0044 || r.I != 0x09) {
            d = "entry registers PC " + hex(r.PC) + " SP " + hex(r.SP) + " IY " + hex(r.IY) + " AF " + hex(r.AF) + " I " + hex(r.I, 2) +
                ", want PC 8000 SP A000 IY 5C3A AF 0044 I 09";
            return false;
        }
        std::string sd;
        if (!slots_are_cmd_init_defaults(*remote_, sd)) {
            d = "after the upload: " + sd;
            return false;
        }
        Bytes prog, ctr, ret;
        if (!peek(0x8000, kProgram.size(), prog) || prog != kProgram) {
            d = "the program bytes read back differ";
            return false;
        }
        if (!peek(0x9000, 2, ctr) || ctr[0] != 0 || ctr[1] != 0) {
            d = "the counters are not 00 00";
            return false;
        }
        if (!peek(0x9FFE, 2, ret) || ret[0] != 0x00 || ret[1] != 0x80) {
            d = "the two bytes below SP are not 00 80 (the entry PC)";
            return false;
        }
        if (tgt().client().state() != SessionState::Ready) {
            d = "the session is not Ready";
            return false;
        }
        d = "2 pages, no warning, Run/InstructionStep/RunToCursor present, entry PC 8000 SP A000 IY 5C3A AF 0044 I 09";
        return true;
    }

    bool z_breakpoint(std::string& d) {
        const auto e = remote_->subscribe(cid_, exec_sub(0x8005));
        if (!e) {
            d = "subscribe refused";
            return false;
        }
        bp1_ = e.value;
        if (!verb([&] { return remote_->run(cid_); }, d)) return false;
        if (!stop_kind(PauseReason::Kind::Breakpoint, d) || !landed(0x8005, d)) return false;
        if (lis_.paused.back().reason.id != bp1_) {
            d = "the stop names another subscription";
            return false;
        }
        Bytes at;
        if (byte_at(0x9000) != 1 || byte_at(0x9001) != 0 || remote_->registers().HL != 0x9000 || !peek(0x8005, 3, at) ||
            at != Bytes({0xCD, 0x10, 0x80})) {
            d = "A " + std::to_string(byte_at(0x9000)) + " (want 1), B " + std::to_string(byte_at(0x9001)) + " (want 0), HL " +
                hex(remote_->registers().HL) + " (want 9000), or the bytes at 8005 are not CD 10 80 (a patch left behind)";
            return false;
        }
        d = "stopped at 8005, A=1 B=0, the program's own bytes at 8005";
        return true;
    }

    bool z_continue(std::string& d) {
        const std::size_t n0 = lis_.paused.size();
        if (!verb([&] { return remote_->run(cid_); }, d)) return false;
        if (lis_.paused.size() != n0 + 1) {
            d = std::to_string(lis_.paused.size() - n0) + " stops, want 1";
            return false;
        }
        if (!stop_kind(PauseReason::Kind::Breakpoint, d) || !landed(0x8005, d)) return false;
        if (lis_.paused.back().reason.id != bp1_) {
            d = "the stop names another subscription";
            return false;
        }
        if (byte_at(0x9000) != 2 || byte_at(0x9001) != 1) {
            d = "A " + std::to_string(byte_at(0x9000)) + " (want 2), B " + std::to_string(byte_at(0x9001)) + " (want 1)";
            return false;
        }
        d = "one stop at 8005 again, A=2 B=1 (the step-off ran one whole loop)";
        return true;
    }

    bool z_step_into_call(std::string& d) {
        if (!verb([&] { return remote_->step_into(cid_); }, d) || !landed(0x8010, d)) return false;
        Bytes ret;
        if (remote_->registers().SP != 0x9FFE || !peek(0x9FFE, 2, ret) || ret[0] != 0x08 || ret[1] != 0x80) {
            d = "SP " + hex(remote_->registers().SP) + " (want 9FFE) or the return address is not 8008";
            return false;
        }
        d = "PC 8010, SP 9FFE, return address 8008";
        return true;
    }

    bool z_step_into(std::string& d) {
        if (!verb([&] { return remote_->step_into(cid_); }, d) || !landed(0x8011, d)) return false;
        if (remote_->registers().HL != 0x9001) {
            d = "HL " + hex(remote_->registers().HL) + ", want 9001";
            return false;
        }
        d = "PC 8011, HL 9001";
        return true;
    }

    bool z_step_out(std::string& d) {
        if (!verb([&] { return remote_->step_out(cid_); }, d) || !landed(0x8008, d)) return false;
        if (remote_->registers().SP != 0xA000 || byte_at(0x9001) != 2) {
            d = "SP " + hex(remote_->registers().SP) + " (want A000), B " + std::to_string(byte_at(0x9001)) + " (want 2)";
            return false;
        }
        d = "PC 8008, SP A000, B=2";
        return true;
    }

    bool z_step_into_jr(std::string& d) {
        if (!verb([&] { return remote_->step_into(cid_); }, d) || !landed(0x8001, d)) return false;
        d = "PC 8001";
        return true;
    }

    bool z_step_over_onto_bp(std::string& d) {
        if (!verb([&] { return remote_->step_over(cid_); }, d) || !landed(0x8004, d) || !stop_kind(PauseReason::Kind::Step, d)) return false;
        // the second step ends ON bp1 (8005): reported as the step's own stop
        if (!verb([&] { return remote_->step_over(cid_); }, d) || !landed(0x8005, d) || !stop_kind(PauseReason::Kind::Step, d)) return false;
        if (byte_at(0x9000) != 3) {
            d = "A " + std::to_string(byte_at(0x9000)) + ", want 3";
            return false;
        }
        d = "8001 -> 8004 -> 8005 (a Step stop, not the breakpoint's), A=3";
        return true;
    }

    bool z_step_over_call(std::string& d) {
        if (!verb([&] { return remote_->step_over(cid_); }, d) || !landed(0x8008, d) || !stop_kind(PauseReason::Kind::Step, d)) return false;
        if (byte_at(0x9001) != 3 || remote_->registers().SP != 0xA000) {
            d = "B " + std::to_string(byte_at(0x9001)) + " (want 3), SP " + hex(remote_->registers().SP) + " (want A000)";
            return false;
        }
        d = "over the CALL at 8005 (bp1 at the PC) to 8008, B=3, SP A000";
        return true;
    }

    bool z_run_to(std::string& d) {
        remote_->unsubscribe(cid_, bp1_);
        if (!verb([&] { return remote_->run_to(cid_, 0x8011); }, d)) return false;
        if (!stop_kind(PauseReason::Kind::RunTo, d) || !landed(0x8011, d)) return false;
        if (byte_at(0x9000) != 4 || byte_at(0x9001) != 3 || remote_->registers().HL != 0x9001) {
            d = "A " + std::to_string(byte_at(0x9000)) + " (want 4), B " + std::to_string(byte_at(0x9001)) + " (want 3), HL " +
                hex(remote_->registers().HL) + " (want 9001)";
            return false;
        }
        d = "RunTo 8011, A=4 B=3 HL=9001";
        return true;
    }

    bool z_edit_while_running(std::string& d) {
        const std::size_t n0 = lis_.paused.size();
        if (remote_->run(cid_) != Result::Ok) {
            d = "run refused";
            return false;
        }
        if (!settle(200)) {
            d = "the link was lost while running";
            return false;
        }
        if (remote_->state().paused) {
            d = "the target is not running after 200 ms";
            return false;
        }
        // The edit is synchronous: DzrpTarget waits for the pause it needs (the absorbed pause) before it returns.
        const auto t_edit = Clock::now();
        const auto e = remote_->subscribe(cid_, exec_sub(0x8012));   // an edit while the program runs
        const double absorbed_ms = std::chrono::duration<double, std::milli>(Clock::now() - t_edit).count();
        if (!e) {
            d = "subscribe refused";
            return false;
        }
        bp2_ = e.value;
        if (!wait_until([&] { return lis_.paused.size() > n0; }, o_.stop_timeout_ms)) {
            d = lost() ? "the link was lost before the stop" : "no stop within " + std::to_string(o_.stop_timeout_ms) + " ms (the edit stayed queued?)";
            return false;
        }
        if (!stop_kind(PauseReason::Kind::Breakpoint, d) || !landed(0x8012, d)) return false;
        if (lis_.paused.back().reason.id != bp2_) {
            d = "the first stop delivered is not the new breakpoint's";
            return false;
        }
        if (byte_at(0x9000) != byte_at(0x9001) || byte_at(0x8012) != 0xC9) {
            d = "A " + std::to_string(byte_at(0x9000)) + " B " + std::to_string(byte_at(0x9001)) + " (want equal), byte at 8012 " +
                std::to_string(byte_at(0x8012)) + " (want 201, RET)";
            return false;
        }
        if (!settle(300) || lis_.paused.size() != n0 + 1) {
            d = std::to_string(lis_.paused.size() - n0) + " stops delivered in all, want exactly 1 (the absorbed pause must not reach the listener)";
            return false;
        }
        char am[48];
        std::snprintf(am, sizeof am, ", absorbed pause %.1f ms", absorbed_ms);
        d = std::string("one stop, Breakpoint at 8012, A == B, the original RET at 8012, no Paused for the absorbed pause") + am;
        return true;
    }

    bool z_pause_running(std::string& d) {
        remote_->unsubscribe(cid_, bp2_);
        const std::size_t n0 = lis_.paused.size();
        if (remote_->run(cid_) != Result::Ok) {
            d = "run refused";
            return false;
        }
        if (!settle(200) || remote_->state().paused) {
            d = "the target is not running after 200 ms";
            return false;
        }
        if (!verb([&] { return remote_->pause(cid_); }, d)) return false;
        if (!stop_kind(PauseReason::Kind::User, d)) return false;
        if (!settle(100) || lis_.paused.size() != n0 + 1) {
            d = std::to_string(lis_.paused.size() - n0) + " stops, want exactly 1";
            return false;
        }
        const std::uint16_t pc = remote_->registers().PC;
        if (pc < 0x8001 || pc > 0x8012) {
            d = "PC " + hex(pc) + " is outside the program (8001-8012)";
            return false;
        }
        if (!remote_->register_validity().valid(dbg::RegisterValidity::Field::Core)) {
            d = "register validity lacks Core after the stop";
            return false;
        }
        const int diff = (byte_at(0x9000) - byte_at(0x9001)) & 0xFF;
        if (diff != 0 && diff != 1) {
            d = "A - B is " + std::to_string(diff) + " (mod 256), want 0 or 1";
            return false;
        }
        pc_gate_ = pc;
        d = "one stop, reason User, PC " + hex(pc) + " in the program, A - B in {0,1}";
        return true;
    }

    bool z_gate_unsupported(std::string& d) {
        std::uint32_t ticket = 0;
        const Status  st     = tgt().client().submit(CMD_GET_SUPPORTED_COMMANDS, {}, ticket);
        if (st != Status::Refused) {
            d = std::string("a command outside the stub's set was not refused by the send gate: ") + status_name(st);
            return false;
        }
        remote_->nextreg_peek(0x00);   // a read that does reach the wire
        if (tgt().client().state() != SessionState::Ready) {
            d = "the session is not Ready after the refusal";
            return false;
        }
        if (remote_->registers().PC != pc_gate_) {
            d = "PC changed to " + hex(remote_->registers().PC) + " (was " + hex(pc_gate_) + "): the stub reset";
            return false;
        }
        d = "CMD 24 Refused by the gate, nothing sent, the session Ready, PC unchanged";
        return true;
    }

    bool z_gate_running(std::string& d) {
        const std::size_t n0 = lis_.paused.size();
        if (remote_->run(cid_) != Result::Ok) {
            d = "run refused";
            return false;
        }
        if (!settle(100) || remote_->state().paused) {
            d = "the target is not running";
            return false;
        }
        std::uint32_t ticket = 0;
        const Status  st     = tgt().client().submit(CMD_GET_REGISTERS, {}, ticket);
        if (st != Status::Refused) {
            d = std::string("CMD_GET_REGISTERS while the program runs was not refused: ") + status_name(st);
            return false;
        }
        if (!settle(300) || lis_.paused.size() != n0) {
            d = "a stop was delivered while the program ran with nothing sent (the program was disturbed)";
            return false;
        }
        if (!verb([&] { return remote_->pause(cid_); }, d)) return false;
        if (!stop_kind(PauseReason::Kind::User, d)) return false;
        if (!settle(100) || lis_.paused.size() != n0 + 1) {
            d = std::to_string(lis_.paused.size() - n0) + " stops, want exactly 1";
            return false;
        }
        d = "CMD_GET_REGISTERS Refused while running, no stop for 300 ms, then Pause: one User stop";
        return true;
    }

    bool z_reconnect(std::string& d) {
        // The stub left `main` on the CMD_CLOSE; a new session starts from CMD_INIT again.
        std::unique_ptr<RemoteSession> s2;
        if (!open_session(s2, d)) return false;
        const std::string why = identity_problem(*s2);
        if (!why.empty()) {
            d = why;
            return false;
        }
        Debugger peeker(*s2->target());
        const auto caps = peeker.capabilities();
        if (caps.has(Capability::Run) || peeker.why_unavailable(Capability::Run) != "no program loaded: upload one") {
            d = "Run is available or its reason is not \"no program loaded: upload one\" in the second session";
            return false;
        }
        std::string sd;
        if (!slots_are_cmd_init_defaults(peeker, sd)) {
            d = "second session: " + sd;
            return false;
        }
        d = "same identity, Run absent (no program loaded: upload one), slots rewritten by CMD_INIT";
        return true;
    }
};

}  // namespace

int run_remote_probe(int argc, char** argv, std::FILE* out, const ProbeEnv& env) {
    Options    o;
    const int  pr = parse_args(argc, argv, o, out);
    if (pr == 1) return 0;
    if (pr != 0) return 2;
    LinkSpec    spec;
    std::string err;
    if (!parse_link_uri(o.uri, spec, err)) {
        std::fprintf(out, "remote_target_probe: %s: %s\n", o.uri.c_str(), err.c_str());
        usage(out);
        return 2;
    }
    Scenario sc(o, env, out, spec);
    return sc.run();
}

std::string run_remote_probe_captured(int argc, char** argv, const ProbeEnv& env, int& rc) {
    namespace fs = std::filesystem;
    static int       counter = 0;
    std::error_code  ec;
    const fs::path   path = fs::temp_directory_path(ec) /
                          ("jnext_remote_probe_" + std::to_string(Clock::now().time_since_epoch().count()) + "_" +
                           std::to_string(++counter) + ".txt");
    std::FILE* f = std::fopen(path.string().c_str(), "w+b");
    if (!f) {
        rc = -1;
        return {};
    }
    rc = run_remote_probe(argc, argv, f, env);
    std::fflush(f);
    std::rewind(f);
    std::string out;
    char        buf[4096];
    std::size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    std::fclose(f);
    fs::remove(path, ec);
    return out;
}

}  // namespace dzrp
}  // namespace remote
}  // namespace jnext
