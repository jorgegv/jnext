// Emulated ESP-01 transport unit tests (GH #25, branch 2 — socket layer).
//
// Two halves, both hermetic:
//
//   1. THE ADDRESS POLICY, exhaustively. It is a pure function of its
//      arguments, so the whole security matrix — every denied range, both
//      boundaries of each, the IPv4-in-IPv6 bypass forms, and the owner's
//      RFC1918-is-ALLOWED carve-out — is checked without opening a socket.
//
//   2. THE TRANSPORT, against an IN-PROCESS LISTENER bound to 127.0.0.1:0.
//      No DNS, no external host, no fixed port. Note the deliberate tension
//      this exposes: the default policy DENIES loopback, so these rows can
//      only exist because the policy is an injectable parameter rather than an
//      `if` hard-coded into connect. That is the point of the split.
//
// EVERY `if (l.start()) { ...assertions... } else { ...bail-out... }` BELOW IS
// WRITTEN THAT WAY ROUND ON PURPOSE (GH #158). The bail-out branch names each
// row ID as a string literal so a listener that will not bind reports one SKIP
// per row instead of shrinking the suite silently — but that made the guard the
// FIRST textual occurrence of every one of those IDs, and
// `test/refresh-traceability-matrix.pl` resolves a row's `Test file:line` to
// its first occurrence. Seventeen rows therefore published a line inside a
// bail-out that never executes, instead of the assertion. Testing the POSITIVE
// condition puts the assertions first and the guard second; the behaviour is
// identical and the published line is the one a reader wants. Do not invert
// these back for style.
//
// PORTABILITY OF THE SUITE ITSELF (GH #214). The policy half is pure C++17. The
// transport half's scaffolding -- the in-process `Listener` and the `net_*`
// shims in esp_test_net.h -- has a POSIX and a Winsock spelling, so the suite
// builds and runs on Linux, macOS and Windows (MinGW, under wine in CI). That
// is what exercises esp_socket_win.cpp, the shipped Windows backend. The two
// SIG rows, which need fork() and SIGPIPE, live in esp_sigpipe_test.
//
//   3. ASYNCHRONOUS NAME RESOLUTION, against an INJECTED resolver. A name
//      lookup runs on its own thread now, so the properties worth proving are
//      timing and lifetime properties — poll() returning while a lookup is
//      outstanding, a transport destroyed mid-lookup — and neither can be
//      proved against a real DNS server without a flaky test. The `ResolveFn`
//      parameter of `make_socket_transport` exists for that, and the rows below
//      drive it through a gate they open themselves, so nothing is timed
//      against the network at all.
//
// NOT TESTED HERE, said plainly:
//   * A real DNS server. The ASYNC rows use the injected resolver and SOCK-TRACE-04
//     uses `localhost` (answered from /etc/hosts), so no row contacts a name
//     server; what the platform's `getaddrinfo` does with a genuine WAN name is
//     out of scope for a hermetic suite.
//   * A native Windows host. The Winsock twin (esp_socket_win.cpp) is exercised
//     here through MinGW under wine, which implements Winsock itself; what a
//     real Windows network stack does differently is not covered.
//
// Run: ./build/test/esp_socket_test

#include "esp01/esp_at.h"
#include "esp01/esp_log.h"
#include "esp01/esp_ping.h"
#include "esp01/esp_sntp.h"
#include "esp01/esp_socket.h"
#include "esp01/esp_socket_platform.h"

#include "esp_test_net.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace esp;

// ── Tiny test harness (matches resume_guard_test.cpp style) ───────────────

static int g_total = 0;
static int g_pass  = 0;
static int g_fail  = 0;
static int g_skip  = 0;

// Row-ID report for jnext's unit-test harness. This is test/row_id.h's
// report_row_id(), restated because this self-contained module cannot include
// jnext's test tree: one line per counted row to the file JNEXT_TEST_ROW_IDS
// names, a no-op when it is unset. test/run-unit-tests.sh cross-checks the ID
// count against `Total:`, so a drift between the two copies fails loudly.
static void report_row_id(const char* id) {
    static std::FILE* const out = [] {
        const char* path = std::getenv("JNEXT_TEST_ROW_IDS");
        return (path && *path) ? std::fopen(path, "ab") : nullptr;   // never truncate; binary: no CRLF on Windows
    }();
    if (!out) return;
    std::fprintf(out, "%s\n", id);
    std::fflush(out);   // nothing buffered across the SIG rows' fork()
}

static void check(const char* id, const std::string& desc, bool cond,
                  const std::string& detail = {}) {
    report_row_id(id);
    ++g_total;
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("  FAIL %s: %s", id, desc.c_str());
        if (!detail.empty()) std::printf(" [%s]", detail.c_str());
        std::printf("\n");
    }
}

static void skip(const char* id, const char* why) {
    report_row_id(id);
    ++g_total;
    ++g_skip;
    std::printf("  SKIP %s: %s\n", id, why);
}

// ── Log capture, through the module's own seam ────────────────────────────
//
// File-scope rather than captured by reference because `set_log_sink` installs
// a `std::function` that outlives the capture window's scope by exactly one
// statement (the restore), and a sink holding a reference to a dead local is a
// trap waiting for whoever adds the next row. This costs nothing and cannot
// dangle.
using LogLine  = std::pair<LogLevel, std::string>;
static std::vector<LogLine> g_log;

/// Run `work` with the seam pointed at `g_log` and the threshold at `level`,
/// then restore silence. Returns what was captured.
static std::vector<LogLine> capture_log(LogLevel level, const std::function<void()>& work) {
    g_log.clear();
    set_log_sink([](LogLevel l, const std::string& m) { g_log.emplace_back(l, m); });
    set_log_threshold(level);
    work();
    set_log_sink(nullptr);
    set_log_threshold(LogLevel::Info);
    return g_log;
}

// ── Policy helpers ────────────────────────────────────────────────────────

static const char* reason_name(DenyReason r) { return deny_reason_text(r); }

// `desc` is a literal so a source reader — and the traceability matrix, which
// derives a row's description from its own assertion — can see what each row
// claims. The runtime verdict is still appended, so a FAIL still prints what
// was actually classified rather than only what was expected. (GH #196 phase 2)
static void expect_verdict(const char* id, const char* desc, const IpAddress& ip,
                           DenyReason want, const AddressPolicy& policy) {
    const DenyReason got = classify_address(ip, policy);
    check(id, std::string(desc) + " (got " + reason_name(got) + ")", got == want);
}

static void expect_default(const char* id, const char* desc, const IpAddress& ip,
                           DenyReason want) {
    expect_verdict(id, desc, ip, want, AddressPolicy{});
}

static IpAddress v6(std::uint16_t a, std::uint16_t b, std::uint16_t c, std::uint16_t d,
                    std::uint16_t e, std::uint16_t f, std::uint16_t g, std::uint16_t h) {
    const std::uint16_t   groups[8] = {a, b, c, d, e, f, g, h};
    std::array<std::uint8_t, 16> raw{};
    for (int i = 0; i < 8; ++i) {
        raw[i * 2]     = static_cast<std::uint8_t>(groups[i] >> 8);
        raw[i * 2 + 1] = static_cast<std::uint8_t>(groups[i] & 0xFF);
    }
    return ipv6(raw);
}

/// 2002:AABB:CCDD::<tail> — a 6to4 address whose tunnel endpoint is a.b.c.d.
static IpAddress sixtofour(std::uint8_t a, std::uint8_t b, std::uint8_t c,
                           std::uint8_t d, std::uint16_t tail = 1) {
    std::array<std::uint8_t, 16> raw{};
    raw[0]  = 0x20;
    raw[1]  = 0x02;
    raw[2]  = a; raw[3] = b; raw[4] = c; raw[5] = d;
    raw[14] = static_cast<std::uint8_t>(tail >> 8);
    raw[15] = static_cast<std::uint8_t>(tail & 0xFF);
    return ipv6(raw);
}

/// ::ffff:a.b.c.d — the IPv4-mapped form a dual-stack getaddrinfo emits.
static IpAddress v4mapped(std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d) {
    std::array<std::uint8_t, 16> raw{};
    raw[10] = 0xff;
    raw[11] = 0xff;
    raw[12] = a; raw[13] = b; raw[14] = c; raw[15] = d;
    return ipv6(raw);
}

// ── In-process TCP listener (POSIX only; see the header note) ─────────────

namespace {

/// An in-process UDP peer on 127.0.0.1, the datagram twin of `Listener`
/// (GH #198). It is a peer rather than a listener because UDP has nothing to
/// accept: it binds, and whatever arrives carries its own return address.
///
/// The rows use it to prove the three things a datagram transport must get
/// right and a stream transport never has to: that boundaries survive, that a
/// silent socket is not an EOF, and that `<local port>` really binds — the last
/// of which is only observable from OUT HERE, in the source port the peer sees.
class UdpPeer {
public:
    bool start() {
        fd_ = net_socket(AF_INET, SOCK_DGRAM, 0);
        if (fd_ < 0) return false;
        sockaddr_in sa{};
        sa.sin_family      = AF_INET;
        sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        sa.sin_port        = 0;  // kernel picks a free port — no fixed port, ever
        if (::bind(fd_, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0) return false;
        sockaddr_in bound{};
        socklen_t   len = sizeof(bound);
        if (::getsockname(fd_, reinterpret_cast<sockaddr*>(&bound), &len) != 0) return false;
        port_ = ntohs(bound.sin_port);
        return port_ != 0;
    }

    /// Wait for one datagram, recording where it came from so a reply can be
    /// sent back and so the source PORT can be asserted.
    std::string receive_one(int timeout_ms) {
        pollfd p{};
        p.fd     = fd_;
        p.events = POLLIN;
        if (net_poll(&p, 1, timeout_ms) <= 0) return {};
        char      buf[4096];
        socklen_t len = sizeof(from_);
        const ssize_t n =
            ::recvfrom(fd_, buf, sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from_), &len);
        if (n < 0) return {};
        have_from_ = true;
        return std::string(buf, static_cast<std::size_t>(n));
    }

    /// Send one datagram back to whoever last sent to us.
    bool reply(const std::string& s) {
        if (!have_from_) return false;
        return ::sendto(fd_, s.data(), s.size(), 0, reinterpret_cast<sockaddr*>(&from_),
                        sizeof(from_)) == static_cast<ssize_t>(s.size());
    }

    /// The source port of the last datagram received — the transport's LOCAL
    /// port, as observed from the other end of the wire.
    std::uint16_t peer_source_port() const { return ntohs(from_.sin_port); }

    std::uint16_t port() const { return port_; }

    void stop() {
        if (fd_ >= 0) net_close(fd_);
        fd_ = -1;
    }
    ~UdpPeer() { stop(); }

private:
    int           fd_        = -1;
    std::uint16_t port_      = 0;
    bool          have_from_ = false;
    sockaddr_in   from_{};
};

/// Dial `ip`:`port` and return the connected socket, or -1. BLOCKING, and only
/// ever aimed at this host, where a connect either completes or is refused
/// immediately — this is the test's peer, not the code under test.
int dial(const std::string& ip, std::uint16_t port) {
    const int fd = net_socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port   = htons(port);
    if (::inet_pton(AF_INET, ip.c_str(), &sa.sin_addr) != 1) {
        net_close(fd);
        return -1;
    }
    if (::connect(fd, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0) {
        net_close(fd);
        return -1;
    }
    return fd;
}

/// This host's own RFC1918 address, or empty when it has none.
///
/// A connected UDP socket only sets local routing state — nothing is sent and
/// nothing needs to be reachable — so this works with the cable out. 192.0.2.1
/// is TEST-NET-1 (RFC 5737), reserved for exactly this. Same technique as
/// `test/00regression/esp-loopback-peer.py`, and used here for the opposite
/// purpose: to prove that a LOOPBACK-bound listener is NOT reachable through it.
std::string local_rfc1918() {
    const int fd = net_socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return {};
    sockaddr_in probe{};
    probe.sin_family = AF_INET;
    probe.sin_port   = htons(9);
    ::inet_pton(AF_INET, "192.0.2.1", &probe.sin_addr);
    std::string out;
    if (::connect(fd, reinterpret_cast<sockaddr*>(&probe), sizeof(probe)) == 0) {
        sockaddr_in me{};
        socklen_t   len = sizeof(me);
        if (::getsockname(fd, reinterpret_cast<sockaddr*>(&me), &len) == 0) {
            const std::uint32_t a = ntohl(me.sin_addr.s_addr);
            const std::uint8_t  b0 = static_cast<std::uint8_t>(a >> 24);
            const std::uint8_t  b1 = static_cast<std::uint8_t>(a >> 16);
            if (b0 == 10 || (b0 == 172 && b1 >= 16 && b1 <= 31) || (b0 == 192 && b1 == 168)) {
                char text[INET_ADDRSTRLEN] = {0};
                if (::inet_ntop(AF_INET, &me.sin_addr, text, sizeof(text)) != nullptr)
                    out = text;
            }
        }
    }
    net_close(fd);
    return out;
}

/// Drive `l.poll()` until it has a connection to hand over, or time runs out.
/// Bounded: a loopback connect completes in microseconds, so a timeout here is
/// a real failure and not a slow machine.
std::unique_ptr<EspTransport> pump_accept(EspListener& l, int timeout_ms = 2000) {
    for (int waited = 0; waited <= timeout_ms; waited += 2) {
        l.poll();
        if (std::unique_ptr<EspTransport> t = l.accept()) return t;
        sleep_ms(2);
    }
    return nullptr;
}

/// Close `fd` so that the OS emits a TCP **RST** instead of a FIN.
///
/// `SO_LINGER` with `l_onoff=1` and `l_linger=0` is the documented way to ask
/// for an abortive close, and it is not a contrivance invented for these rows:
/// it is exactly what the NextSync Python server does to its accepted sockets,
/// which is how GH #176 was found in the first place.
void close_with_reset(int fd) {
    linger lg{};
    lg.l_onoff  = 1;
    lg.l_linger = 0;
    net_setsockopt(fd, SOL_SOCKET, SO_LINGER, &lg, sizeof(lg));
    net_close(fd);
}

/// Read up to `want` bytes from `fd`, waiting up to `timeout_ms` in total.
std::string read_some(int fd, std::size_t want, int timeout_ms) {
    std::string out;
    for (int waited = 0; waited < timeout_ms && out.size() < want; waited += 5) {
        char    buf[256];
        pollfd  p{};
        p.fd     = fd;
        p.events = POLLIN;
        if (net_poll(&p, 1, 5) > 0) {
            const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
            if (n <= 0) break;
            out.append(buf, static_cast<std::size_t>(n));
        }
    }
    return out;
}

/// Poll recv() until the state changes away from Connected, or time runs out.
bool pump_recv_until_not_connected(EspTransport& t, int timeout_ms = 2000) {
    std::uint8_t buf[64];
    for (int waited = 0; waited <= timeout_ms; waited += 2) {
        t.recv(buf, sizeof(buf));
        if (t.state() != TransportState::Connected) return true;
        sleep_ms(2);
    }
    return false;
}

/// Milliseconds since `t0`.
long since_ms(std::chrono::steady_clock::time_point t0) {
    return static_cast<long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - t0)
                                 .count());
}

/// Spin until `pred()` or `timeout_ms` elapses. Returns what `pred()` last said.
bool wait_until(const std::function<bool()>& pred, int timeout_ms) {
    for (int waited = 0; waited < timeout_ms; waited += 2) {
        if (pred()) return true;
        sleep_ms(2);
    }
    return pred();
}

// ── The injected resolver the ASYNC rows drive ────────────────────────────
//
// EVERYTHING HERE IS FILE-SCOPE, and that is the point rather than laziness.
// A resolver function is copied into a DETACHED thread that may still be
// running long after the row which started it has returned — that is the exact
// property ASYNC-07/08 exist to prove — so anything it touches must outlive
// main()'s scopes. A lambda capturing a row's local by reference would dangle
// in precisely the case these rows call safe. All cross-thread state is atomic
// for the same reason: the suite must be clean under TSan, not merely quiet.
namespace fake_dns {

/// Every gated lookup parks here until a row opens the gate. A row that never
/// opens it is exercising the resolver-that-never-answers case on purpose
/// (ASYNC-09); main() opens it on the way out so no thread is left parked.
std::atomic<bool> gate{false};
// GH #356: rows share these counters, so a row that starts a counting worker
// must wait for that worker's entry (and, where it opens the gate, for its
// completion) before it ends; otherwise a later row's delta counts it.
std::atomic<int>  entered{0};    ///< lookups that reached the resolver at all
std::atomic<int>  completed{0};  ///< lookups that ran to the end of the resolver
std::atomic<bool> off_thread{false};
std::atomic<bool> literal_leak{false};

/// Set once, before any resolver thread can exist, so comparing against it
/// from a resolver is a read of an already-published value.
std::thread::id main_thread_id;

/// Answers 127.0.0.1 — deliberately an address the DEFAULT policy DENIES, so
/// ASYNC-05 can prove the gate is applied to what the RESOLVER said rather
/// than to the name the guest typed. Caps its own wait so a forgotten gate
/// cannot wedge the suite.
bool gated(const std::string&, std::vector<IpAddress>& out, std::string& err) {
    if (std::this_thread::get_id() != main_thread_id) off_thread.store(true);
    entered.fetch_add(1);
    const bool opened = wait_until([] { return gate.load(); }, 5000);
    if (!opened) {
        err = "the gate was never opened";
        completed.fetch_add(1);
        return false;
    }
    out.push_back(ipv4(127, 0, 0, 1));
    completed.fetch_add(1);
    return true;
}

/// MUST NEVER BE CALLED. An IP literal has to take the synchronous
/// AI_NUMERICHOST path, which does not go through a ResolveFn at all.
bool never(const std::string&, std::vector<IpAddress>&, std::string& err) {
    literal_leak.store(true);
    err = "the resolver was consulted for an IP literal";
    return false;
}

/// Reports SUCCESS and fills NOTHING — a contract violation a consumer really
/// can make (a proxy resolver that finds no records but returns true). Without
/// its own guard the module would treat "ok, here are zero addresses" as a
/// successful lookup and then read an empty list.
bool empty_but_ok(const std::string&, std::vector<IpAddress>&, std::string&) {
    entered.fetch_add(1);
    return true;
}

/// Appends an address and THEN throws, which is the nastier half of the
/// contract: the module has to both survive the exception and discard the
/// half-produced list. The address appended is a perfectly connectable one
/// under `loopback_ok()`, so a module that kept it would connect somewhere.
bool throws_after_appending(const std::string&, std::vector<IpAddress>& out,
                            std::string&) {
    entered.fetch_add(1);
    out.push_back(ipv4(127, 0, 0, 1));
    throw std::runtime_error("dns library blew up");
}

}  // namespace fake_dns

}  // namespace

// ── Tests ─────────────────────────────────────────────────────────────────

int main() {
    net_init();
    std::printf("\n======================================================\n");
    std::printf("ESP-01 socket transport unit tests (GH #25 branch 2)\n");
    std::printf("======================================================\n\n");

    const AddressPolicy kDefault;

    // Published before any resolver thread can exist, so a resolver reading it
    // is reading an already-visible value (ASYNC-03 compares against it).
    fake_dns::main_thread_id = std::this_thread::get_id();

    // ═══ POL-LB — loopback, both boundaries, and the mapped bypass ═════════
    expect_default("POL-LB-01", "127.0.0.1 → Loopback",
                   ipv4(127, 0, 0, 1), DenyReason::Loopback);
    expect_default("POL-LB-02", "127.0.0.0 → Loopback",
                   ipv4(127, 0, 0, 0), DenyReason::Loopback);
    expect_default("POL-LB-03", "127.255.255.255 → Loopback",
                   ipv4(127, 255, 255, 255), DenyReason::Loopback);
    expect_default("POL-LB-04", "126.255.255.255 → None",
                   ipv4(126, 255, 255, 255), DenyReason::None);
    expect_default("POL-LB-05", "128.0.0.0 → None",
                   ipv4(128, 0, 0, 0), DenyReason::None);
    expect_default("POL-LB-06", "0:0:0:0:0:0:0:1 → Loopback",
                   v6(0, 0, 0, 0, 0, 0, 0, 1), DenyReason::Loopback);
    // ::2 is NOT loopback and must not be swept up by it.
    expect_default("POL-LB-07", "0:0:0:0:0:0:0:2 → None",
                   v6(0, 0, 0, 0, 0, 0, 0, 2), DenyReason::None);
    // The one-line bypass: an IPv4-mapped loopback must still be denied.
    expect_default("POL-LB-08", "v4mapped(127, 0, 0, 1) → Loopback",
                   v4mapped(127, 0, 0, 1), DenyReason::Loopback);
    // And the override the socket rows below depend on actually overrides.
    expect_verdict("POL-LB-09", "127.0.0.1 → None under loopback_ok",
                   ipv4(127, 0, 0, 1), DenyReason::None, loopback_ok());
    expect_verdict("POL-LB-10", "0:0:0:0:0:0:0:1 → None under loopback_ok",
                   v6(0, 0, 0, 0, 0, 0, 0, 1), DenyReason::None, loopback_ok());

    // ═══ POL-LL — link-local, both boundaries, v4 and v6 ═══════════════════
    expect_default("POL-LL-01", "169.254.0.0 → LinkLocal",
                   ipv4(169, 254, 0, 0), DenyReason::LinkLocal);
    expect_default("POL-LL-02", "169.254.255.255 → LinkLocal",
                   ipv4(169, 254, 255, 255), DenyReason::LinkLocal);
    expect_default("POL-LL-03", "169.253.255.255 → None",
                   ipv4(169, 253, 255, 255), DenyReason::None);
    expect_default("POL-LL-04", "169.255.0.0 → None",
                   ipv4(169, 255, 0, 0), DenyReason::None);
    expect_default("POL-LL-05", "0xfe80:0:0:0:0:0:0:1 → LinkLocal",
                   v6(0xfe80, 0, 0, 0, 0, 0, 0, 1), DenyReason::LinkLocal);
    expect_default("POL-LL-06", "0xfebf:0xffff:0xffff:0xffff:0xffff:0xffff:0xffff:0xffff → LinkLocal",
                   v6(0xfebf, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff), DenyReason::LinkLocal);
    // fe7f:: is just below fe80::/10 and fec0:: just above it.
    expect_default("POL-LL-07", "0xfe7f:0:0:0:0:0:0:1 → None",
                   v6(0xfe7f, 0, 0, 0, 0, 0, 0, 1), DenyReason::None);
    expect_default("POL-LL-08", "0xfec0:0:0:0:0:0:0:1 → None",
                   v6(0xfec0, 0, 0, 0, 0, 0, 0, 1), DenyReason::None);

    // ═══ POL-MD — cloud metadata ═══════════════════════════════════════════
    // Reported as CloudMetadata, not the vaguer LinkLocal it also matches.
    expect_default("POL-MD-01", "169.254.169.254 → CloudMetadata",
                   ipv4(169, 254, 169, 254), DenyReason::CloudMetadata);
    // Alibaba's endpoint lives inside CGNAT, which is an ALLOWED private range,
    // so it only stays denied because metadata is its own rule.
    expect_default("POL-MD-02", "100.100.100.200 → CloudMetadata",
                   ipv4(100, 100, 100, 200), DenyReason::CloudMetadata);
    expect_default("POL-MD-03", "100.100.100.199 → None",
                   ipv4(100, 100, 100, 199), DenyReason::None);
    // AWS IMDS over IPv6 — inside fc00::/7 ULA, likewise allowed as private.
    expect_default("POL-MD-04", "0xfd00:0x0ec2:0:0:0:0:0:0x0254 → CloudMetadata",
                   v6(0xfd00, 0x0ec2, 0, 0, 0, 0, 0, 0x0254), DenyReason::CloudMetadata);
    expect_default("POL-MD-05", "0xfd00:0x0ec2:0:0:0:0:0:0x0253 → None",
                   v6(0xfd00, 0x0ec2, 0, 0, 0, 0, 0, 0x0253), DenyReason::None);
    expect_default("POL-MD-06", "v4mapped(169, 254, 169, 254) → CloudMetadata",
                   v4mapped(169, 254, 169, 254), DenyReason::CloudMetadata);
    {
        // Turning the metadata rule OFF must FALL THROUGH to link-local rather
        // than returning "allowed" — the rule-order property the code relies on.
        AddressPolicy p;
        p.deny_cloud_metadata = false;
        expect_verdict("POL-MD-07", "169.254.169.254 → LinkLocal with deny_cloud_metadata off",
                       ipv4(169, 254, 169, 254), DenyReason::LinkLocal, p);
        // ...and with BOTH off, it really is allowed (proves nothing else denies it).
        p.deny_link_local = false;
        expect_verdict("POL-MD-08", "169.254.169.254 → None with deny_cloud_metadata off, deny_link_local off",
                       ipv4(169, 254, 169, 254), DenyReason::None, p);
    }

    // ═══ POL-PRIV — RFC1918 is ALLOWED (owner decision, GH #25 2026-07-28) ═
    expect_default("POL-PRIV-01", "10.0.0.1 → None",
                   ipv4(10, 0, 0, 1), DenyReason::None);
    expect_default("POL-PRIV-02", "10.255.255.255 → None",
                   ipv4(10, 255, 255, 255), DenyReason::None);
    expect_default("POL-PRIV-03", "172.16.0.1 → None",
                   ipv4(172, 16, 0, 1), DenyReason::None);
    expect_default("POL-PRIV-04", "172.31.255.255 → None",
                   ipv4(172, 31, 255, 255), DenyReason::None);
    expect_default("POL-PRIV-05", "192.168.1.1 → None",
                   ipv4(192, 168, 1, 1), DenyReason::None);
    expect_default("POL-PRIV-06", "100.64.0.1 → None",
                   ipv4(100, 64, 0, 1), DenyReason::None);
    expect_default("POL-PRIV-07", "0xfd12:0x3456:0:0:0:0:0:1 → None",
                   v6(0xfd12, 0x3456, 0, 0, 0, 0, 0, 1), DenyReason::None);
    {
        // The flag exists and works — including both 172.16/12 boundaries.
        AddressPolicy p;
        p.deny_private = true;
        expect_verdict("POL-PRIV-08", "10.0.0.1 → Private with deny_private on",
                       ipv4(10, 0, 0, 1), DenyReason::Private, p);
        expect_verdict("POL-PRIV-09", "192.168.1.1 → Private with deny_private on",
                       ipv4(192, 168, 1, 1), DenyReason::Private, p);
        expect_verdict("POL-PRIV-10", "172.16.0.0 → Private with deny_private on",
                       ipv4(172, 16, 0, 0), DenyReason::Private, p);
        expect_verdict("POL-PRIV-11", "172.15.255.255 → None with deny_private on",
                       ipv4(172, 15, 255, 255), DenyReason::None, p);
        expect_verdict("POL-PRIV-12", "172.32.0.0 → None with deny_private on",
                       ipv4(172, 32, 0, 0), DenyReason::None, p);
        expect_verdict("POL-PRIV-13", "100.64.0.1 → Private with deny_private on",
                       ipv4(100, 64, 0, 1), DenyReason::Private, p);
        expect_verdict("POL-PRIV-14", "100.63.255.255 → None with deny_private on",
                       ipv4(100, 63, 255, 255), DenyReason::None, p);
        expect_verdict("POL-PRIV-15", "0xfd12:0:0:0:0:0:0:1 → Private with deny_private on",
                       v6(0xfd12, 0, 0, 0, 0, 0, 0, 1), DenyReason::Private, p);
        expect_verdict("POL-PRIV-16", "0xfc00:0:0:0:0:0:0:1 → Private with deny_private on",
                       v6(0xfc00, 0, 0, 0, 0, 0, 0, 1), DenyReason::Private, p);
        expect_verdict("POL-PRIV-17", "0xfe00:0:0:0:0:0:0:1 → None with deny_private on",
                       v6(0xfe00, 0, 0, 0, 0, 0, 0, 1), DenyReason::None, p);
    }

    // ═══ POL-RSV — unspecified, multicast, reserved ════════════════════════
    expect_default("POL-RSV-01", "0.0.0.0 → Unspecified",
                   ipv4(0, 0, 0, 0), DenyReason::Unspecified);
    expect_default("POL-RSV-02", "0.255.255.255 → Unspecified",
                   ipv4(0, 255, 255, 255), DenyReason::Unspecified);
    expect_default("POL-RSV-03", "1.0.0.0 → None",
                   ipv4(1, 0, 0, 0), DenyReason::None);
    expect_default("POL-RSV-04", "0:0:0:0:0:0:0:0 → Unspecified",
                   v6(0, 0, 0, 0, 0, 0, 0, 0), DenyReason::Unspecified);
    expect_default("POL-RSV-05", "224.0.0.1 → MulticastOrReserved",
                   ipv4(224, 0, 0, 1), DenyReason::MulticastOrReserved);
    expect_default("POL-RSV-06", "223.255.255.255 → None",
                   ipv4(223, 255, 255, 255), DenyReason::None);
    expect_default("POL-RSV-07", "240.0.0.0 → MulticastOrReserved",
                   ipv4(240, 0, 0, 0), DenyReason::MulticastOrReserved);
    expect_default("POL-RSV-08", "255.255.255.255 → MulticastOrReserved",
                   ipv4(255, 255, 255, 255), DenyReason::MulticastOrReserved);
    expect_default("POL-RSV-09", "0xff02:0:0:0:0:0:0:1 → MulticastOrReserved",
                   v6(0xff02, 0, 0, 0, 0, 0, 0, 1), DenyReason::MulticastOrReserved);

    // ═══ NORM — IPv4-in-IPv6 normalization ═════════════════════════════════
    check("NORM-01", "::ffff:1.2.3.4 unwraps to 1.2.3.4",
          normalize(v4mapped(1, 2, 3, 4)) == ipv4(1, 2, 3, 4));
    {
        std::array<std::uint8_t, 16> nat64{};
        nat64[1] = 0x64; nat64[2] = 0xff; nat64[3] = 0x9b;
        nat64[12] = 1; nat64[13] = 2; nat64[14] = 3; nat64[15] = 4;
        check("NORM-02", "64:ff9b::1.2.3.4 unwraps to 1.2.3.4",
              normalize(ipv6(nat64)) == ipv4(1, 2, 3, 4));
        // ...and the NAT64 route to loopback is therefore closed too.
        nat64[12] = 127; nat64[13] = 0; nat64[14] = 0; nat64[15] = 1;
        expect_default("NORM-03", "ipv6(nat64) → Loopback",
                       ipv6(nat64), DenyReason::Loopback);
    }
    {
        std::array<std::uint8_t, 16> compat{};
        compat[12] = 1; compat[13] = 2; compat[14] = 3; compat[15] = 4;
        check("NORM-04", "IPv4-compatible ::1.2.3.4 unwraps to 1.2.3.4",
              normalize(ipv6(compat)) == ipv4(1, 2, 3, 4));
    }
    check("NORM-05", ":: keeps its IPv6 identity (not 0.0.0.0)",
          normalize(v6(0, 0, 0, 0, 0, 0, 0, 0)) == v6(0, 0, 0, 0, 0, 0, 0, 0));
    check("NORM-06", "::1 keeps its IPv6 identity (not 0.0.0.1)",
          normalize(v6(0, 0, 0, 0, 0, 0, 0, 1)) == v6(0, 0, 0, 0, 0, 0, 0, 1));
    check("NORM-07", "::0.0.0.5 is not unwrapped either",
          normalize(v6(0, 0, 0, 0, 0, 0, 0, 5)) == v6(0, 0, 0, 0, 0, 0, 0, 5));
    check("NORM-08", "an ordinary IPv6 address is unchanged",
          normalize(v6(0x2001, 0x0db8, 0, 0, 0, 0, 0, 1)) ==
              v6(0x2001, 0x0db8, 0, 0, 0, 0, 0, 1));
    check("NORM-09", "an IPv4 address is returned unchanged",
          normalize(ipv4(9, 9, 9, 9)) == ipv4(9, 9, 9, 9));

    // ═══ POL-TUN — tunnelling prefixes: 6to4 in, Teredo/ISATAP out ═════════
    // A 6to4 address is not an alias for its endpoint (normalize() leaves it
    // alone) but packets for it are physically delivered there, so the policy
    // has to judge the endpoint too or 2002:7f00:1::1 launders 127.0.0.1.
    expect_default("POL-TUN-01", "sixtofour(127, 0, 0, 1) → Loopback",
                   sixtofour(127, 0, 0, 1), DenyReason::Loopback);
    expect_default("POL-TUN-02", "sixtofour(169, 254, 169, 254) → CloudMetadata",
                   sixtofour(169, 254, 169, 254), DenyReason::CloudMetadata);
    expect_default("POL-TUN-03", "sixtofour(169, 254, 0, 1) → LinkLocal",
                   sixtofour(169, 254, 0, 1), DenyReason::LinkLocal);
    expect_default("POL-TUN-04", "sixtofour(93, 184, 216, 34) → None",
                   sixtofour(93, 184, 216, 34), DenyReason::None);
    // The endpoint is judged by the FULL policy, not a loopback-only check:
    // an RFC1918 endpoint is allowed by default and denied when the private
    // rule is switched on, exactly as the bare address would be.
    expect_default("POL-TUN-05", "sixtofour(10, 0, 0, 1) → None",
                   sixtofour(10, 0, 0, 1), DenyReason::None);
    {
        AddressPolicy p;
        p.deny_private = true;
        expect_verdict("POL-TUN-06", "sixtofour(10, 0, 0, 1) → Private with deny_private on",
                       sixtofour(10, 0, 0, 1), DenyReason::Private, p);
    }
    // Teredo (2001:0::/32) is deliberately NOT unwrapped: its embedded IPv4
    // fields are a public relay server and an obfuscated NATted client, so
    // neither can name a host on this machine. Even a Teredo address whose
    // SERVER field spells 127.0.0.1 stays allowed — pinning the exclusion so
    // it cannot be "fixed" silently.
    expect_default("POL-TUN-07", "0x2001:0x0000:0x7f00:0x0001:0:0:0x80ff:0xfffe → None",
                   v6(0x2001, 0x0000, 0x7f00, 0x0001, 0, 0, 0x80ff, 0xfffe), DenyReason::None);
    // ISATAP is an interface-IDENTIFIER pattern, not a prefix: a rule keyed on
    // it would deny ordinary global addresses whose low 64 bits coincide. So
    // ::0:5efe:7f00:1 under a global prefix stays allowed...
    expect_default("POL-TUN-08", "0x2001:0x0db8:0:0:0:0x5efe:0x7f00:0x0001 → None",
                   v6(0x2001, 0x0db8, 0, 0, 0, 0x5efe, 0x7f00, 0x0001), DenyReason::None);
    // ...while the place ISATAP actually lives is already denied outright.
    expect_default("POL-TUN-09", "0xfe80:0:0:0:0:0x5efe:0x7f00:0x0001 → LinkLocal",
                   v6(0xfe80, 0, 0, 0, 0, 0x5efe, 0x7f00, 0x0001), DenyReason::LinkLocal);
    check("POL-TUN-10", "normalize() leaves a 6to4 address as IPv6",
          normalize(sixtofour(93, 184, 216, 34)) == sixtofour(93, 184, 216, 34));
    {
        // ...which is what stops select_candidate treating it as an IPv4
        // candidate. Order matters here: the 6to4 address comes FIRST, so if
        // it were folded into V4 it would win the IPv4 preference pass.
        IpAddress  chosen;
        DenyReason why;
        const std::vector<IpAddress> cands = {sixtofour(93, 184, 216, 34),
                                              ipv4(93, 184, 216, 34)};
        check("POL-TUN-11", "a 6to4 address does not win the IPv4 preference pass",
              select_candidate(cands, kDefault, chosen, why) &&
                  chosen == ipv4(93, 184, 216, 34));
    }
    {
        IpAddress ep;
        check("POL-TUN-12", "tunnel_endpoint() extracts the 6to4 gateway address",
              tunnel_endpoint(sixtofour(198, 51, 100, 7), ep) &&
                  ep == ipv4(198, 51, 100, 7));
        check("POL-TUN-13", "tunnel_endpoint() declines an ordinary IPv6 address",
              !tunnel_endpoint(v6(0x2001, 0x0db8, 0, 0, 0, 0, 0, 1), ep));
        // 32.2.3.4 specifically: its first two octets are 0x20,0x02, so this
        // is the exact address that slips through if the family guard is ever
        // dropped and the 2002::/16 test is applied to raw bytes.
        check("POL-TUN-14", "tunnel_endpoint() declines an IPv4 address",
              !tunnel_endpoint(ipv4(32, 2, 3, 4), ep));
    }

    // ═══ SEL — candidate selection ═════════════════════════════════════════
    {
        IpAddress  chosen;
        DenyReason why = DenyReason::Loopback;
        check("ESP-SEL-01", "an empty candidate list selects nothing",
              !select_candidate({}, kDefault, chosen, why) && why == DenyReason::None);
    }
    {
        IpAddress  chosen;
        DenyReason why;
        const std::vector<IpAddress> cands = {v6(0x2001, 0xdb8, 0, 0, 0, 0, 0, 1),
                                              ipv4(93, 184, 216, 34)};
        check("ESP-SEL-02", "IPv4 is preferred even when IPv6 comes first",
              select_candidate(cands, kDefault, chosen, why) &&
                  chosen == ipv4(93, 184, 216, 34));
    }
    {
        IpAddress  chosen;
        DenyReason why;
        const std::vector<IpAddress> cands = {ipv4(127, 0, 0, 1), ipv4(93, 184, 216, 34)};
        check("ESP-SEL-03", "a denied candidate is skipped for an allowed one",
              select_candidate(cands, kDefault, chosen, why) &&
                  chosen == ipv4(93, 184, 216, 34));
    }
    {
        IpAddress  chosen;
        DenyReason why;
        const std::vector<IpAddress> cands = {v6(0x2001, 0xdb8, 0, 0, 0, 0, 0, 1)};
        check("ESP-SEL-04", "IPv6 is used when there is no IPv4 candidate",
              select_candidate(cands, kDefault, chosen, why) &&
                  chosen == v6(0x2001, 0xdb8, 0, 0, 0, 0, 0, 1));
    }
    {
        IpAddress  chosen;
        DenyReason why = DenyReason::None;
        const std::vector<IpAddress> cands = {ipv4(127, 0, 0, 1),
                                              ipv4(169, 254, 169, 254)};
        check("ESP-SEL-05", "all-denied reports the FIRST candidate's reason",
              !select_candidate(cands, kDefault, chosen, why) &&
                  why == DenyReason::Loopback);
    }
    {
        IpAddress  chosen;
        DenyReason why;
        const std::vector<IpAddress> cands = {v6(0, 0, 0, 0, 0, 0, 0, 1),
                                              ipv4(127, 0, 0, 1)};
        check("ESP-SEL-06", "with loopback allowed, IPv4 loopback still wins over IPv6",
              select_candidate(cands, loopback_ok(), chosen, why) &&
                  chosen == ipv4(127, 0, 0, 1));
    }
    {
        IpAddress  chosen;
        DenyReason why;
        const std::vector<IpAddress> cands = {v6(0x2001, 0xdb8, 0, 0, 0, 0, 0, 1),
                                              v4mapped(93, 184, 216, 34)};
        check("ESP-SEL-07", "a mapped IPv4 candidate counts as IPv4 and is returned verbatim",
              select_candidate(cands, kDefault, chosen, why) &&
                  chosen == v4mapped(93, 184, 216, 34));
    }

    // ═══ FMT — formatting / naming helpers used in every log line ══════════
    check("FMT-01", "IPv4 renders as a dotted quad",
          to_string(ipv4(192, 168, 0, 254)) == "192.168.0.254");
    check("FMT-02", "IPv6 renders in full, uncompressed 8-group form",
          to_string(v6(0, 0, 0, 0, 0, 0, 0, 1)) == "0:0:0:0:0:0:0:1");
    check("FMT-03", "IPv6 groups drop leading zeros but keep their positions",
          to_string(v6(0x2001, 0x0db8, 0, 0, 0, 0, 0, 0x0254)) ==
              "2001:db8:0:0:0:0:0:254");
    check("FMT-04", "every deny reason has distinct text",
          std::string(deny_reason_text(DenyReason::Loopback)) != "unknown" &&
              std::string(deny_reason_text(DenyReason::CloudMetadata)) !=
                  std::string(deny_reason_text(DenyReason::LinkLocal)));
    check("FMT-05", "every transport state has distinct text",
          std::string(transport_state_text(TransportState::Connecting)) !=
                  std::string(transport_state_text(TransportState::Connected)) &&
              std::string(transport_state_text(TransportState::Idle)) != "unknown");

    // ═══ SEAM — the logging seam itself (esp_log.h) ════════════════════════
    // The module logs through its own sink rather than through jnext's
    // spdlog wrapper, which is what lets a consumer bind their own. These rows
    // pin the seam's contract; the TRACE rows below then use it to assert what
    // the transport actually says. jnext's side of the binding — that the
    // `esp01` spdlog logger is registered and reachable from --log-level — is
    // tested where it lives, in test/esp/esp_uart_adapter_test.cpp.
    {
        check("SEAM-01", "the default threshold is info - the module's own quiet default",
              log_threshold() == LogLevel::Info);
        check("SEAM-02", "every level has distinct, non-'unknown' text",
              std::string(log_level_text(LogLevel::Trace)) != std::string(log_level_text(LogLevel::Debug)) &&
                  std::string(log_level_text(LogLevel::Warn)) != std::string(log_level_text(LogLevel::Error)) &&
                  std::string(log_level_text(LogLevel::Info)) != "unknown");
        check("SEAM-03", "a byte renders as two upper-case hex digits, not as a character",
              log_hex_byte(0x0A) == "0x0A" && log_hex_byte(0xFE) == "0xFE");

        // UNBOUND IS SILENT — and the row has to INSTALL a sink first, or it
        // proves nothing. Asserting silence before any sink has ever been
        // installed passes against a `set_log_sink` that ignores its argument
        // entirely (verified: that mutation survived the first version of this
        // row). So: install, prove it captures, clear, prove it stops.
        // `capture_log` restores the sink to nullptr after every window, so
        // the cleared state is also the state the rest of this suite runs in.
        const auto installed = capture_log(LogLevel::Trace, [] { log_error("captured"); });
        check("SEAM-04", "an installed sink receives the module's output",
              installed.size() == 1 && installed[0].second == "captured");
        g_log.clear();
        set_log_threshold(LogLevel::Trace);
        log_error("this must go nowhere at all");
        check("SEAM-04b",
              "...and clearing the sink restores silence, at any level",
              g_log.empty());
        set_log_threshold(LogLevel::Info);

        const auto below = capture_log(LogLevel::Info, [] {
            log_debug("chatter");
            log_info("worth saying");
        });
        check("SEAM-05", "the threshold drops everything below it and keeps the rest",
              below.size() == 1 && below[0].second == "worth saying" &&
                  below[0].first == LogLevel::Info);

        const auto lowered = capture_log(LogLevel::Trace, [] { log_trace("now visible"); });
        check("SEAM-06", "lowering the threshold lets trace through",
              lowered.size() == 1 && lowered[0].first == LogLevel::Trace);

        const auto fmt = capture_log(LogLevel::Info, [] {
            log_info("{} then {} then {}", 1, "two", 3.5);
            log_info("{{literal}} braces", 0);
            log_info("spec {:#04x} ignored, value substituted", 255);
            log_info("no placeholder", 42);
            log_info("two placeholders {} {}", 1);
        });
        check("SEAM-07", "{} substitutes positionally, in order, for mixed types",
              fmt.size() == 5 && fmt[0].second == "1 then two then 3.5");
        check("SEAM-08", "{{ and }} are literal braces", fmt[1].second == "{literal} braces");
        check("SEAM-09", "a format spec inside the braces is ignored, not printed",
              fmt[2].second == "spec 255 ignored, value substituted");
        check("SEAM-10",
              "surplus arguments and surplus placeholders are both harmless",
              fmt[3].second == "no placeholder" && fmt[4].second == "two placeholders 1 {}");
    }

    // ═══ TRACE — what the transport actually EMITS, and at which level ═════
    // The owner made tracing a first-class requirement with a hard default:
    // nothing on by default EXCEPT connection open/close (and a refusal, which
    // must never be silent). These rows pin that contract from the outside, by
    // capturing what the module hands to the seam — which is what makes them
    // runnable by a consumer who binds a different sink, and makes them a test
    // of the seam rather than of spdlog.
    {
        auto capture = [](LogLevel level, const std::function<void()>& work) {
            std::vector<std::string> lines;
            for (const auto& e : capture_log(level, work)) lines.push_back(e.second);
            return lines;
        };
        auto joined = [](const std::vector<std::string>& lines) {
            std::string all;
            for (const auto& line : lines) all += line;
            return all;
        };

        Listener l;
        if (l.start()) {
            // (a) At debug, an IP-literal target must take the AI_NUMERICHOST
            //     path and say so — the evidence that no DNS lookup happened.
            const auto dbg = capture(LogLevel::Debug, [&] {
                auto t = make_socket_transport(loopback_ok());
                t->begin_connect("127.0.0.1", l.port());
                pump_until(*t, TransportState::Connected);
                const int srv = l.accept_one(500);
                if (srv >= 0) net_close(srv);
            });
            check("SOCK-TRACE-01", "an IP literal is resolved without a DNS lookup",
                  joined(dbg).find("numeric address") != std::string::npos &&
                      joined(dbg).find("resolved '") == std::string::npos);

            // (b) At the DEFAULT level, a whole connect/send/recv/close cycle
            //     emits exactly two lines: opened and closed. Nothing else.
            const auto quiet = capture(LogLevel::Info, [&] {
                auto t = make_socket_transport(loopback_ok());
                t->begin_connect("127.0.0.1", l.port());
                pump_until(*t, TransportState::Connected);
                const int srv = l.accept_one(500);
                const std::uint8_t payload[3] = {'A', 'T', '\r'};
                t->send(payload, sizeof(payload));
                std::uint8_t rx[16];
                t->recv(rx, sizeof(rx));
                t->close();
                if (srv >= 0) net_close(srv);
            });
            check("SOCK-TRACE-02",
                  "at the default level a full session logs open + close and nothing "
                  "else",
                  quiet.size() == 2 &&
                      quiet[0].find("connection OPENED") != std::string::npos &&
                      quiet[1].find("closed locally") != std::string::npos);

            // (c) A refusal is visible at the DEFAULT level too — the owner's
            //     "never silent about a connection made or refused" rule.
            const auto refused = capture(LogLevel::Info, [&] {
                auto t = make_socket_transport(kDefault);  // loopback denied
                t->begin_connect("127.0.0.1", l.port());
                t->poll();
            });
            check("SOCK-TRACE-03", "a policy refusal is logged at the default level",
                  refused.size() == 1 &&
                      joined(refused).find("REFUSED by address policy") !=
                          std::string::npos);

            // (d) The other side of SOCK-TRACE-01: a NAME must NOT take the numeric
            //     fast path. `localhost` is used deliberately — nsswitch
            //     answers it from /etc/hosts, so this stays hermetic (no DNS
            //     server is contacted) while still exercising the real
            //     getaddrinfo branch, which is the only thing that tells
            //     AI_NUMERICHOST being present apart from it being absent.
            const auto named = capture(LogLevel::Debug, [&] {
                auto t = make_socket_transport(loopback_ok());
                t->begin_connect("localhost", l.port());
                pump_until(*t, TransportState::Connected);
                const int srv = l.accept_one(500);
                if (srv >= 0) net_close(srv);
            });
            if (joined(named).find("cannot resolve") != std::string::npos) {
                report_row_id("SOCK-TRACE-04");
                ++g_total; ++g_skip;
                std::printf("  SKIP SOCK-TRACE-04: this host cannot resolve 'localhost'\n");
            } else {
                check("SOCK-TRACE-04",
                      "a host NAME takes the resolve path, not the numeric fast path",
                      joined(named).find("resolved 'localhost'") != std::string::npos &&
                          joined(named).find("numeric address") == std::string::npos);
            }
        } else {
            for (const char* id : {"SOCK-TRACE-01", "SOCK-TRACE-02", "SOCK-TRACE-03"}) {
                report_row_id(id);
                ++g_total; ++g_skip;
                std::printf("  SKIP %s: could not bind a loopback listener\n", id);
            }
        }
    }

    // ═══ TR — transport state machine, no socket involved ══════════════════
    {
        auto t = make_socket_transport(kDefault);
        check("TR-01", "a fresh transport is Idle with no error",
              t && t->state() == TransportState::Idle && t->last_error().empty());
        check("TR-02", "an empty host is rejected outright, leaving the state alone",
              !t->begin_connect("", 1234) && t->state() == TransportState::Idle);
        check("TR-03", "port 0 is rejected outright",
              !t->begin_connect("127.0.0.1", 0) && t->state() == TransportState::Idle);
        check("TR-04", "close() on an idle transport stays Idle",
              (t->close(), t->state() == TransportState::Idle));
        std::uint8_t buf[4] = {0};
        check("TR-05", "send() before Connected moves no bytes",
              t->send(buf, sizeof(buf)) == 0);
        check("TR-06", "recv() before Connected moves no bytes",
              t->recv(buf, sizeof(buf)) == 0);
        check("TR-07", "poll() in Idle is a harmless no-op",
              (t->poll(), t->state() == TransportState::Idle));

        check("TR-08", "an accepted request parks in Resolving without resolving",
              t->begin_connect("127.0.0.1", 1234) &&
                  t->state() == TransportState::Resolving);
        check("TR-09", "a second request while busy is refused",
              !t->begin_connect("127.0.0.1", 5678) &&
                  t->state() == TransportState::Resolving);
    }

    // ═══ SEC — the security gate, exercised through the real transport ═════
    // The policy is not merely a function that exists: connect() consults it,
    // and a denied address never reaches a socket.
    {
        Listener l;
        if (!l.start()) {
            report_row_id("SEC-01");
            ++g_total; ++g_skip;
            std::printf("  SKIP SEC-01: could not bind a loopback listener\n");
        } else {
            auto t = make_socket_transport(kDefault);  // DEFAULT policy: loopback denied
            t->begin_connect("127.0.0.1", l.port());
            t->poll();
            check("SEC-01", "the default policy refuses a loopback connect",
                  t->state() == TransportState::Failed);
            check("SEC-02", "the refusal says WHY, naming the policy",
                  t->last_error().find("policy") != std::string::npos &&
                      t->last_error().find("loopback") != std::string::npos);
            check("SEC-03", "a refused connect never reached the listener",
                  l.accept_one(50) < 0);
        }
    }

    // ═══ SEC-DENY — a policy refusal is a VALUE, not a message (GH #161) ═══
    // Both outcomes below are `Failed` with a non-empty `last_error()`, so a
    // host that has to render a deliberate block differently from a network
    // fault can only do it by asking the transport. These rows pin that the
    // answer is right in BOTH directions: a refusal names its rule, and an
    // ordinary failure does not claim to be a refusal.
    //
    // No listener is needed: a denied address never reaches a socket, which is
    // exactly what SEC-03 above proves.
    {
        auto t = make_socket_transport(kDefault);  // DEFAULT policy: loopback denied
        t->begin_connect("127.0.0.1", 9);
        t->poll();
        check("SEC-04",
              "an address-policy refusal reports the rule that refused it, "
              "without anyone parsing last_error()",
              t->state() == TransportState::Failed &&
                  t->denial_reason() == DenyReason::Loopback);

        // Same transport, allowed target this time: the previous verdict must
        // not survive into the new attempt, or the next failure would render as
        // a security block that never happened. RFC 5737 TEST-NET-3, and never
        // polled, so nothing is resolved and no packet leaves the host.
        t->begin_connect("203.0.113.1", 9);
        check("SEC-05", "a fresh request clears the previous refusal verdict",
              t->denial_reason() == DenyReason::None);
    }
    {
        // An ordinary connect failure — nothing listening on a port the kernel
        // just handed back — must report NO deny reason.
        Listener l;
        std::uint16_t dead_port = 0;
        if (l.start()) {
            dead_port = l.port();
            l.stop();
        }
        if (dead_port == 0) {
            report_row_id("SEC-06");
            ++g_total; ++g_skip;
            std::printf("  SKIP SEC-06: could not obtain a closed loopback port\n");
        } else {
            auto t = make_socket_transport(loopback_ok());
            t->begin_connect("127.0.0.1", dead_port);
            for (int waited = 0; waited < 2000; waited += 2) {
                t->poll();
                if (t->state() == TransportState::Failed) break;
                sleep_ms(2);
            }
            check("SEC-06",
                  "a network failure reports no deny reason, so it cannot be "
                  "mistaken for a deliberate block",
                  t->state() == TransportState::Failed &&
                      t->denial_reason() == DenyReason::None);
        }
    }

    // ═══ NET — real loopback I/O against an in-process listener ════════════
    {
        Listener l;
        if (l.start()) {
            auto t = make_socket_transport(loopback_ok());
            check("NET-01", "connect request accepted",
                  t->begin_connect("127.0.0.1", l.port()));
            check("NET-02", "the connect completes through poll() alone",
                  pump_until(*t, TransportState::Connected));
            const int server = l.accept_one(1000);
            check("NET-03", "the listener sees the connection", server >= 0);
            check("NET-04", "peer_address() is the loopback address connected to",
                  t->peer_address() == ipv4(127, 0, 0, 1));

            const char*       payload = "AT+CIPSEND=7\r\n";
            const std::size_t plen    = std::strlen(payload);
            const std::size_t sent =
                t->send(reinterpret_cast<const std::uint8_t*>(payload), plen);
            check("NET-05", "send() accepts the bytes",
                  sent == plen && t->state() == TransportState::Connected);
            check("NET-06", "the server receives exactly what was sent",
                  server >= 0 && read_some(server, plen, 1000) == std::string(payload));

            std::uint8_t rx[64];
            check("NET-07", "recv() with nothing pending returns 0 and stays Connected",
                  t->recv(rx, sizeof(rx)) == 0 &&
                      t->state() == TransportState::Connected);

            const char* reply = "+IPD,4:ping";
            if (server >= 0) {
                const ssize_t w = ::send(server, reply, std::strlen(reply), 0);
                (void)w;
            }
            std::string got;
            for (int waited = 0; waited < 1000 && got.size() < std::strlen(reply);
                 waited += 2) {
                const std::size_t n = t->recv(rx, sizeof(rx));
                got.append(reinterpret_cast<char*>(rx), n);
                if (n == 0) sleep_ms(2);
            }
            check("NET-08", "recv() returns exactly what the server sent",
                  got == std::string(reply));

            if (server >= 0) net_close(server);
            check("NET-09", "a peer close moves the transport to Closed",
                  pump_recv_until_not_connected(*t) &&
                      t->state() == TransportState::Closed);
            check("NET-10", "send/recv after Closed move no bytes",
                  t->send(rx, 1) == 0 && t->recv(rx, sizeof(rx)) == 0);

            // The transport is reusable: a second connect after a close works.
            check("NET-11", "a closed transport accepts a new connect",
                  t->begin_connect("127.0.0.1", l.port()) &&
                      pump_until(*t, TransportState::Connected));
            const int server2 = l.accept_one(1000);
            t->close();
            check("NET-12", "close() on a live connection ends in Closed and the "
                            "server sees EOF",
                  t->state() == TransportState::Closed && server2 >= 0 &&
                      read_some(server2, 1, 500).empty());
            if (server2 >= 0) net_close(server2);
        } else {
            for (const char* id : {"NET-01", "NET-02", "NET-03", "NET-04", "NET-05",
                                   "NET-06", "NET-07", "NET-08", "NET-09", "NET-10",
                                   "NET-11", "NET-12"}) {
                report_row_id(id);
                ++g_total; ++g_skip;
                std::printf("  SKIP %s: could not bind a loopback listener\n", id);
            }
        }
    }

    // ═══ UDPT — real datagram I/O against an in-process UDP peer (GH #198) ═
    //
    // What a stream transport never has to get right, and what these rows are
    // therefore for:
    //   * a datagram "connect" has no handshake, so `Connecting` is skipped
    //     entirely and the reply to AT+CIPSTART is due on the first poll;
    //   * `recv() == 0` is NOT an end of stream, so a quiet socket must not
    //     close the connection;
    //   * one `recv` is one datagram, so two messages come back as two;
    //   * `<local port>` is only provable from the peer's side, in the source
    //     port it observes.
    // The address policy half is deliberately re-asserted here too: UDP would
    // otherwise be a way round a gate that was only ever exercised over TCP.
    {
        UdpPeer peer;
        if (peer.start()) {
            auto t = make_socket_transport(loopback_ok());
            check("UDPT-01", "a UDP connect request is accepted",
                  t->begin_connect("127.0.0.1", peer.port(), Protocol::Udp, 0));
            check("UDPT-02",
                  "...and completes through poll() alone, never passing through Connecting "
                  "- a datagram connect has no handshake to wait for",
                  pump_until(*t, TransportState::Connected));

            const std::string req(48, '\x11');
            check("UDPT-03", "send() puts the whole datagram out, all-or-nothing",
                  t->send(reinterpret_cast<const std::uint8_t*>(req.data()), req.size()) ==
                      req.size());
            check("UDPT-04", "the peer receives exactly that datagram",
                  peer.receive_one(1000) == req);

            std::uint8_t rx[2048];
            check("UDPT-05",
                  "recv() with nothing pending returns 0 and stays Connected - UDP has no "
                  "EOF, so a quiet socket must not close the connection",
                  t->recv(rx, sizeof(rx)) == 0 && t->state() == TransportState::Connected);

            // Two datagrams, sent back to back, must come back as TWO reads of
            // their own lengths — the property a byte stream destroys.
            peer.reply("ONE");
            peer.reply("LONGER-TWO");
            std::vector<std::string> got;
            for (int waited = 0; waited < 1000 && got.size() < 2; waited += 2) {
                const std::size_t n = t->recv(rx, sizeof(rx));
                if (n == 0) { sleep_ms(2); continue; }
                got.emplace_back(reinterpret_cast<char*>(rx), n);
            }
            check("UDPT-06", "two datagrams arrive as two reads with their own boundaries",
                  got.size() == 2 && got[0] == "ONE" && got[1] == "LONGER-TWO");
            check("UDPT-07", "...and the connection is still live afterwards",
                  t->state() == TransportState::Connected);

            // An oversized datagram: the kernel truncates and DISCARDS the
            // rest, and that must not look like a fault.
            peer.reply(std::string(64, 'Z'));
            std::string truncated;
            for (int waited = 0; waited < 1000 && truncated.empty(); waited += 2) {
                const std::size_t n = t->recv(rx, 16);
                if (n == 0) { sleep_ms(2); continue; }
                truncated.assign(reinterpret_cast<char*>(rx), n);
            }
            check("UDPT-08",
                  "a datagram larger than the buffer is truncated to it, not failed",
                  truncated == std::string(16, 'Z') &&
                      t->state() == TransportState::Connected);

            // A GENUINE ZERO-LENGTH DATAGRAM — the one case where `recv`
            // returning 0 is a real received message rather than "nothing
            // here", and the only stimulus that reaches the `eof = stream`
            // branch at all. An empty socket returns EAGAIN, not 0, so
            // UDPT-05 above never touches it: without this row, reporting
            // every UDP 0 as EOF survives the whole suite.
            //
            // The two are indistinguishable from the return value by
            // construction, so the assertion is what happens NEXT: a
            // transport that took it for EOF is Closed and can never deliver
            // again, so a following ordinary datagram is the discriminator.
            peer.reply("");
            for (int waited = 0; waited < 200; waited += 2) {
                t->recv(rx, sizeof(rx));
                sleep_ms(2);
            }
            const bool alive = (t->state() == TransportState::Connected);
            peer.reply("AFTER-EMPTY");
            std::string after;
            for (int waited = 0; waited < 1000 && after.empty(); waited += 2) {
                const std::size_t n = t->recv(rx, sizeof(rx));
                if (n == 0) { sleep_ms(2); continue; }
                after.assign(reinterpret_cast<char*>(rx), n);
            }
            check("UDPT-13",
                  "a zero-length datagram is not an end of stream - the connection survives "
                  "it and still delivers what comes after",
                  alive && after == "AFTER-EMPTY" &&
                      t->state() == TransportState::Connected);

            t->close();
            check("UDPT-09", "close() on a live UDP connection ends in Closed",
                  t->state() == TransportState::Closed);
        } else {
            for (const char* id : {"UDPT-01", "UDPT-02", "UDPT-03", "UDPT-04", "UDPT-05",
                                   "UDPT-06", "UDPT-07", "UDPT-08", "UDPT-09", "UDPT-13"}) {
                report_row_id(id);
                ++g_total; ++g_skip;
                std::printf("  SKIP %s: could not bind a loopback UDP peer\n", id);
            }
        }
    }
    {
        // <local port> is only observable from the far end. Port 0 is asked for
        // first as the control: without it, a row that saw the requested port
        // could not tell binding from coincidence.
        UdpPeer peer;
        if (peer.start()) {
            // A high port: unprivileged, and outside the ephemeral range Linux
            // picks from (32768-60999 by default), so an OS-assigned port
            // cannot land on it by chance and fake a pass. Not one fixed
            // number: a concurrent run would hold it and this bind would fail.
            // The transport's own bind is the probe — no probe-close-rebind gap
            // for another process to fall into: from a per-process start in
            // 20000-29999, take the first port it actually binds. If none
            // binds, `want` stays 0 and the row FAILS.
            std::uint16_t want = 0;
            std::unique_ptr<EspTransport> t;
            const unsigned first = static_cast<unsigned>(net_getpid()) % 10000u;
            for (unsigned i = 0; i < 10000u && want == 0; ++i) {
                const auto port = static_cast<std::uint16_t>(20000u + (first + i) % 10000u);
                auto c = make_socket_transport(loopback_ok());
                if (c->begin_connect("127.0.0.1", peer.port(), Protocol::Udp, port) &&
                    pump_until(*c, TransportState::Connected)) {
                    want = port;
                    t    = std::move(c);
                }
            }
            bool bound = want != 0;
            if (bound) {
                const char ping[] = "P";
                t->send(reinterpret_cast<const std::uint8_t*>(ping), 1);
                bound = peer.receive_one(1000) == "P";
            }
            check("UDPT-10",
                  "AT+CIPSTART's <local port> really binds - the peer sees that source port",
                  bound && peer.peer_source_port() == want);

            auto t2 = make_socket_transport(loopback_ok());
            bool ephemeral =
                t2->begin_connect("127.0.0.1", peer.port(), Protocol::Udp, 0) &&
                pump_until(*t2, TransportState::Connected);
            if (ephemeral) {
                const char ping[] = "Q";
                t2->send(reinterpret_cast<const std::uint8_t*>(ping), 1);
                ephemeral = peer.receive_one(1000) == "Q";
            }
            check("UDPT-11", "...while local port 0 leaves the choice to the OS",
                  ephemeral && peer.peer_source_port() != want &&
                      peer.peer_source_port() != 0);
        } else {
            for (const char* id : {"UDPT-10", "UDPT-11"}) {
                report_row_id(id);
                ++g_total; ++g_skip;
                std::printf("  SKIP %s: could not bind a loopback UDP peer\n", id);
            }
        }
    }
    {
        // THE SECURITY GATE IS NOT PROTOCOL-SPECIFIC, and this row exists so
        // that it cannot quietly become so: the DEFAULT policy (loopback
        // denied) must refuse a UDP target exactly as it refuses a TCP one.
        auto t = make_socket_transport(kDefault);
        t->begin_connect("127.0.0.1", 123, Protocol::Udp, 0);
        for (int i = 0; i < 100 && t->state() != TransportState::Failed; ++i) t->poll();
        check("UDPT-12", "the address policy denies a UDP target just as it denies a TCP one",
              t->state() == TransportState::Failed &&
                  t->denial_reason() == DenyReason::Loopback);
    }

    // ═══ NET-ERR — a refused connect surfaces as Failed, not a hang ════════
    {
        Listener l;
        std::uint16_t dead_port = 0;
        if (l.start()) {
            dead_port = l.port();
            l.stop();  // nothing is listening on dead_port any more
        }
        if (dead_port != 0) {
            auto t = make_socket_transport(loopback_ok());
            t->begin_connect("127.0.0.1", dead_port);
            bool settled = false;
            for (int waited = 0; waited < 2000; waited += 2) {
                t->poll();
                if (t->state() == TransportState::Failed) { settled = true; break; }
                sleep_ms(2);
            }
            check("NET-ERR-01", "a connect to a closed port ends in Failed", settled);
            check("NET-ERR-02", "the failure carries the system's own text for a refused connect, unprefixed",
                  !t->last_error().empty() && t->last_error() == refused_text(), t->last_error());
        } else {
            for (const char* id : {"NET-ERR-01", "NET-ERR-02"}) {
                report_row_id(id);
                ++g_total; ++g_skip;
                std::printf("  SKIP %s: could not obtain a closed loopback port\n", id);
            }
        }
    }

    // ═══ RST — a peer that closes with SO_LINGER(1,0) sends an RST, not a ══
    //           FIN, and the SEVERITY that gets reported for it (GH #176)
    //
    // These rows pin a CLASSIFICATION, not a behaviour, and that is deliberate:
    // the functional path was always right (the bytes arrive, the state settles
    // in Failed, the engine still emits CLOSED), so a row asserting any of that
    // would have passed before the fix and proved nothing. What was wrong was
    // the claim attached to it — a red `error` on the one line a user sees at
    // the end of an otherwise perfect NextSync transfer.
    //
    // The pair is the point. ESP-RST-01 proves the linger-close shape is no
    // longer called an error; ESP-RST-02 proves that is not a blanket
    // downgrade of resets, because a peer that resets WITHOUT having served
    // anything is still one.
    {
        Listener l;
        if (l.start()) {
            auto has_level = [](const std::vector<LogLine>& lines, LogLevel want) {
                for (const auto& e : lines)
                    if (e.first == want) return true;
                return false;
            };
            auto level_of = [](const std::vector<LogLine>& lines, const char* needle) {
                for (const auto& e : lines)
                    if (e.second.find(needle) != std::string::npos) return e.first;
                return LogLevel::Trace;  // "not found" — no row accepts it
            };

            // (a) THE NEXTSYNC TEARDOWN, reproduced exactly: the peer serves a
            //     payload, the guest drains it, and only then does the peer
            //     close with SO_LINGER(1,0) so its close() emits an RST.
            const char* body   = "PAYLOAD";
            const std::size_t blen = std::strlen(body);
            bool drained = false, ended = false;
            const auto served = capture_log(LogLevel::Info, [&] {
                auto t = make_socket_transport(loopback_ok());
                t->begin_connect("127.0.0.1", l.port());
                if (!pump_until(*t, TransportState::Connected)) return;
                const int srv = l.accept_one(1000);
                if (srv < 0) return;
                const ssize_t w = ::send(srv, body, blen, 0);
                (void)w;

                std::uint8_t rx[64];
                std::string  got;
                for (int waited = 0; waited < 2000 && got.size() < blen; waited += 2) {
                    const std::size_t n = t->recv(rx, sizeof(rx));
                    got.append(reinterpret_cast<char*>(rx), n);
                    if (n == 0) sleep_ms(2);
                }
                drained = (got == std::string(body));

                close_with_reset(srv);
                ended = pump_recv_until_not_connected(*t) &&
                        t->state() == TransportState::Failed;
            });
            check("ESP-RST-01",
                  "a peer that RSTs after serving its data is reported at warn, and "
                  "the run carries no error line at all",
                  drained && ended &&
                      level_of(served, "RESET by the peer") == LogLevel::Warn &&
                      !has_level(served, LogLevel::Error),
                  // Sub-conditions, so a failure under load says WHICH one (GH #214:
                  // it failed once under wine with no detail to read).
                  "drained=" + std::to_string(drained) + " ended=" + std::to_string(ended) +
                      " reset_level=" + std::to_string(static_cast<int>(level_of(served, "RESET by the peer"))) +
                      " error_logged=" + std::to_string(has_level(served, LogLevel::Error)) +
                      " log=" + [&] {
                          std::string all;
                          for (const auto& e : served)
                              all += "{" + std::to_string(static_cast<int>(e.first)) + ":" + e.second + "}";
                          return all;
                      }());

            // (b) THE GUARD. A peer that resets having served NOTHING is a
            //     failed exchange on any reading — a rejecting server, a crash
            //     on accept, a firewall — and must still be loud. This is what
            //     stops (a) from being implemented as "resets are fine now".
            bool aborted = false;
            const auto unserved = capture_log(LogLevel::Info, [&] {
                auto t = make_socket_transport(loopback_ok());
                t->begin_connect("127.0.0.1", l.port());
                if (!pump_until(*t, TransportState::Connected)) return;
                const int srv = l.accept_one(1000);
                if (srv < 0) return;
                close_with_reset(srv);
                aborted = pump_recv_until_not_connected(*t) &&
                          t->state() == TransportState::Failed;
            });
            check("ESP-RST-02",
                  "a peer that RSTs having served nothing is still an error",
                  aborted && has_level(unserved, LogLevel::Error));

            // (c) THE REPEAT (GH #326). Oracle: Microsoft's recv reference ("If
            //     the connection has been reset, a recv will fail with the error
            //     WSAECONNRESET") and, on POSIX, tcp_recvmsg reporting sk_err.
            //     Every abortive close must be a reset, none an orderly close.
            //     On Linux/macOS this pins the deterministic path. Under wine
            //     it is a STATISTICAL guard: wine 11.0 sometimes returns the
            //     reset as a 0-byte read first (per-close rate measured 0.2%
            //     idle, 0.6% loaded), so without the shim's MSG_PEEK confirm one
            //     run catches it with probability ~63% (idle) to ~95% (loaded).
            //     The fix itself is deterministic.
            int setup_bad = 0, wrong = 0, first_bad = -1;
            std::string first_bad_text, unserved_ref;
            (void)capture_log(LogLevel::Info, [&] {
                for (int i = 0; i < 500; ++i) {
                    auto t = make_socket_transport(loopback_ok());
                    t->begin_connect("127.0.0.1", l.port());
                    if (!pump_until(*t, TransportState::Connected)) { ++setup_bad; continue; }
                    const int srv = l.accept_one(1000);
                    if (srv < 0) { ++setup_bad; continue; }
                    const bool served = (i % 2 == 0);
                    if (served) {
                        const char* pl = "PAY";
                        const ssize_t w = ::send(srv, pl, 3, 0);
                        (void)w;
                        std::uint8_t rx[16];
                        std::size_t  got = 0;
                        for (int waited = 0; waited < 2000 && got < 3; waited += 2) {
                            const std::size_t n = t->recv(rx, sizeof(rx));
                            got += n;
                            if (n == 0) sleep_ms(2);
                        }
                    }
                    close_with_reset(srv);
                    const bool ended = pump_recv_until_not_connected(*t);
                    const bool failed = ended && t->state() == TransportState::Failed;
                    // Served: the text is note_peer_reset's. Unserved: it is
                    // "recv failed: " + the shim's reason, so it must carry a
                    // reason and be the same on every such try (a raced reset
                    // that lost its reason would differ or be empty).
                    bool text_ok = true;
                    if (served) {
                        text_ok = t->last_error().find("reset by the peer") != std::string::npos;
                    } else {
                        const std::string le = t->last_error();
                        const std::string pre = "recv failed: ";
                        if (unserved_ref.empty()) unserved_ref = le;
                        text_ok = le.compare(0, pre.size(), pre) == 0 &&
                                  le.size() > pre.size() && le == unserved_ref;
                    }
                    if (!failed || !text_ok) {
                        if (++wrong == 1) {
                            first_bad = i;
                            first_bad_text = "state=" +
                                std::to_string(static_cast<int>(t->state())) +
                                " last_error=" + t->last_error();
                        }
                    }
                }
            });
            check("ESP-RST-03",
                  "across 500 abortive closes a peer RST is reported as a reset "
                  "every time, never as an orderly close",
                  setup_bad == 0 && wrong == 0,
                  "setup_failures=" + std::to_string(setup_bad) +
                      " wrong_outcomes=" + std::to_string(wrong) +
                      " first_bad=" + std::to_string(first_bad) + " " + first_bad_text +
                      " unserved_ref='" + unserved_ref + "'");
        } else {
            for (const char* id : {"ESP-RST-01", "ESP-RST-02", "ESP-RST-03"}) {
                report_row_id(id);
                ++g_total; ++g_skip;
                std::printf("  SKIP %s: could not bind a loopback listener\n", id);
            }
        }
    }

    // ═══ ASYNC — name resolution runs OFF the calling thread ═══════════════
    //
    // The SIG rows, which fork(), live in esp_sigpipe_test (a POSIX-only suite),
    // so no process that runs these resolver threads ever forks.
    //
    // What is being proved is the thing the synchronous version got wrong: a
    // lookup no longer blocks whoever calls poll(), so a Reset, a quit or a
    // close() during an AT+CIPSTART returns at once instead of waiting out the
    // resolver — and the AT+CIPSTART deadline finally covers resolution.
    {
        Listener l;
        if (l.start()) {
            // (01) An IP LITERAL STAYS SYNCHRONOUS. The resolver installed here
            //      fails loudly if it is called at all, and one poll() has to be
            //      enough to leave Resolving — both halves of "no thread was
            //      involved".
            {
                fake_dns::literal_leak.store(false);
                auto t = make_socket_transport(loopback_ok(), fake_dns::never);
                t->begin_connect("127.0.0.1", l.port());
                t->poll();
                const TransportState after_one_poll = t->state();
                check("ASYNC-01",
                      "an IP literal resolves synchronously in the first poll() and "
                      "never reaches the resolver",
                      !fake_dns::literal_leak.load() &&
                          after_one_poll != TransportState::Resolving);
                t->close();
                const int srv = l.accept_one(200);
                if (srv >= 0) net_close(srv);
            }

            // (11) THE poll() THAT STARTS THE LOOKUP IS ITSELF BOUNDED. Every
            //      other timing row here measures a call made AFTER the lookup
            //      is already under way, which leaves the most important call
            //      of all untimed: the one that hands the name to the resolver.
            //      Replacing `detach()` with `join()` puts the whole stall
            //      inside THIS call and leaves a populated job behind, so the
            //      later rows time an operation that no longer has anything to
            //      wait for and pass while the emulator froze one call earlier.
            //      (Found in review, not by me — the rows below were written
            //      measuring the wrong side of the operation they are named
            //      for.)
            {
                fake_dns::gate.store(false);
                const int entered0   = fake_dns::entered.load();
                const int completed0 = fake_dns::completed.load();

                auto t = make_socket_transport(loopback_ok(), fake_dns::gated);
                t->begin_connect("first-poll.test", l.port());

                const auto t0 = std::chrono::steady_clock::now();
                t->poll();  // THE call that starts the lookup
                const long first_poll_ms = since_ms(t0);

                // ...and it really did start one, so the measurement is of a
                // genuine lookup rather than of a no-op.
                const bool started = wait_until(
                    [&] { return fake_dns::entered.load() > entered0; }, 2000);
                check("ASYNC-11",
                      "the poll() that STARTS a lookup returns immediately instead of "
                      "waiting it out",
                      first_poll_ms < 100 && started &&
                          t->state() == TransportState::Resolving);

                // GH #356: open the gate and wait for THIS lookup to finish, so
                // it cannot complete during a later row and be counted there.
                fake_dns::gate.store(true);
                check("ASYNC-11a",
                      "...and once the gate opens that lookup runs to the end here, "
                      "so no later row's completion count includes it (GH #356)",
                      wait_until([&] { return fake_dns::completed.load() > completed0; },
                                 2000));
            }

            // (02..04) A NAME goes to the resolver thread. The gate is held shut,
            //      so the lookup is provably outstanding while poll() is hammered.
            {
                fake_dns::gate.store(false);
                fake_dns::off_thread.store(false);
                const int entered0 = fake_dns::entered.load();

                auto t = make_socket_transport(loopback_ok(), fake_dns::gated);
                t->begin_connect("gated.test", l.port());
                t->poll();  // starts the lookup
                const bool in_flight = wait_until(
                    [&] { return fake_dns::entered.load() > entered0; }, 2000);

                // 200 polls while the resolver is parked. If poll() waited for
                // the lookup this loop could not finish at all — the gate is
                // still shut and stays shut for another 5 s.
                const auto t0 = std::chrono::steady_clock::now();
                for (int i = 0; i < 200; ++i) t->poll();
                const long poll_ms = since_ms(t0);
                check("ASYNC-02",
                      "200 poll()s during an outstanding lookup return promptly and "
                      "leave the transport in Resolving",
                      in_flight && poll_ms < 100 &&
                          t->state() == TransportState::Resolving);
                check("ASYNC-03", "the lookup ran on a thread other than the caller's",
                      fake_dns::off_thread.load());

                fake_dns::gate.store(true);  // let it answer
                const bool connected = pump_until(*t, TransportState::Connected, 3000);
                const int  srv       = l.accept_one(1000);
                check("ASYNC-04",
                      "opening the gate completes the connect through the async path, "
                      "to the address the resolver returned",
                      connected && srv >= 0 && t->peer_address() == ipv4(127, 0, 0, 1));
                if (srv >= 0) net_close(srv);
            }

            // (05) THE SECURITY GATE STILL BITES, and it bites the RESOLVED
            //      address. The name says nothing; the resolver answers
            //      127.0.0.1; the DEFAULT policy denies loopback. Refusal must
            //      happen on this thread, after the result is consumed, and
            //      nothing may reach the listener.
            {
                fake_dns::gate.store(true);  // answer immediately
                auto t = make_socket_transport(kDefault, fake_dns::gated);
                t->begin_connect("innocent-looking.test", l.port());
                bool refused = false;
                for (int waited = 0; waited < 3000 && !refused; waited += 2) {
                    t->poll();
                    if (t->state() == TransportState::Failed) refused = true;
                    else sleep_ms(2);
                }
                check("ASYNC-05",
                      "the address policy is enforced on the RESOLVED address, and the "
                      "refused connect never reached the listener",
                      refused && t->last_error().find("policy") != std::string::npos &&
                          t->last_error().find("loopback") != std::string::npos &&
                          l.accept_one(50) < 0);
            }

            // (06) ABANDONING a lookup is immediate, and its late answer is
            //      never consumed. This is the other half of the security
            //      argument: a result produced for one request can never be
            //      applied to a later state of the transport.
            {
                fake_dns::gate.store(false);
                const int entered0   = fake_dns::entered.load();
                const int completed0 = fake_dns::completed.load();

                auto t = make_socket_transport(loopback_ok(), fake_dns::gated);
                t->begin_connect("abandoned.test", l.port());
                t->poll();
                const bool in_flight = wait_until(
                    [&] { return fake_dns::entered.load() > entered0; }, 2000);

                // Captured BEFORE the close: the row is only meaningful if the
                // transport is genuinely still waiting on the lookup at that
                // moment. A synchronous resolve cannot be in this state at all
                // — its stall lands inside poll() instead — so asserting it is
                // what stops this row passing vacuously against one.
                const bool still_resolving = (t->state() == TransportState::Resolving);

                const auto t0 = std::chrono::steady_clock::now();
                t->close();  // mid-lookup
                const long close_ms = since_ms(t0);

                fake_dns::gate.store(true);  // the abandoned lookup answers NOW
                const bool abandoned_finished = wait_until(
                    [&] { return fake_dns::completed.load() > completed0; }, 2000);
                for (int i = 0; i < 50; ++i) t->poll();
                check("ASYNC-06",
                      "close() during a lookup returns at once and the late result "
                      "never resurrects the transport",
                      in_flight && still_resolving && close_ms < 100 &&
                          t->state() == TransportState::Closed && l.accept_one(50) < 0);
                // GH #356: the answer arrives after the gate opens; a lookup
                // that overshoots the wait would complete inside a later row.
                check("ASYNC-06a",
                      "...and the abandoned lookup ran to the end here, so no later "
                      "row's completion count includes it (GH #356)",
                      abandoned_finished);

                // (10) ...AND THE ABANDONED RESULT IS NEVER APPLIED TO THE NEXT
                //      REQUEST. This is the row that makes release() dropping
                //      the job load-bearing rather than tidy: the transport is
                //      reused for a DIFFERENT address, and the answer the
                //      orphaned lookup produced (127.0.0.1, already published
                //      by now) must not be what it connects to. A stale block
                //      still attached would be consumed by the very first
                //      poll(), silently substituting one host for another.
                t->begin_connect("127.0.0.2", l.port());
                t->poll();
                check("ASYNC-10",
                      "a lookup abandoned by close() is never applied to the next "
                      "connect",
                      t->peer_address() == ipv4(127, 0, 0, 2));
                t->close();
            }

            // (07..08) DESTROYING a transport mid-lookup — the shape
            //      emulator_cold_boot()'s `emu.~Emulator()` produces on Reset,
            //      and the case that measured 2000 ms before this change. The
            //      destructor must return at once, AND the orphaned thread must
            //      go on to finish safely: the result block is jointly owned, so
            //      it outlives the transport rather than dangling. The
            //      memory-safety half of that is what an ASan/TSan run of this
            //      suite would check (jnext has no sanitizer build); the row
            //      itself proves the sequence happens.
            {
                fake_dns::gate.store(false);
                const int entered0 = fake_dns::entered.load();

                auto t = make_socket_transport(loopback_ok(), fake_dns::gated);
                t->begin_connect("orphaned.test", l.port());
                t->poll();
                const bool in_flight = wait_until(
                    [&] { return fake_dns::entered.load() > entered0; }, 2000);

                // Same guard as ASYNC-06, and sampled at the same instant: the
                // lookup must still be outstanding when the destructor runs, or
                // the row measures nothing.
                const bool still_resolving = (t->state() == TransportState::Resolving);
                const int  completed_before_destroy = fake_dns::completed.load();

                const auto t0 = std::chrono::steady_clock::now();
                t.reset();  // ~SocketTransport() with the lookup still parked
                const long destroy_ms = since_ms(t0);
                check("ASYNC-07",
                      "destroying a transport mid-lookup returns immediately instead "
                      "of waiting out the resolver",
                      in_flight && still_resolving && destroy_ms < 100);

                fake_dns::gate.store(true);
                // The increment must land AFTER the destructor: that is the
                // claim — the result block outlives the transport that started
                // it, so the thread finishes writing into memory that is still
                // alive. (Whether that write is legal is what an ASan/TSan run
                // of this suite would prove; this row proves it happens at all.)
                const bool finished_after_destroy = wait_until(
                    [&] { return fake_dns::completed.load() > completed_before_destroy; },
                    3000);
                check("ASYNC-08",
                      "...and the orphaned lookup runs to completion AFTER it, into a "
                      "result block that outlived the transport",
                      finished_after_destroy);
            }

            // (09) THE AT+CIPSTART DEADLINE NOW BOUNDS NAME RESOLUTION. Design
            //      simplification 6(a) recorded the opposite — the deadline is
            //      checked in AtEnginenet_poll(), which a synchronous getaddrinfo
            //      never returned from in time to be checked. With the lookup on
            //      its own thread the check runs, so a resolver that never
            //      answers is answered ERROR on OUR schedule.
            //
            //      The gate is deliberately left SHUT for the whole row: this
            //      resolver would take 5 s to give up, and the deadline is 150
            //      ms. Reverting to a synchronous resolve makes the very first
            //      poll() take those 5 s and the row fails on elapsed time.
            {
                fake_dns::gate.store(false);
                const int entered0 = fake_dns::entered.load();
                auto tr = make_socket_transport(loopback_ok(), fake_dns::gated);
                AtEngine eng(*tr);
                eng.set_connect_timeout(std::chrono::milliseconds(150));

                std::string guest;
                eng.set_output([&guest](std::uint8_t b) {
                    guest.push_back(static_cast<char>(b));
                });
                for (unsigned char c :
                     std::string("AT+CIPSTART=\"TCP\",\"never-answers.test\",80\r\n"))
                    eng.receive(c);

                const auto t0        = std::chrono::steady_clock::now();
                bool       got_error = false;
                for (int waited = 0; waited < 4000 && !got_error; waited += 2) {
                    eng.poll();
                    for (int k = 0; k < 256 && eng.wants_tick(); ++k) eng.tick(1, 1);
                    if (guest.find("ERROR") != std::string::npos) got_error = true;
                    else sleep_ms(2);
                }
                const long ms = since_ms(t0);
                check("ASYNC-09",
                      "AT+CIPSTART's deadline bounds NAME RESOLUTION, not just the "
                      "TCP handshake",
                      got_error && ms < 1500);

                // GH #356: the ERROR above is answered on the deadline whether
                // or not a lookup exists, so assert the worker really reached
                // the resolver (and no later row counts it as its own).
                check("ASYNC-09a",
                      "...and the lookup the deadline cut short really reached the "
                      "resolver: the ERROR answered a running lookup, not a lost one "
                      "(GH #356)",
                      wait_until([&] { return fake_dns::entered.load() > entered0; },
                                 2000));
            }

            // (12) A THROWING RESOLVER MUST NOT ABORT THE PROCESS. `ResolveFn`
            //      is a public seam documented for consumers with their own
            //      resolver, and an exception escaping a std::thread entry
            //      point is `std::terminate` — not an error a caller can
            //      handle, a process abort. It has to degrade to a failed
            //      lookup instead, and the addresses the resolver managed to
            //      append before throwing must be DISCARDED rather than
            //      connected to.
            //
            //      NOTE THE FAILURE MODE: without the guard this row does not
            //      print FAIL, the whole suite dies with SIGABRT — which the
            //      harness reports as a crashed suite, i.e. loudly. It is
            //      deliberately not forked (the way SIG-01/02 are): resolver
            //      threads from the rows above are still parked at this point,
            //      and forking with threads alive risks a child-side allocator
            //      deadlock, which would be a worse test than no test.
            {
                const int entered0 = fake_dns::entered.load();
                auto t = make_socket_transport(loopback_ok(),
                                               fake_dns::throws_after_appending);
                t->begin_connect("throwing.test", l.port());
                bool settled = false;
                for (int waited = 0; waited < 3000 && !settled; waited += 2) {
                    t->poll();
                    if (t->state() == TransportState::Failed) settled = true;
                    else sleep_ms(2);
                }
                check("ASYNC-12",
                      "a throwing resolver degrades to a failed lookup instead of "
                      "aborting the process, and its half-built address list is "
                      "discarded",
                      settled && fake_dns::entered.load() > entered0 &&
                          t->last_error().find("threw") != std::string::npos &&
                          l.accept_one(50) < 0);
            }

            // Leave no resolver thread parked at exit.
            fake_dns::gate.store(true);
            sleep_ms(20);
        } else {
            for (const char* id : {"ASYNC-01", "ASYNC-02", "ASYNC-03", "ASYNC-04",
                                   "ASYNC-05", "ASYNC-06", "ASYNC-06a", "ASYNC-07", "ASYNC-08", "ASYNC-10",
                                   "ASYNC-11", "ASYNC-11a", "ASYNC-12",
                                   "ASYNC-09", "ASYNC-09a"})
                skip(id, "could not bind a loopback listener");
        }
    }

    // ═══ XPT-ACK — the immediate-ACK knob of a DEBUGGER client's link (GH #591) ═══
    //
    // ORACLE. A kernel's TCP_QUICKACK is not sticky and getsockopt cannot be read back reliably, so the platform shim
    // counts the times it APPLIED the option (`tcp_ack_applied`): Linux applies TCP_QUICKACK after every recv that
    // returned data; Windows applies SIO_TCP_SET_ACK_FREQUENCY once per connection (wine may refuse it: not fatal);
    // macOS has neither. The count is a delta around the call under test.
    {
        Listener l;
        if (l.start()) {
            const auto talk = [&](bool knob, bool set, unsigned& at_connect, unsigned& at_recv, std::string& got) {
                auto t = make_socket_transport(loopback_ok());
                const unsigned c0 = net::tcp_ack_applied();
                if (set) t->set_ack_every_segment(knob);
                t->begin_connect("127.0.0.1", l.port());
                const bool up = pump_until(*t, TransportState::Connected);
                const int srv = l.accept_one(500);
                at_connect = net::tcp_ack_applied() - c0;
                if (up && srv >= 0) {
                    const ssize_t w = ::send(srv, "abc", 3, 0);
                    (void)w;
                    std::uint8_t rx[16];
                    const unsigned r0 = net::tcp_ack_applied();
                    for (int waited = 0; waited < 1000 && got.empty(); waited += 2) {
                        const std::size_t n = t->recv(rx, sizeof(rx));
                        got.append(reinterpret_cast<char*>(rx), n);
                        if (n == 0) sleep_ms(2);
                    }
                    at_recv = net::tcp_ack_applied() - r0;
                }
                if (srv >= 0) net_close(srv);
                return up;
            };
#ifdef __linux__
            const unsigned want_recv_on = 1;
#else
            const unsigned want_recv_on = 0;
#endif
            unsigned c_on = 9, r_on = 9, c_off = 9, r_off = 9, c_def = 9, r_def = 9;
            std::string g_on, g_off, g_def;
            const bool up_on  = talk(true, true, c_on, r_on, g_on);
            const bool up_off = talk(false, true, c_off, r_off, g_off);
            const bool up_def = talk(false, false, c_def, r_def, g_def);
            check("XPT-ACK-01", "knob on: a recv that returned data applies the platform's per-recv immediate ACK (Linux TCP_QUICKACK: exactly once; "
                                "elsewhere none); knob off: never; the bytes arrive either way",
                  up_on && up_off && g_on == "abc" && g_off == "abc" && r_on == want_recv_on && r_off == 0,
                  "on " + std::to_string(r_on) + " want " + std::to_string(want_recv_on) + " off " + std::to_string(r_off));
            check("XPT-ACK-02", "a transport nobody set the knob on (the shape of an emulated ESP-01's guest connection) applies nothing at connect "
                                "or recv, on every platform",
                  up_def && g_def == "abc" && c_def == 0 && r_def == 0 && c_off == 0 && r_off == 0,
                  "default " + std::to_string(c_def) + "/" + std::to_string(r_def) + " off " + std::to_string(c_off) + "/" + std::to_string(r_off));
            {   // XPT-ACK-04: a recv that returns nothing applies nothing; the recv that returns data applies it exactly once
                auto t = make_socket_transport(loopback_ok());
                t->set_ack_every_segment(true);
                t->begin_connect("127.0.0.1", l.port());
                const bool up = pump_until(*t, TransportState::Connected);
                const int srv = l.accept_one(500);
                std::uint8_t rx[16];
                const unsigned a0 = net::tcp_ack_applied();
                const std::size_t none = t->recv(rx, sizeof(rx));
                const unsigned after_empty = net::tcp_ack_applied() - a0;
                if (srv >= 0) { const ssize_t w = ::send(srv, "xyz", 3, 0); (void)w; }
                std::size_t got = 0;
                for (int waited = 0; waited < 1000 && got == 0; waited += 2) {
                    got = t->recv(rx, sizeof(rx));
                    if (got == 0) sleep_ms(2);
                }
                const unsigned after_data = net::tcp_ack_applied() - a0;
                if (srv >= 0) net_close(srv);
                check("XPT-ACK-04", "a recv that returned no bytes applies no immediate ACK; the recv that returned data applies it once on Linux (none elsewhere)",
                      up && none == 0 && got == 3 && after_empty == 0 && after_data == want_recv_on,
                      "empty " + std::to_string(after_empty) + " data " + std::to_string(after_data));
            }
#ifdef _WIN32
            // wine may refuse the ioctl: attempted once at connect, a refusal is not fatal (the connection works)
            check("XPT-ACK-03", "knob on, Windows: SIO_TCP_SET_ACK_FREQUENCY is attempted once at connect (applied 0 or 1 times, a refusal is not "
                                "fatal) and the connection carries data",
                  up_on && g_on == "abc" && c_on <= 1, "applied at connect " + std::to_string(c_on));
#else
            check("XPT-ACK-03", "knob on, not Windows: nothing is applied at connect and the connection carries data",
                  up_on && g_on == "abc" && c_on == 0, "applied at connect " + std::to_string(c_on));
#endif
        } else {
            for (const char* id : {"XPT-ACK-01", "XPT-ACK-02", "XPT-ACK-03", "XPT-ACK-04"}) skip(id, "could not bind a loopback listener");
        }
    }

    // ═══ IPP — parse_ip, the inverse of to_string (GH #210) ════════════════
    //
    // Pure and hermetic: `AI_NUMERICHOST` never touches the network. It is the
    // one function a host uses to turn a configured bind address into an
    // `IpAddress`, so what it REFUSES matters as much as what it accepts.
    {
        IpAddress ip;
        check("IPP-01", "a dotted quad parses to the address it spells",
              parse_ip("127.0.0.1", ip) && ip == ipv4(127, 0, 0, 1));
        check("IPP-02", "the wildcard parses", parse_ip("0.0.0.0", ip) && ip == ipv4(0, 0, 0, 0));
        check("IPP-03", "an IPv6 literal parses, elision and all",
              parse_ip("::1", ip) && ip.family == IpFamily::V6 && ip.bytes[15] == 1);
        check("IPP-04",
              "a NAME is refused rather than resolved - a bind address that could "
              "depend on DNS is one that could change under the user",
              !parse_ip("localhost", ip));
        check("IPP-05", "so is an empty string", !parse_ip("", ip));
        check("IPP-06", "and so is a malformed quad", !parse_ip("300.1.2.3", ip));
        check("IPP-07", "round trip: to_string(parse_ip(x)) == x",
              parse_ip("10.11.12.13", ip) && to_string(ip) == "10.11.12.13");
    }

    // ═══ LSN — the real listening socket (GH #210) ═════════════════════════
    //
    // The inbound half against REAL sockets, which is the half `esp_at_test`
    // cannot reach: it drives a fake listener, so nothing there proves that a
    // port is bound, that accept is non-blocking, or — the row that carries the
    // security decision — that binding loopback really does exclude every other
    // address this host answers on.
    {
        std::unique_ptr<EspListener> l = make_socket_listener(ipv4(127, 0, 0, 1));
        if (l && l->open(0)) {
            check("LSN-01", "open(0) binds and reports the port the OS chose",
                  l->listening() && l->port() != 0);
            check("LSN-02",
                  "accept() with nothing pending returns null rather than waiting",
                  l->accept() == nullptr);

            const int client = dial("127.0.0.1", l->port());
            check("LSN-03", "a real client can connect", client >= 0);
            std::unique_ptr<EspTransport> accepted = pump_accept(*l);
            check("LSN-04", "poll() + accept() yield a transport, already Connected",
                  accepted != nullptr && accepted->state() == TransportState::Connected);
            check("LSN-05", "whose peer_address() is the client's",
                  accepted != nullptr && accepted->peer_address() == ipv4(127, 0, 0, 1));

            if (accepted != nullptr && client >= 0) {
                // THE NON-BLOCKING CONTRACT, on the socket the ACCEPT produced
                // rather than on one `open_nonblocking` made. Linux does not
                // inherit O_NONBLOCK across accept (BSD does), so this is the
                // one place a platform assumption could leave a blocking socket
                // in the engine's hands — where the worker would park in
                // `recv` and hand that duration to whoever destroys the
                // wrapper. Read nothing, from a peer that has sent nothing.
                //
                // A BLOCKING SOCKET MAKES THIS ROW HANG rather than fail, and
                // there is no cleaner detection available: the interface
                // deliberately exposes no native handle, so the only way to ask
                // "is this non-blocking" is to do something that would block.
                // `run-unit-tests.sh` bounds every suite with `timeout` and
                // reports rc 124 as a failure, so the hang is loud.
                std::uint8_t idle[64];
                check("LSN-21",
                      "recv() on the accepted transport with nothing pending returns 0 "
                      "at once and stays Connected - the accepted socket really is "
                      "non-blocking",
                      accepted->recv(idle, sizeof(idle)) == 0 &&
                          accepted->state() == TransportState::Connected);

                const char* out  = "\r\n1,CONNECT\r\n";
                const std::size_t olen = std::strlen(out);
                check("LSN-06", "guest -> peer: send() on the accepted transport",
                      accepted->send(reinterpret_cast<const std::uint8_t*>(out), olen) == olen);
                check("LSN-07", "...and the client receives exactly those bytes",
                      read_some(client, olen, 1000) == std::string(out));

                const char* in = "DZRP";
                check("LSN-08", "peer -> guest: the client can send",
                      ::send(client, in, 4, 0) == 4);
                std::uint8_t buf[64];
                std::size_t  got = 0;
                for (int i = 0; i < 500 && got == 0; ++i) {
                    got = accepted->recv(buf, sizeof(buf));
                    if (got == 0) sleep_ms(2);
                }
                check("LSN-09", "...and recv() on the accepted transport yields them",
                      got == 4 && std::string(reinterpret_cast<char*>(buf), got) == "DZRP");

                net_close(client);
                check("LSN-10", "a client close moves the accepted transport to Closed",
                      pump_recv_until_not_connected(*accepted) &&
                          accepted->state() == TransportState::Closed);
            } else {
                for (const char* id : {"LSN-21", "LSN-06", "LSN-07", "LSN-08", "LSN-09",
                                       "LSN-10"})
                    skip(id, "no accepted connection to drive");
                if (client >= 0) net_close(client);
            }

            // ONE AT A TIME. The second connection stays in the kernel's listen
            // backlog until the first has been taken, which is what stops an
            // unattended listener allocating a transport per inbound SYN.
            const int a = dial("127.0.0.1", l->port());
            const int b = dial("127.0.0.1", l->port());
            l->poll();
            l->poll();
            std::unique_ptr<EspTransport> first = l->accept();
            check("LSN-11", "two connects, but poll() parks only one",
                  first != nullptr && l->accept() == nullptr);
            check("LSN-12", "...and the second is taken by the NEXT poll",
                  pump_accept(*l) != nullptr);
            if (a >= 0) net_close(a);
            if (b >= 0) net_close(b);

            const std::uint16_t was = l->port();
            l->close();
            check("LSN-13", "close() stops listening", !l->listening() && l->port() == 0);
            {
                // The port is genuinely released — the strongest available
                // statement that nothing outlives AT+CIPSERVER=0.
                std::unique_ptr<EspListener> again = make_socket_listener(ipv4(127, 0, 0, 1));
                check("LSN-14", "...and the port can be bound again",
                      again != nullptr && again->open(was) && again->listening());
            }
        } else {
            for (const char* id : {"LSN-01", "LSN-02", "LSN-03", "LSN-04", "LSN-05",
                                   "LSN-06", "LSN-07", "LSN-08", "LSN-09", "LSN-10",
                                   "LSN-11", "LSN-12", "LSN-13", "LSN-14"})
                skip(id, "could not bind a loopback listener");
        }
    }

    // ═══ LSN-ERR — a bind that cannot happen must FAIL, never widen ════════
    {
        std::unique_ptr<EspListener> held = make_socket_listener(ipv4(127, 0, 0, 1));
        if (held && held->open(0)) {
            // SO_REUSEADDR does not make two LIVE listeners on one address
            // legal — that would need SO_REUSEPORT, which is deliberately not
            // set — so this is a genuine conflict rather than a TIME_WAIT one.
            std::unique_ptr<EspListener> clash = make_socket_listener(ipv4(127, 0, 0, 1));
            check("LSN-15", "a port already in use is refused",
                  clash != nullptr && !clash->open(held->port()));
            check("LSN-16", "...with a reason, and nothing listening",
                  clash != nullptr && !clash->listening() && !clash->last_error().empty());
        } else {
            for (const char* id : {"LSN-15", "LSN-16"})
                skip(id, "could not bind a loopback listener");
        }

        // TEST-NET-1 (RFC 5737) is not an address of this machine, so the bind
        // cannot succeed. It must be a refusal rather than a fall back to the
        // wildcard, which is the failure mode design doc §13.4 exists to
        // prevent.
        std::unique_ptr<EspListener> nowhere = make_socket_listener(ipv4(192, 0, 2, 1));
        check("LSN-17", "an address that is not local is refused",
              nowhere != nullptr && !nowhere->open(0));
        check("LSN-18", "...and does not silently become the wildcard",
              nowhere != nullptr && !nowhere->listening() && nowhere->port() == 0);
    }

    // ═══ LSN-BIND — the loopback default is a real boundary ════════════════
    //
    // THE ROW THE SECURITY DECISION RESTS ON. Everything else about the bind
    // address is configuration; this is the pair that says the configuration
    // means something — a loopback-bound server is unreachable through the
    // host's own LAN address, and the widened form is reachable through it.
    {
        const std::string lan = local_rfc1918();
        if (!lan.empty()) {
            std::unique_ptr<EspListener> local = make_socket_listener(ipv4(127, 0, 0, 1));
            if (local && local->open(0)) {
                const int through_lan = dial(lan, local->port());
                check("LSN-19",
                      "a listener bound to 127.0.0.1 is NOT reachable through this "
                      "host's LAN address - the default really confines it",
                      through_lan < 0);
                if (through_lan >= 0) net_close(through_lan);
            } else {
                skip("LSN-19", "could not bind a loopback listener");
            }

            std::unique_ptr<EspListener> wide = make_socket_listener(ipv4(0, 0, 0, 0));
            if (wide && wide->open(0)) {
                const int through_lan = dial(lan, wide->port());
                check("LSN-20",
                      "...and --esp-listen-address 0.0.0.0 IS, so widening is a real "
                      "act and not a no-op",
                      through_lan >= 0 && pump_accept(*wide) != nullptr);
                if (through_lan >= 0) net_close(through_lan);
            } else {
                skip("LSN-20", "could not bind the wildcard address");
            }
        } else {
            for (const char* id : {"LSN-19", "LSN-20"})
                skip(id, "this host has no RFC1918 address to test the boundary against");
        }
    }

    // ══ SocketResolver — the standalone lookup behind AT+CIPDOMAIN (GH #154) ══
    //
    // It shares `launch_resolve` with the transport, so the thread-lifetime
    // properties the ASYNC rows above prove are not re-proved here. What IS
    // proved here is everything the sharing does NOT give for free: the policy
    // verdict on an address nobody dials, the literal fast path, one-at-a-time,
    // and that a lookup can be abandoned mid-flight.
    {
        {   auto r = make_socket_resolver(kDefault);
            check("RSLV-01", "a fresh resolver is Idle and holds no error",
                  r->state() == ResolveState::Idle && r->last_error().empty()); }

        {   auto r = make_socket_resolver(kDefault);
            const bool refused = r->begin("");
            check("RSLV-02", "an empty host is REFUSED outright, leaving the state untouched",
                  !refused && r->state() == ResolveState::Idle); }

        {   fake_dns::literal_leak.store(false);
            auto r = make_socket_resolver(loopback_ok(), fake_dns::never);
            const bool ok = r->begin("127.0.0.1");
            r->poll();
            check("RSLV-03",
                  "an IP literal resolves synchronously, and the injected resolver is never "
                  "consulted for one",
                  ok && r->state() == ResolveState::Done && !fake_dns::literal_leak.load() &&
                      to_string(r->address()) == "127.0.0.1"); }

        {   // THE LAUNDERING GUARD. Without the policy on this path, a guest
            // could ask AT+CIPDOMAIN for an address the transport would refuse
            // to dial and get it handed straight back.
            auto r = make_socket_resolver(kDefault);  // loopback DENIED
            r->begin("127.0.0.1");
            r->poll();
            check("RSLV-04",
                  "a literal the policy denies FAILS rather than being echoed back - the "
                  "command cannot launder a refused address",
                  r->state() == ResolveState::Failed &&
                      r->denial_reason() != DenyReason::None); }

        {   fake_dns::gate.store(true);
            auto r = make_socket_resolver(kDefault, fake_dns::gated);  // answers 127.0.0.1
            r->begin("points-at-loopback.test");
            const bool settled = wait_until(
                [&] { r->poll(); return r->state() != ResolveState::Resolving; }, 4000);
            check("RSLV-05",
                  "a NAME that resolves to a denied address is refused on the address, not "
                  "on the name",
                  settled && r->state() == ResolveState::Failed &&
                      r->denial_reason() != DenyReason::None); }

        {   fake_dns::gate.store(true);
            fake_dns::off_thread.store(false);
            auto r = make_socket_resolver(loopback_ok(), fake_dns::gated);
            r->begin("allowed.test");
            const bool settled = wait_until(
                [&] { r->poll(); return r->state() != ResolveState::Resolving; }, 4000);
            check("RSLV-06", "an allowed name reaches Done carrying the resolved address",
                  settled && r->state() == ResolveState::Done &&
                      to_string(r->address()) == "127.0.0.1");
            check("RSLV-07", "...and the lookup really ran off the calling thread",
                  fake_dns::off_thread.load()); }

        {   fake_dns::gate.store(false);
            const int  entered0 = fake_dns::entered.load();
            auto       r      = make_socket_resolver(loopback_ok(), fake_dns::gated);
            const bool first  = r->begin("one.test");
            const bool second = r->begin("two.test");
            check("RSLV-08",
                  "a second begin() while one is in flight is refused, so an answer can "
                  "never be silently replaced",
                  first && !second && r->state() == ResolveState::Resolving);
            // GH #356: wait for the in-flight worker to reach the resolver, so
            // a later row's entered-count delta cannot include it.
            check("RSLV-08a",
                  "...and the lookup in flight really reached the resolver; the row "
                  "waits for it, so no later row counts it as its own (GH #356)",
                  wait_until([&] { return fake_dns::entered.load() > entered0; }, 2000));
            fake_dns::gate.store(true); }

        {   auto r = make_socket_resolver(loopback_ok(), fake_dns::throws_after_appending);
            r->begin("throws.test");
            const bool settled = wait_until(
                [&] { r->poll(); return r->state() != ResolveState::Resolving; }, 4000);
            check("RSLV-09",
                  "a resolver that throws AFTER appending an address fails the lookup and "
                  "adopts nothing",
                  settled && r->state() == ResolveState::Failed); }

        {   fake_dns::gate.store(true);
            auto r = make_socket_resolver(loopback_ok(), fake_dns::gated);
            r->begin("reset.test");
            const bool settled = wait_until(
                [&] { r->poll(); return r->state() != ResolveState::Resolving; }, 4000);
            r->reset();
            check("RSLV-10", "reset() returns it to Idle and drops the result",
                  r->state() == ResolveState::Idle && r->last_error().empty());
            // GH #356: reset() returns Idle whatever the worker was doing, so
            // without this a worker that never ran, or ran late, is invisible.
            check("RSLV-10a",
                  "...and the lookup settled before reset(), so its worker is not "
                  "still on its way to the resolver (GH #356)",
                  settled); }

        {   auto r = make_socket_resolver(loopback_ok(), fake_dns::empty_but_ok);
            r->begin("no-records.test");
            const bool settled = wait_until(
                [&] { r->poll(); return r->state() != ResolveState::Resolving; }, 4000);
            check("RSLV-12",
                  "a resolver that says SUCCESS but returns no addresses is a FAILED "
                  "lookup, not a success with nothing in it",
                  settled && r->state() == ResolveState::Failed); }

        {   // GH #328. A worker started right after another one finished must
            // still run. The pattern that lost threads on Windows: an
            // instantly finishing resolver, then the next lookup begun as soon
            // as the previous one has settled. `entered` proves each worker
            // really ran the resolver, not merely that a state changed.
            const int entered0 = fake_dns::entered.load();
            int       settled_n = 0, failed_n = 0, stuck_at = -1;
            for (int i = 0; i < 200; ++i) {
                auto r = make_socket_resolver(loopback_ok(), fake_dns::empty_but_ok);
                r->begin("instant.test");
                if (!wait_until([&] { r->poll(); return r->state() != ResolveState::Resolving; },
                                4000)) { stuck_at = i; break; }
                ++settled_n;
                if (r->state() == ResolveState::Failed) ++failed_n;
            }
            check("RSLV-13",
                  "200 back-to-back lookups through an instant resolver all reach a verdict: "
                  "a worker started right after another finished is never lost (GH #328)",
                  settled_n == 200 && failed_n == 200 &&
                      fake_dns::entered.load() - entered0 == 200,
                  "settled=" + std::to_string(settled_n) + " failed=" + std::to_string(failed_n) +
                      " stuck_at=" + std::to_string(stuck_at) + " entered=" +
                      std::to_string(fake_dns::entered.load() - entered0)); }

        {   // GH #328 (review F1): the Windows worker owns its body by hand
            // (new std::function, freed by the trampoline). A finished worker
            // must have released everything it captured, or every lookup leaks.
            auto sentinel = std::make_shared<int>(0);
            {
                ResolveFn fn = [sentinel](const std::string&, std::vector<IpAddress>&,
                                          std::string&) { return true; };
                auto r = make_socket_resolver(loopback_ok(), fn);
                r->begin("x.test");
                wait_until([&] { r->poll(); return r->state() != ResolveState::Resolving; },
                           4000);
            }
            check("RSLV-14",
                  "a finished lookup worker has released what it captured (GH #328)",
                  wait_until([&] { return sentinel.use_count() == 1; }, 2000),
                  "use_count=" + std::to_string(sentinel.use_count())); }

        {   // THE LIFETIME PROPERTY, from this side. The gate is held SHUT, so
            // a lookup is provably parked in the resolver function when the
            // object is destroyed; destruction must not wait for it.
            fake_dns::gate.store(false);
            const int entered0   = fake_dns::entered.load();
            long      destroy_ms = -1;
            {
                auto r = make_socket_resolver(loopback_ok(), fake_dns::gated);
                r->begin("abandoned.test");
                const bool in_flight = wait_until(
                    [&] { return fake_dns::entered.load() > entered0; }, 2000);
                check("RSLV-11a", "the lookup is genuinely in flight before we destroy it",
                      in_flight);
                const auto t0 = std::chrono::steady_clock::now();
                r.reset();  // destroy mid-lookup
                destroy_ms = since_ms(t0);
            }
            check("RSLV-11",
                  "destroying a resolver mid-lookup returns immediately - one shared_ptr "
                  "dropped, no join, nothing to wait for",
                  destroy_ms >= 0 && destroy_ms < 100);
            fake_dns::gate.store(true); }
    }

    // ══ AT+PING's two pure pieces (GH #154, owner Q6) ═══════════════════
    //
    // NEITHER ROW SPAWNS A PROCESS OR TOUCHES A NETWORK. The spawning half is
    // behind the `EspPinger` seam and is driven by a fake in `esp_at_test`;
    // what is tested HERE is the two functions that decide what a guest may
    // ask for and what the tool actually said — the parts most likely to be
    // wrong, and the parts a seam cannot exercise.
    {
        // ── plausible_ping_host: a SECURITY check on a guest-supplied string ──
        check("PHOST-01", "an ordinary hostname is accepted",
              plausible_ping_host("example.com"));
        check("PHOST-02", "an IPv4 literal is accepted", plausible_ping_host("192.0.2.1"));
        check("PHOST-03", "an IPv6 literal is accepted", plausible_ping_host("2001:db8::1"));
        check("PHOST-04", "underscores and hyphens inside a name are accepted",
              plausible_ping_host("my_host-1.example"));
        check("PHOST-05", "an empty host is refused", !plausible_ping_host(""));
        // OPTION INJECTION. An argv array stops a SHELL, and does nothing at
        // all about this: `-f` is an ordinary argv element that `ping` reads as
        // flood-ping. The implementation also passes `--`, but Windows `ping`
        // has no `--`, so on that platform this check is the ONLY defence.
        check("PHOST-06", "a leading '-' is refused - it would be an OPTION, not a host",
              !plausible_ping_host("-f"));
        check("PHOST-07", "...including a long-form option", !plausible_ping_host("--flood"));
        // SHELL metacharacters are inert against an argv array, and refused
        // anyway: two independent defences against the worst outcome.
        check("PHOST-08", "a shell metacharacter is refused", !plausible_ping_host("a;rm -rf b"));
        check("PHOST-09", "a command substitution is refused",
              !plausible_ping_host("$(id)") && !plausible_ping_host("`id`"));
        check("PHOST-10", "a pipe or redirect is refused",
              !plausible_ping_host("a|b") && !plausible_ping_host("a>b"));
        check("PHOST-11", "an embedded space is refused - it would split into two argv words",
              !plausible_ping_host("two words"));
        check("PHOST-12", "an embedded NUL truncates nothing, because the whole string is "
              "checked and the NUL itself is refused",
              !plausible_ping_host(std::string("ok\0-f", 5)));
        check("PHOST-13", "a newline is refused", !plausible_ping_host("a\nb"));
        check("PHOST-14", "255 bytes is the longest accepted",
              plausible_ping_host(std::string(255, 'a')));
        check("PHOST-15", "256 bytes is the first refused",
              !plausible_ping_host(std::string(256, 'a')));

        // ── the REAL pinger, for everything that happens before the socket ──
        //
        // WHY THESE ROWS EXIST AND WHY THEY STOP WHERE THEY DO. The command
        // surface is covered by a fake in `esp_at_test`, as the resolver's is.
        // What a fake cannot cover is that the REAL pinger applies the address
        // policy at all — and that half is completely deterministic, because
        // the policy refuses before any socket is opened and an IP LITERAL
        // needs no DNS. So these rows touch no network and need no privilege.
        //
        // THE ECHO ITSELF IS DELIBERATELY NOT ASSERTED HERE. Whether an
        // unprivileged ICMP socket may be opened depends on the host
        // (`net.ipv4.ping_group_range`) and on whatever a CI container allows.
        // A row asserting success would be an environment dependency dressed
        // up as a unit test; one accepting "Done OR Failed" would be vacuous,
        // which is a defect this issue has already produced more than once.
        // Neither is worth having, so the socket is left to manual
        // verification and the honest-failure path below.
        {
            AddressPolicy permissive = loopback_ok();
            auto          p = make_icmp_pinger(permissive);
            check("PICMP-01", "an implausible host is refused before anything is opened",
                  !p->begin("-f") && !p->begin("") && p->state() == PingState::Idle);
        }
        {
            // THE POLICY REACHES THE PING. Without this the command would be a
            // way to probe exactly the addresses AT+CIPSTART and AT+CIPDOMAIN
            // refuse — "is the cloud-metadata service there?" answered by
            // latency instead of by a connection.
            auto p = make_icmp_pinger(kDefault);   // loopback DENIED
            const bool accepted = p->begin("127.0.0.1");
            const bool settled  = wait_until(
                [&] { p->poll(); return p->state() != PingState::Pinging; }, 4000);
            check("PICMP-02",
                  "a literal the address policy denies FAILS without an echo ever being sent",
                  accepted && settled && p->state() == PingState::Failed);
        }
        {
            auto p = make_icmp_pinger(kDefault);
            p->begin("169.254.169.254");           // cloud metadata
            const bool settled = wait_until(
                [&] { p->poll(); return p->state() != PingState::Pinging; }, 4000);
            check("PICMP-03", "and so does the cloud-metadata address",
                  settled && p->state() == PingState::Failed);
        }
        {
            auto p = make_icmp_pinger(kDefault);
            p->begin("127.0.0.1");
            wait_until([&] { p->poll(); return p->state() != PingState::Pinging; }, 4000);
            p->reset();
            check("PICMP-04", "reset() returns it to Idle, as EspPinger promises",
                  p->state() == PingState::Idle && p->last_error().empty());
        }
        {
            // IPv4 ONLY, and the row asserts the REASON rather than just the
            // outcome — because without the family check the code would memcpy
            // the first four bytes of a v6 address into an IPv4 `sin_addr` and
            // echo a fabricated host, which also ends in `Failed` (by timeout)
            // and would therefore look identical. Mutation testing found
            // exactly that: deleting the check left every row green.
            //
            // A documentation-range literal (RFC 3849) needs no DNS and is not
            // denied by the default policy, so this is deterministic and
            // network-free.
            auto p = make_icmp_pinger(kDefault, /*timeout_s=*/1);
            p->begin("2001:db8::1");
            const bool settled = wait_until(
                [&] { p->poll(); return p->state() != PingState::Pinging; }, 4000);
            check("PICMP-05",
                  "an IPv6-only address is refused as having no IPv4 address, not echoed "
                  "at four bytes of itself",
                  settled && p->state() == PingState::Failed &&
                      p->last_error().find("IPv4") != std::string::npos);
        }
        {
            // GH #328: the same pattern as RSLV-13 for the ping worker. A
            // denied literal needs no network and its worker finishes at once.
            int ok_n = 0, stuck_at = -1;
            for (int i = 0; i < 100; ++i) {
                auto p = make_icmp_pinger(kDefault);
                p->begin("127.0.0.1");
                if (!wait_until([&] { p->poll(); return p->state() != PingState::Pinging; },
                                4000)) { stuck_at = i; break; }
                if (p->state() == PingState::Failed &&
                    p->last_error().find("policy") != std::string::npos) ++ok_n;
            }
            check("PICMP-06",
                  "100 back-to-back pings of a denied literal all FAIL on the policy: no "
                  "worker is lost (GH #328)",
                  ok_n == 100,
                  "ok=" + std::to_string(ok_n) + " stuck_at=" + std::to_string(stuck_at));
        }
    
    }

    // ══ the REAL SNTP client, for what happens before the socket ════════
    //
    // Same reasoning as PICMP: the command surface is covered by a fake in
    // `esp_at_test`, and what a fake cannot prove is that the REAL client
    // applies the address policy. That half is deterministic — the policy
    // refuses before any datagram is sent, and an IP literal needs no DNS — so
    // these rows touch no network. The exchange itself is left unasserted for
    // the same reason the echo is: it would be an environment dependency.
    {
        auto c = make_udp_sntp_client(kDefault);      // loopback DENIED
        const bool accepted = c->begin("127.0.0.1");
        const bool settled  = wait_until(
            [&] { c->poll(); return c->state() != SntpState::Querying; }, 4000);
        // ASSERTS THE REASON, NOT THE OUTCOME. Skipping the policy check does
        // not make this succeed — it sends to an unset address, which fails
        // too — so `Failed` alone cannot tell the two apart. Mutation testing
        // caught exactly that: `if (false)` on the policy left every row green
        // until this row looked at WHY it failed. The same trap as PICMP-05.
        check("SNTPR-01",
              "a server the address policy denies FAILS *on the policy*, without a datagram "
              "being sent - an NTP server is not an exception to the rule the rest of this "
              "surface follows",
              accepted && settled && c->state() == SntpState::Failed &&
                  c->last_error().find("policy") != std::string::npos);
    }
    {
        auto c = make_udp_sntp_client(kDefault);
        check("SNTPR-02", "an implausible server name is refused outright",
              !c->begin("a;rm -rf b") && !c->begin("") && c->state() == SntpState::Idle);
    }
    {
        // GH #328: the same pattern as RSLV-13 for the SNTP worker.
        int ok_n = 0, stuck_at = -1;
        for (int i = 0; i < 100; ++i) {
            auto c = make_udp_sntp_client(kDefault);
            c->begin("127.0.0.1");
            if (!wait_until([&] { c->poll(); return c->state() != SntpState::Querying; },
                            4000)) { stuck_at = i; break; }
            if (c->state() == SntpState::Failed &&
                c->last_error().find("policy") != std::string::npos) ++ok_n;
        }
        check("SNTPR-03",
              "100 back-to-back SNTP queries of a denied literal all FAIL on the policy: no "
              "worker is lost (GH #328)",
              ok_n == 100,
              "ok=" + std::to_string(ok_n) + " stuck_at=" + std::to_string(stuck_at));
    }

    // ══ SNTP's two pure pieces (GH #154, owner Q7) ══════════════════════
    //
    // THE EPOCH CONVERSION AND THE DATE FORMATTING ARE WHERE THIS COMMAND CAN
    // BE SILENTLY WRONG — an off-by-70-years, a leap year, a timezone applied
    // the wrong way round. Both are pure functions so both can be asserted
    // exactly, with no socket and no clock. The expected strings were checked
    // against `date -u -d @<t>` independently of the implementation, and one
    // of them is the manual's own worked example.
    {
        std::int64_t u = 0;
        // §5.2.29's example: `+CIPSNTPTIME:Thu Aug 04 14:48:05 2016`.
        // 2016-08-04 14:48:05 UTC = unix 1470322085 = NTP 3679310885.
        const bool ok = ntp_to_unix(3679310885u, u);
        check("NTPC-01", "the NTP epoch offset is applied exactly (2 208 988 800 s)",
              ok && u == 1470322085LL);
        check("NTPC-02",
              "and it formats to the string the 1.x manual's own example gives",
              format_sntp_time(u, 0) == "Thu Aug 04 14:48:05 2016");

        std::int64_t z = 0;
        check("NTPC-03",
              "a ZERO timestamp means 'unsynchronised' and is REFUSED, not turned into 1900",
              !ntp_to_unix(0, z));
        check("NTPC-04", "a pre-1970 timestamp is refused too", !ntp_to_unix(1, z));
        std::int64_t big = 0;
        check("NTPC-05", "the largest NTP second still converts",
              ntp_to_unix(0xFFFFFFFFu, big) && big == 0xFFFFFFFFLL - 2208988800LL);

        // TIMEZONE, both directions and both documented bounds. §5.2.28 gives
        // the range as [-11,13], so these are the edges a guest may set.
        check("SNTP-01", "a positive timezone moves the clock forward",
              format_sntp_time(1470322085LL, 8) == "Thu Aug 04 22:48:05 2016");
        check("SNTP-02", "a negative one moves it back, across a day boundary",
              format_sntp_time(1470322085LL, -11) == "Thu Aug 04 03:48:05 2016");
        check("SNTP-03", "+13 crosses into the next day and the weekday follows",
              format_sntp_time(1470322085LL, 13) == "Fri Aug 05 03:48:05 2016");

        // CALENDAR EDGES. A hand-rolled civil-date conversion is exactly where
        // a leap year goes wrong, so the cases are asserted rather than
        // assumed. All three were cross-checked with `date -u`.
        check("SNTP-04", "the Unix epoch itself formats as a Thursday",
              format_sntp_time(0, 0) == "Thu Jan 01 00:00:00 1970");
        check("SNTP-05", "a leap day is a real day, not the 1st of March",
              format_sntp_time(1709208000LL, 0) == "Thu Feb 29 12:00:00 2024");
        check("SNTP-06", "and the arithmetic survives past the 32-bit time_t wrap",
              format_sntp_time(2147483647LL, 0) == "Tue Jan 19 03:14:07 2038");
        // THE CENTURY RULE, and it needs a date past 2100 to bite. A leap year
        // is `%4 && (!%100 || %400)`; the naive `%4` agrees with it for every
        // year between 1970 and 2099, so 2024 (the row above) cannot tell them
        // apart. 2100 is the first divergence — divisible by 4, NOT a leap
        // year — and mutation testing proved the point: replacing the rule
        // with a bare `%4` left every other row green.
        check("SNTP-08", "2100 is NOT a leap year, so 1 March falls where it should",
              format_sntp_time(4107542400LL, 0) == "Mon Mar 01 00:00:00 2100");
        check("SNTP-09", "...and February 2100 has 28 days, not 29",
              format_sntp_time(4107499200LL, 0) == "Sun Feb 28 12:00:00 2100");
        // THE RULE IS TESTED TWICE BECAUSE IT IS WRITTEN TWICE — once to size
        // the YEAR in the year-skipping loop, once to size FEBRUARY in the
        // month loop. Mutation testing caught that distinction: breaking the
        // month one fails SNTP-08/09, breaking the year one does NOT, because a
        // date inside 2100 exits the year loop before the year's length
        // matters. A date PAST 2100 is what sees it — under a naive `%4` rule
        // 2100 would absorb an extra day and this would render as 2100-12-31.
        check("SNTP-10", "a date after 2100 is not shifted by a phantom leap day",
              format_sntp_time(4133980800LL, 0) == "Sat Jan 01 00:00:00 2101");
        check("SNTP-07", "a negative result is clamped rather than wrapping",
              format_sntp_time(0, -11) == "Thu Jan 01 00:00:00 1970");
    }

    std::printf("\n======================================================\n");
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n", g_total, g_pass,
                g_fail, g_skip);
    return g_fail == 0 ? 0 : 1;
}
