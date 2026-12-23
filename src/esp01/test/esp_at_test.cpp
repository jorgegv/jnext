// Emulated ESP-01 AT engine unit tests (GH #25 — the AT model, and the
// optional threaded wrapper around it).
//
// HERMETIC BY CONSTRUCTION: every row drives `esp::AtEngine` against an
// in-memory `FakeTransport`. No socket is opened, no name is resolved, no
// listener is bound — the transport interface exists precisely so this suite
// never touches the network (esp_socket.h, "THE TEST SEAM").
//
// PORTABLE BY CONSTRUCTION TOO: nothing here names a jnext type. The suite
// ships with the module and builds against `esp01` alone. jnext's `UartDevice`
// adapter and the `Uart::tick` call site are tested in
// test/esp/esp_uart_adapter_test.cpp, on jnext's side of the line.
//
// BOTH DRIVE MODES ARE EXERCISED (group J). The core is passive and drivable
// inline; `ThreadedEsp` is optional. An optional mode that no row runs is a
// mode that rots, so both answer the same stimulus with the same bytes here.
//
// The rows assert EXACT BYTES, not semantics, because the bytes are the
// contract. Three guest parsers busy-wait on them with no timeout:
//   * `\r\nOK\r\n> ` (trailing space) for the CIPSEND prompt,
//   * `OK\r\n` framing, which `.ESPBAUD` compares EXACTLY,
//   * `+IPD,<len>:` unmultiplexed, read by nextsync's byte FSM.
// A row that only checked "contains OK" would pass against a response that
// hangs the emulated machine forever.
//
// The pacing rows matter as much as the parsing ones: nextsync reprograms the
// link to 1.152 Mbaud and a burst delivered per-frame would be 4.5x the
// 512-byte RX FIFO. They pin that delivery is one byte per
// `prescaler * frame_bits` and that idle time banks no credit.
//
// Run: ./build/test/esp_at_test

#include "esp01/esp_at.h"
#include "esp01/esp_log.h"
#include "esp01/esp_threaded.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace esp;

// Whether AddressSanitizer is watching this build — see FakeTransport's
// `operator delete`. GCC announces it with a macro, Clang with a feature test.
#if defined(__SANITIZE_ADDRESS__)
#define ESP_AT_TEST_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define ESP_AT_TEST_ASAN 1
#endif
#endif
#ifndef ESP_AT_TEST_ASAN
#define ESP_AT_TEST_ASAN 0
#endif

// ── Tiny test harness (matches esp_socket_test.cpp style) ─────────────────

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
    std::fflush(out);   // nothing buffered across a fork()
}

static std::string printable(const std::string& s) {
    std::string out;
    for (unsigned char c : s) {
        if (c == '\r')      out += "\\r";
        else if (c == '\n') out += "\\n";
        else if (c >= 0x20 && c < 0x7F) out += static_cast<char>(c);
        else {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "\\x%02X", c);
            out += buf;
        }
    }
    return out;
}

/// Everything the module handed to the logging seam during a capture window,
/// concatenated. File-scope rather than captured by reference: `set_log_sink`
/// installs a `std::function` that outlives the window's scope by one
/// statement, and a sink referencing a dead local is a trap for whoever adds
/// the next row.
static std::string g_log;

static void check(const char* id, const std::string& desc, bool cond) {
    report_row_id(id);
    ++g_total;
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("  FAIL %s: %s\n", id, desc.c_str());
    }
}

static void check_eq(const char* id, const std::string& desc, const std::string& got,
                     const std::string& want) {
    report_row_id(id);
    ++g_total;
    if (got == want) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("  FAIL %s: %s\n        want \"%s\"\n        got  \"%s\"\n", id,
                    desc.c_str(), printable(want).c_str(), printable(got).c_str());
    }
}

// ── Fake transport ────────────────────────────────────────────────────────
//
// Scriptable, synchronous, in-memory. `poll()` is the only place a state
// transition happens, mirroring the real transport's contract that
// `begin_connect` never completes a connection.

class FakeTransport : public EspTransport {
public:
    // Script knobs.
    bool           refuse_begin      = false;                    ///< begin_connect returns false
    /// Model a host that silently black-holes SYN: poll() moves Resolving ->
    /// Connecting and then never progresses, exactly as a stateful firewall
    /// drop looks to the socket layer.
    bool           never_settles     = false;
    TransportState settle_state      = TransportState::Connected;///< where poll() lands from Resolving
    std::size_t    send_cap          = static_cast<std::size_t>(-1);  ///< bytes accepted per send()

    /// What `begin_connect` was last asked for. `Udp` also switches send/recv
    /// to DATAGRAM semantics below, because a fake that accepted the protocol
    /// and then behaved like a stream would let a byte-coalescing bug pass.
    Protocol       protocol          = Protocol::Tcp;

    // Observations.
    std::string              sent;         ///< everything the engine handed us
    std::deque<std::uint8_t> inbox;        ///< TCP: what recv() will hand back
    /// UDP: one entry per datagram, in and out.
    std::deque<std::vector<std::uint8_t>> datagram_inbox;
    std::vector<std::string>              sent_datagrams;
    std::string              last_host;
    std::uint16_t            last_port       = 0;
    Protocol                 last_protocol   = Protocol::Tcp;
    std::uint16_t            last_local_port = 0;
    int                      begin_calls = 0;
    int                      close_calls = 0;
    /// Where `close()` records itself a SECOND time, when a row points this
    /// somewhere (GH #240).
    ///
    /// The engine OWNS an accepted transport and deletes it the instant the
    /// slot is released, which on the `AT+CIPSTO` path happens in the very
    /// same `settle()` that emits the `CLOSED` a row wants to assert. Reading
    /// `close_calls` after that reads a freed object; a row-local int does
    /// not. Null by default, so no existing row's behaviour changes.
    int*                     close_tally = nullptr;

    bool begin_connect(const std::string& host, std::uint16_t port, Protocol proto,
                       std::uint16_t local_port) override {
        ++begin_calls;
        if (refuse_begin) return false;
        if (port == 0) return false;
        if (state_ == TransportState::Resolving || state_ == TransportState::Connecting ||
            state_ == TransportState::Connected)
            return false;
        last_host       = host;
        last_port       = port;
        last_protocol   = proto;
        last_local_port = local_port;
        protocol        = proto;
        state_          = TransportState::Resolving;
        return true;
    }

    void poll() override {
        if (never_settles) {
            if (state_ == TransportState::Resolving) state_ = TransportState::Connecting;
            return;  // and there it stays, forever
        }
        if (state_ == TransportState::Resolving) {
            state_ = settle_state;
            if (state_ == TransportState::Failed) error_ = "scripted failure";
        }
    }

    TransportState     state() const override { return state_; }
    const std::string& last_error() const override { return error_; }
    const IpAddress&   peer_address() const override { return peer_; }

    std::size_t send(const std::uint8_t* data, std::size_t len) override {
        if (state_ != TransportState::Connected) return 0;
        if (protocol == Protocol::Udp) {
            // ALL OR NOTHING, per the interface: a datagram send never returns
            // a partial count. `send_cap` therefore refuses the whole datagram
            // rather than truncating it.
            if (len > send_cap) return 0;
            sent_datagrams.emplace_back(reinterpret_cast<const char*>(data), len);
            sent.append(reinterpret_cast<const char*>(data), len);
            return len;
        }
        const std::size_t n = len < send_cap ? len : send_cap;
        sent.append(reinterpret_cast<const char*>(data), n);
        return n;
    }

    std::size_t recv(std::uint8_t* buf, std::size_t cap) override {
        if (protocol == Protocol::Udp) {
            // At most ONE datagram per call, and an oversized one is truncated
            // with its remainder discarded — exactly what the kernel does.
            if (datagram_inbox.empty()) return 0;
            const std::vector<std::uint8_t> dg = std::move(datagram_inbox.front());
            datagram_inbox.pop_front();
            const std::size_t n = dg.size() < cap ? dg.size() : cap;
            for (std::size_t i = 0; i < n; ++i) buf[i] = dg[i];
            return n;
        }
        std::size_t n = 0;
        while (n < cap && !inbox.empty()) {
            buf[n++] = inbox.front();
            inbox.pop_front();
        }
        return n;
    }

    void close() override {
        ++close_calls;
        if (close_tally) ++*close_tally;
        if (state_ != TransportState::Idle) state_ = TransportState::Closed;
    }

    // Test-side stimulus. Each one refuses to drive a deleted transport (see
    // `operator delete`): a write through a stale pointer is otherwise silent.
    void queue_from_peer(const std::string& s) {
        require_live();
        for (unsigned char c : s) inbox.push_back(c);
    }
    /// One whole datagram from the peer. Separate from `queue_from_peer` on
    /// purpose: the boundary is the thing under test.
    void queue_datagram_from_peer(const std::string& s) {
        require_live();
        datagram_inbox.emplace_back(s.begin(), s.end());
    }
    void peer_closes() {
        require_live();
        state_ = TransportState::Closed;
    }

    /// Start life already connected, the way a transport handed over by a
    /// listener does (`SocketTransport::adopt_connected`). An inbound
    /// connection never passes through `begin_connect`, so a fake that could
    /// only reach `Connected` through it could not model one at all.
    void arrive_connected() { state_ = TransportState::Connected; }

    /// POISONED ON DELETE, AND NEVER REUSED (GH #241).
    ///
    /// The engine owns every ACCEPTED transport and deletes it synchronously
    /// inside the very dispatch that retires the connection — `AT+CIPCLOSE`,
    /// a peer close, `AT+CIPSTO`, a turned-away fifth peer. A row that keeps
    /// the borrowed `add_inbound` pointer and reads it afterwards is reading
    /// freed memory, and with a plain `delete` that read usually still finds
    /// the old value: five rows passed that way, asserting `close_calls == 1`
    /// out of an object that no longer existed.
    ///
    /// So the storage is overwritten with 0xCD — `close_calls` then reads
    /// 0xCDCDCDCD and a string member points nowhere — and is held back from
    /// the allocator until exit, so no later allocation can land on it and
    /// happen to restore a plausible value. Any such read now FAILS the row or
    /// crashes the suite, every run, whatever the allocator does.
    ///
    /// Observe a retired peer through something that outlives it instead:
    /// `close_tally`.
    ///
    /// Compiled out under AddressSanitizer, which does the same job strictly
    /// better — it catches ANY write through a stale pointer, where poison
    /// catches only the stimulus methods' `require_live()` — but only if it
    /// sees the real free.
#if !ESP_AT_TEST_ASAN
    // The matching allocation function. GCC (MinGW) pairs a plain `::operator new`
    // with `::operator delete` and flags the class-specific delete below as a
    // mismatch; not inlined, GCC sees a call to this function instead, and the
    // class delete (which deliberately never frees) is its partner.
    __attribute__((noinline)) static void* operator new(std::size_t size) {
        return ::operator new(size);
    }
    static void operator delete(void* p, std::size_t size) {
        std::memset(p, 0xCD, size);
        quarantine().held.push_back(p);
    }
#endif

private:
    /// Overwritten with 0xCD by `operator delete`, so a poisoned object can no
    /// longer claim to be one.
    static constexpr std::uint32_t LIVE = 0x4C495645;  // "LIVE"
    std::uint32_t live_ = LIVE;

    void require_live() const {
        if (live_ == LIVE) return;
        std::fprintf(stderr, "FATAL: a row drove a FakeTransport the engine has already "
                             "deleted - observe it through close_tally (GH #241)\n");
        std::abort();
    }

#if !ESP_AT_TEST_ASAN
    /// Freed-and-poisoned FakeTransports, released only when the process ends.
    struct Quarantine {
        std::vector<void*> held;
        ~Quarantine() {
            for (void* p : held) ::operator delete(p);
        }
    };
    static Quarantine& quarantine() {
        static Quarantine q;
        return q;
    }
#endif

    TransportState state_ = TransportState::Idle;
    std::string    error_;
    IpAddress      peer_ = ipv4(192, 0, 2, 1);
};

// ── Fake listener (GH #210) ───────────────────────────────────────────────
//
// Scriptable and in-memory, exactly like `FakeTransport`: nothing binds, so the
// AT rows stay hermetic. The real bind/accept path — where SO_REUSEADDR, the
// non-blocking accept and the loopback default live — is proved against real
// sockets in `esp_socket_test`, which is the only suite in this module allowed
// to open one.

class FakeListener : public EspListener {
public:
    /// Model a bind that fails: a port already in use, or an address that is
    /// not local. The engine must turn it into `ERROR` and must not fall back.
    bool        refuse_open = false;
    std::string refuse_reason = "address already in use";

    int open_calls  = 0;
    int close_calls = 0;

    /// Connections the peer side is about to make, oldest first. `poll()` moves
    /// ONE at a time into `pending_`, which is the real listener's own
    /// one-at-a-time rule rather than a convenience.
    std::deque<std::unique_ptr<EspTransport>> arrivals;

    bool open(std::uint16_t port) override {
        ++open_calls;
        if (refuse_open) {
            last_error_ = refuse_reason;
            return false;
        }
        listening_ = true;
        port_      = port;
        last_error_.clear();
        return true;
    }

    void close() override {
        if (listening_) ++close_calls;
        listening_ = false;
        port_      = 0;
        pending_.reset();
    }

    bool               listening() const override  { return listening_; }
    std::uint16_t      port() const override       { return port_; }
    const std::string& last_error() const override { return last_error_; }

    void poll() override {
        if (!listening_ || pending_ || arrivals.empty()) return;
        pending_ = std::move(arrivals.front());
        arrivals.pop_front();
    }

    std::unique_ptr<EspTransport> accept() override { return std::move(pending_); }

private:
    bool                          listening_ = false;
    std::uint16_t                 port_      = 0;
    std::string                   last_error_;
    std::unique_ptr<EspTransport> pending_;
};

/// Queue one inbound connection on `lsn` and return a borrowed pointer to it,
/// so a row can drive the peer side (`queue_from_peer`) and read what the guest
/// sent it (`sent`) after the engine has taken ownership.
/// A resolver under the row's control (GH #154).
///
/// Nothing here is asynchronous: the engine's contract with an `EspResolver` is
/// "begin, then poll until the state moves", and a fake that moves the state
/// when the row says so exercises every branch of that contract without a
/// thread. The ASYNCHRONY itself is proved in `esp_socket_test`, against the
/// real resolver, which is where the threads are.
class FakeResolver : public EspResolver {
public:
    bool begin(const std::string& host) override {
        if (refuse_begin || host.empty() || state_ == ResolveState::Resolving) return false;
        ++begins;
        last_host = host;
        state_    = ResolveState::Resolving;
        return true;
    }
    void poll() override {
        if (state_ != ResolveState::Resolving) return;
        if (park) return;  // the resolver-that-never-answers, for the deadline row
        if (fail_with_policy) {
            reason_ = DenyReason::Loopback;
            err_    = "address policy refused every address";
            state_  = ResolveState::Failed;
        } else if (fail) {
            err_   = "no addresses";
            state_ = ResolveState::Failed;
        } else {
            address_ = answer;
            state_   = ResolveState::Done;
        }
    }
    ResolveState       state() const override         { return state_; }
    const IpAddress&   address() const override       { return address_; }
    const std::string& last_error() const override    { return err_; }
    DenyReason         denial_reason() const override { return reason_; }
    void reset() override {
        state_  = ResolveState::Idle;
        reason_ = DenyReason::None;
        err_.clear();
    }

    // Row-controlled knobs.
    bool        refuse_begin     = false;  ///< begin() rejects the request outright
    bool        fail             = false;  ///< the lookup fails (no addresses)
    bool        fail_with_policy = false;  ///< the lookup fails on the ADDRESS policy
    bool        park             = false;  ///< never answers, for the deadline row
    IpAddress   answer{};
    std::string last_host;
    int         begins = 0;

private:
    ResolveState state_   = ResolveState::Idle;
    IpAddress    address_{};
    std::string  err_;
    DenyReason   reason_ = DenyReason::None;
};

/// A pinger under the row's control (GH #154, owner Q6).
///
/// No process, no network. The engine's contract with an `EspPinger` is
/// "begin, then poll until the state moves", and a fake that moves it when the
/// row says so exercises every branch. The SPAWNING is proved separately —
/// `esp_socket_test` tests the two pure pieces (`plausible_ping_host`,
/// `parse_ping_rtt_ms`) against real captured output, which is where the risk
/// actually lives.
class FakePinger : public EspPinger {
public:
    bool begin(const std::string& host) override {
        if (refuse_begin || host.empty() || state_ == PingState::Pinging) return false;
        ++begins;
        last_host = host;
        state_    = PingState::Pinging;
        return true;
    }
    void poll() override {
        if (state_ != PingState::Pinging) return;
        if (park) return;
        if (fail) {
            err_   = fail_reason;
            state_ = PingState::Failed;
        } else {
            state_ = PingState::Done;
        }
    }
    PingState          state() const override      { return state_; }
    unsigned           rtt_ms() const override     { return rtt; }
    const std::string& last_error() const override { return err_; }
    void reset() override { state_ = PingState::Idle; err_.clear(); }

    bool        refuse_begin = false;
    bool        fail         = false;
    bool        park         = false;
    std::string fail_reason  = "host did not answer";
    unsigned    rtt          = 0;
    std::string last_host;
    int         begins = 0;

private:
    PingState   state_ = PingState::Idle;
    std::string err_;
};

/// An SNTP client under the row's control (GH #154, owner Q7). No socket, no
/// clock: the engine's contract is begin/poll-until-state-moves, and the
/// arithmetic it depends on is proved separately in `esp_socket_test`.
class FakeSntp : public EspSntpClient {
public:
    bool begin(const std::string& server) override {
        if (refuse_begin || server.empty() || state_ == SntpState::Querying) return false;
        ++begins;
        last_server = server;
        state_      = SntpState::Querying;
        return true;
    }
    void poll() override {
        if (state_ != SntpState::Querying) return;
        if (park) return;
        state_ = fail ? SntpState::Failed : SntpState::Done;
    }
    SntpState          state() const override      { return state_; }
    std::int64_t       unix_time() const override  { return when; }
    const std::string& last_error() const override { return err_; }
    void reset() override { state_ = SntpState::Idle; }

    bool         refuse_begin = false;
    bool         fail         = false;
    bool         park         = false;
    std::int64_t when         = 1470322085LL;   // 2016-08-04 14:48:05 UTC
    std::string  last_server;
    int          begins = 0;

private:
    SntpState   state_ = SntpState::Idle;
    std::string err_;
};

static FakeTransport* add_inbound(FakeListener& lsn) {
    auto peer = std::unique_ptr<FakeTransport>(new FakeTransport);
    peer->arrive_connected();
    FakeTransport* raw = peer.get();
    lsn.arrivals.push_back(std::move(peer));
    return raw;
}

/// Counts `poll()` calls, atomically, and is DELIBERATELY declared so that it
/// outlives the wrapper that polls it — which is what lets a row observe
/// whether the worker thread is really gone after destruction.
class CountingPollTransport : public EspTransport {
public:
    std::atomic<int> polls{0};

    bool begin_connect(const std::string&, std::uint16_t, Protocol,
                       std::uint16_t) override {
        return false;
    }
    void poll() override { polls.fetch_add(1); }
    TransportState     state() const override { return TransportState::Idle; }
    const std::string& last_error() const override { return error_; }
    const IpAddress&   peer_address() const override { return peer_; }
    std::size_t send(const std::uint8_t*, std::size_t) override { return 0; }
    std::size_t recv(std::uint8_t*, std::size_t) override { return 0; }
    void close() override {}

private:
    std::string error_;
    IpAddress   peer_ = ipv4(192, 0, 2, 1);
};

/// Sleeps inside `poll()`, standing in for the transport's synchronous
/// `getaddrinfo` — the one place the worker holds the core for a long time.
class BlockingPollTransport : public EspTransport {
public:
    std::atomic<bool>         in_poll{false};
    std::atomic<int>          polls{0};
    std::chrono::milliseconds block_for{0};

    bool begin_connect(const std::string&, std::uint16_t, Protocol,
                       std::uint16_t) override {
        return false;
    }
    void poll() override {
        polls.fetch_add(1);   // counted on ENTRY, so `in_poll` and it agree
        const auto d = block_for;
        if (d.count() == 0) return;
        in_poll.store(true);
        std::this_thread::sleep_for(d);
        in_poll.store(false);
    }
    TransportState     state() const override { return TransportState::Idle; }
    const std::string& last_error() const override { return error_; }
    const IpAddress&   peer_address() const override { return peer_; }
    std::size_t send(const std::uint8_t*, std::size_t) override { return 0; }
    std::size_t recv(std::uint8_t*, std::size_t) override { return 0; }
    void close() override {}

private:
    std::string error_;
    IpAddress   peer_ = ipv4(192, 0, 2, 1);
};

/// Blocks inside `poll()` while a connect is outstanding — a deliberate
/// VIOLATION of `EspTransport::poll()`'s non-blocking contract. It stood in for
/// the shipped transport's synchronous `getaddrinfo`; that is now asynchronous,
/// so this fake no longer mirrors anything jnext ships and is KEPT
/// DELIBERATELY: it stands in for any third-party transport that blocks, and it
/// is the only thing that still discriminates here. Rewriting these rows to use
/// `make_socket_transport` would silently gut them.
class SlowResolveTransport : public EspTransport {
public:
    std::chrono::milliseconds block_for{500};
    std::atomic<bool>         in_poll{false};

    bool begin_connect(const std::string&, std::uint16_t, Protocol,
                       std::uint16_t) override {
        if (state_ != TransportState::Idle) return false;
        state_ = TransportState::Resolving;
        return true;
    }
    void poll() override {
        if (state_ != TransportState::Resolving) return;
        in_poll.store(true);
        std::this_thread::sleep_for(block_for);
        in_poll.store(false);
        state_ = TransportState::Connected;
    }
    TransportState     state() const override { return state_; }
    const std::string& last_error() const override { return error_; }
    const IpAddress&   peer_address() const override { return peer_; }
    std::size_t send(const std::uint8_t*, std::size_t) override { return 0; }
    std::size_t recv(std::uint8_t*, std::size_t) override { return 0; }
    void close() override { state_ = TransportState::Closed; }

private:
    TransportState state_ = TransportState::Idle;
    std::string    error_;
    IpAddress      peer_ = ipv4(192, 0, 2, 1);
};

/// HONOURS the non-blocking contract: a connect stays `Resolving` across many
/// polls, but no call ever blocks — the shape `fix/esp-async-dns` gives the
/// real transport, and the shape every third-party transport must have.
class AsyncResolveTransport : public EspTransport {
public:
    /// Polls to sit in `Resolving` before completing. Large enough that a
    /// resolve is reliably still outstanding when the wrapper is destroyed.
    int polls_before_connected = 1000000;

    bool begin_connect(const std::string&, std::uint16_t, Protocol,
                       std::uint16_t) override {
        if (state_ != TransportState::Idle) return false;
        state_ = TransportState::Resolving;
        return true;
    }
    void poll() override {
        if (state_ != TransportState::Resolving) return;
        if (++polls_ >= polls_before_connected) state_ = TransportState::Connected;
    }
    TransportState     state() const override { return state_; }
    const std::string& last_error() const override { return error_; }
    const IpAddress&   peer_address() const override { return peer_; }
    std::size_t send(const std::uint8_t*, std::size_t) override { return 0; }
    std::size_t recv(std::uint8_t*, std::size_t) override { return 0; }
    void close() override { state_ = TransportState::Closed; }

private:
    TransportState state_ = TransportState::Idle;
    int            polls_ = 0;
    std::string    error_;
    IpAddress      peer_ = ipv4(192, 0, 2, 1);
};

/// THROWS out of its first `poll()`, then behaves. A deliberate violation of
/// the no-throw contract on `EspTransport` (esp_socket.h), and the only way to
/// prove the worker survives one: an exception escaping a std::thread entry
/// point is `std::terminate`, so without the wrapper's guard this fake aborts
/// the process. Throwing only ONCE is what lets the row then check the worker
/// carried on and completed the connect, rather than merely checking it did
/// not die.
class ThrowOnceTransport : public EspTransport {
public:
    std::atomic<bool> threw{false};

    bool begin_connect(const std::string&, std::uint16_t, Protocol,
                       std::uint16_t) override {
        if (state_ != TransportState::Idle) return false;
        state_ = TransportState::Resolving;
        return true;
    }
    void poll() override {
        if (!threw.exchange(true)) throw std::runtime_error("transport blew up");
        if (state_ == TransportState::Resolving) state_ = TransportState::Connected;
    }
    TransportState     state() const override { return state_; }
    const std::string& last_error() const override { return error_; }
    const IpAddress&   peer_address() const override { return peer_; }
    std::size_t send(const std::uint8_t*, std::size_t) override { return 0; }
    std::size_t recv(std::uint8_t*, std::size_t) override { return 0; }
    void close() override { state_ = TransportState::Closed; }

private:
    TransportState state_ = TransportState::Idle;
    std::string    error_;
    IpAddress      peer_ = ipv4(192, 0, 2, 1);
};

/// Connects instantly but blocks inside `send()` — another deliberate contract
/// violation, and the only way to hold the engine lock (the LOCKED half of the
/// worker pass) long enough to observe whether `set_output` waits on it.
class SlowSendTransport : public EspTransport {
public:
    std::chrono::milliseconds send_delay{400};
    std::atomic<bool>         in_send{false};

    bool begin_connect(const std::string&, std::uint16_t, Protocol,
                       std::uint16_t) override {
        if (state_ != TransportState::Idle) return false;
        state_ = TransportState::Resolving;
        return true;
    }
    void poll() override {
        if (state_ == TransportState::Resolving) state_ = TransportState::Connected;
    }
    TransportState     state() const override { return state_; }
    const std::string& last_error() const override { return error_; }
    const IpAddress&   peer_address() const override { return peer_; }
    std::size_t send(const std::uint8_t*, std::size_t len) override {
        if (state_ != TransportState::Connected) return 0;
        in_send.store(true);
        std::this_thread::sleep_for(send_delay);
        in_send.store(false);
        return len;
    }
    std::size_t recv(std::uint8_t*, std::size_t) override { return 0; }
    void close() override { state_ = TransportState::Closed; }

private:
    TransportState state_ = TransportState::Idle;
    std::string    error_;
    IpAddress      peer_ = ipv4(192, 0, 2, 1);
};

// ── Rig ───────────────────────────────────────────────────────────────────

/// One byte time, in 28 MHz ticks, at the UART's 115200 8N1 default
/// (prescaler 243 x 10 frame bits). Any value works — the rows that care
/// about the rate vary it deliberately.
static constexpr std::uint32_t BYTE_TICKS = 243 * 10;

struct Rig {
    FakeTransport tr;
    /// Every rig gets a resolver too (GH #154), for the same reason it gets a
    /// listener: a command that cannot be asked for is not implemented. Rows
    /// that need the NO-resolver behaviour build their own engine.
    FakeResolver  rsv;
    /// And a pinger (GH #154 Q6), for the same reason.
    FakePinger    png;
    /// And an SNTP client (GH #154 Q7).
    FakeSntp      snt;
    /// Every rig gets one, because a server that cannot be asked for is not a
    /// server. It costs the pre-GH #210 rows nothing: an unopened listener is
    /// polled and accepted from on every pass and answers "nothing", so the
    /// bytes those rows assert are unchanged.
    FakeListener  lsn;
    AtEngine      eng{tr, &lsn, &rsv, &png, &snt};
    std::string   guest;  ///< everything the engine has released toward the guest

    /// What the engine believes the time is, once `freeze_clock()` has been
    /// called. Untouched — and unread — until then.
    std::chrono::steady_clock::time_point clock_now = std::chrono::steady_clock::now();

    Rig() {
        eng.set_output([this](std::uint8_t b) { guest.push_back(static_cast<char>(b)); });
    }

    /// Put the engine's clock under this row's control (GH #240).
    ///
    /// OPT-IN, and that is the point: `AT+CIPSTO`'s default is 180 SECONDS, so
    /// the only alternative to an injectable clock is a suite that waits three
    /// minutes per row — which is to say, a suite nobody runs and a feature
    /// nobody proves. Every OTHER row keeps running against the real
    /// `steady_clock`, so the pre-existing connect-deadline rows (CON-11..13)
    /// are untouched by this seam existing.
    void freeze_clock() { eng.set_clock([this] { return clock_now; }); }

    /// Move the frozen clock forward. Only meaningful after `freeze_clock()`.
    void advance(int seconds) { clock_now += std::chrono::seconds(seconds); }

    /// Guest transmits a string, byte by byte, exactly as `UartChannel`
    /// would deliver it.
    void send(const std::string& s) {
        for (unsigned char c : s) eng.receive(c);
    }
    void send(const std::vector<std::uint8_t>& v) {
        for (std::uint8_t b : v) eng.receive(b);
    }

    /// Release everything currently queued toward the guest, at
    /// `byte_ticks` per byte. Bounded so a stuck engine fails rather than
    /// spins.
    void drain(std::uint32_t byte_ticks = BYTE_TICKS) {
        for (int i = 0; i < 200000 && eng.wants_tick(); ++i) eng.tick(byte_ticks, byte_ticks);
    }

    /// poll() then drain() — the usual "let everything settle" step.
    void settle(std::uint32_t byte_ticks = BYTE_TICKS) {
        eng.poll();
        drain(byte_ticks);
    }

    std::string take() {
        std::string s;
        s.swap(guest);
        return s;
    }

    /// Bring the engine to a live connection, discarding the handshake bytes.
    void connect(const char* host = "example.test", int port = 2048) {
        send(std::string("AT+CIPSTART=\"TCP\",\"") + host + "\"," + std::to_string(port) + "\r\n");
        settle();
        take();
    }

    /// The same, over UDP — newt's `AT+CIPSTART="UDP","<server>",123`.
    void connect_udp(const char* host = "time.test", int port = 123) {
        send(std::string("AT+CIPSTART=\"UDP\",\"") + host + "\"," + std::to_string(port) + "\r\n");
        settle();
        take();
    }
};

// ─────────────────────────────────────────────────────────────────────────

int main() {
    std::printf("\n=== ESP-01 AT engine tests (GH #25) ===\n\n");

    // No sink is installed, so the module is silent for every functional row
    // below and the suite's own output is the only thing on the console — the
    // seam's unbound default doing exactly what it promises. The TRACE group at
    // the end binds a capture sink, per window, and asserts what comes out.

    // ══ Group A — the command surface, byte-exact ═══════════════════════

    {   // nextsync's very first act, and its post-baud-switch probe.
        Rig r;
        r.send("\r\n");
        r.drain();
        check_eq("AT-01", "a bare CRLF is an empty command answered ERROR", r.take(),
                 "\r\nERROR\r\n");
    }
    {   Rig r; r.send("AT\r\n"); r.drain();
        check_eq("AT-02", "AT answers exactly \\r\\nOK\\r\\n", r.take(), "\r\nOK\r\n"); }
    {   Rig r; r.send("ATE0\r\n"); r.drain();
        check_eq("AT-03", "ATE0 answers OK", r.take(), "\r\nOK\r\n");
        check("AT-03b", "...and leaves echo off", !r.eng.echo_enabled()); }
    {   Rig r;
        r.send("ATE1\r\n"); r.drain();
        check_eq("AT-04",
                 "ATE1 is NOT echoed - echo was still off while its own bytes arrived",
                 r.take(), "\r\nOK\r\n");
        check("AT-04b", "...but echo is now really on", r.eng.echo_enabled());
        r.send("AT\r\n"); r.drain();
        check_eq("AT-04c", "so the NEXT line is echoed, terminator and all, before its reply",
                 r.take(), "AT\r\n\r\nOK\r\n");
        r.send("ATE0\r\n"); r.drain();
        check_eq("AT-04d", "and ATE0 still echoes itself before switching echo off", r.take(),
                 "ATE0\r\n\r\nOK\r\n"); }
    {   Rig r; r.send("AT+CIPMUX=0\r\n"); r.drain();
        check_eq("AT-05", "AT+CIPMUX=0 answers OK (the only supported mode)", r.take(),
                 "\r\nOK\r\n"); }
    {   Rig r; r.send("AT+CIPMUX=1\r\n"); r.drain();
        // v1.0 answered ERROR here, and this row asserted it. GH #210 gives the
        // command a consumer, so the row now pins the new answer — while the
        // reason the old one existed is pinned harder than before, one group
        // down: the DEFAULT is what nextsync depends on, and MUX-01 asserts it
        // is still 0.
        check_eq("AT-06",
                 "AT+CIPMUX=1 is accepted (GH #210) - it was refused until server mode "
                 "had a consumer",
                 r.take(), "\r\nOK\r\n"); }
    {   Rig r; r.send("AT+CIPCLOSE\r\n"); r.drain();
        check_eq("AT-07",
                 "AT+CIPCLOSE with nothing open answers ERROR (nextsync loops until it sees it)",
                 r.take(), "\r\nERROR\r\n"); }
    {   Rig r; r.send("AT+RST\r\n"); r.drain();
        check_eq("AT-08", "AT+RST answers OK then the two WIFI URCs, never 'ready'", r.take(),
                 "\r\nOK\r\n\r\nWIFI CONNECTED\r\n\r\nWIFI GOT IP\r\n"); }
    {   Rig r; r.send("AT+NONSENSE\r\n"); r.drain();
        check_eq("AT-09", "an unsupported command answers ERROR", r.take(), "\r\nERROR\r\n"); }
    {   Rig r;
        r.send("\n"); r.drain();
        check_eq("AT-10", "a bare LF produces nothing - it is only ever the CR's partner",
                 r.take(), "");
        r.send("ATE1\r\n"); r.drain(); r.take();
        r.send("\n"); r.drain();
        check_eq("AT-10b", "...and is not echoed either, even with echo on", r.take(), ""); }
    {   Rig r; r.send("at+cipmux=0\r\n"); r.drain();
        check_eq("AT-11", "command names match case-insensitively", r.take(), "\r\nOK\r\n"); }
    {   // The line is built so that its first MAX_COMMAND_LEN characters are a
        // VALID AT+CIPSTART. A truncate-and-run implementation would therefore
        // open a connection the guest never asked for; refusing the whole line
        // is the only safe reading, and `begin_calls` is what proves which
        // happened — the reply is `ERROR` either way.
        const std::string head = "AT+CIPSTART=\"TCP\",\"";
        const std::string tail = "\",2048";
        const std::size_t hostlen = AtEngine::MAX_COMMAND_LEN - head.size() - tail.size();
        Rig r;
        r.send(head + std::string(hostlen, 'h') + tail + std::string(50, 'X') + "\r\n");
        r.settle();
        check_eq("AT-12", "an overlong line answers exactly one ERROR", r.take(),
                 "\r\nERROR\r\n");
        check("AT-12b",
              "...and is REFUSED WHOLE - its truncated prefix, a valid CIPSTART, is never run",
              r.tr.begin_calls == 0); }
    {   Rig r; r.send("AT+UART_CUR=1152000,8,1,0,0\r\n"); r.drain();
        check_eq("AT-13", "nextsync's baud switch is acknowledged", r.take(), "\r\nOK\r\n");
        check("AT-13b", "...and the requested baud is recorded for tracing",
              r.eng.requested_baud() == 1152000u); }
    {   Rig r;
        r.send("AT+UART_DEF=115200,8,1,0,0\r\n"); r.drain();
        check_eq("AT-14", "the _DEF form is accepted too", r.take(), "\r\nOK\r\n");
        r.send("AT+UART=2000000,8,1,0,0\r\n"); r.drain();
        check_eq("AT-14b", "as is the plain AT+UART form", r.take(), "\r\nOK\r\n");
        check("AT-14c", "syncfast's 2 Mbaud is recorded", r.eng.requested_baud() == 2000000u); }
    {   Rig r; r.send("AT+UART_CUR=fast,8,1,0,0\r\n"); r.drain();
        check_eq("AT-15", "a non-numeric baud answers ERROR, not a clamped number", r.take(),
                 "\r\nERROR\r\n"); }

    // ══ Group B — connect ═══════════════════════════════════════════════

    {   Rig r;
        r.send("AT+CIPSTART=\"TCP\",\"example.test\",2048\r\n");
        r.drain();
        check_eq("CON-01",
                 "AT+CIPSTART answers NOTHING until the transport settles - there is no "
                 "synchronous connect to answer from",
                 r.take(), "");
        check("CON-01b", "...and the engine reports it is waiting", r.eng.awaiting_connect());
        r.settle();
        check_eq("CON-02", "a settled connection answers OK", r.take(), "\r\nOK\r\n");
        check("CON-02b", "...the engine is connected", r.eng.connected());
        check("CON-02c", "...and the transport got the parsed host and port",
              r.tr.last_host == "example.test" && r.tr.last_port == 2048); }
    {   Rig r;
        r.tr.settle_state = TransportState::Failed;
        r.send("AT+CIPSTART=\"TCP\",\"example.test\",2048\r\n");
        r.settle();
        check_eq("CON-03",
                 "a failed connect answers ERROR only - never FAIL, never CLOSED for a "
                 "connection that never existed",
                 r.take(), "\r\nERROR\r\n");
        check("CON-03b", "...and the engine is not connected", !r.eng.connected()); }
    {   Rig r;  // NXtel's real form, with the keepalive 4th argument.
        r.send("AT+CIPSTART=\"TCP\",\"nx.nxtel.org\",23280,7200\r\n");
        r.settle();
        check_eq("CON-04", "NXtel's 4-argument CIPSTART (with keepalive) connects", r.take(),
                 "\r\nOK\r\n");
        check("CON-04b", "...with host and port parsed past the keepalive",
              r.tr.last_host == "nx.nxtel.org" && r.tr.last_port == 23280); }
    {   // Was "UDP is refused — v1.0 is TCP only" until GH #198 gave it a
        // consumer (newt). Same stimulus, opposite answer, so the row keeps its
        // id rather than leaving an orphan behind.
        Rig r;
        r.send("AT+CIPSTART=\"SSL\",\"example.test\",2048\r\n");
        r.settle();
        check_eq("CON-05", "SSL is still refused - it still has no consumer", r.take(),
                 "\r\nERROR\r\n");
        check("CON-05b", "...and no connect was ever started", r.tr.begin_calls == 0); }
    {   Rig r;
        r.connect();
        r.send("AT+CIPSTART=\"TCP\",\"other.test\",99\r\n");
        r.settle();
        check_eq("CON-06",
                 "a second CIPSTART while connected answers ERROR, not 'ALREADY CONNECTED'",
                 r.take(), "\r\nERROR\r\n");
        check("CON-06b",
              "...and is rejected by the ENGINE - the transport is never asked a second time",
              r.tr.begin_calls == 1); }
    {   Rig r;  // Type-ahead during a connect must not be lost or reordered.
        r.send("AT+CIPSTART=\"TCP\",\"example.test\",2048\r\n");
        r.send("AT\r\nAT+CIPMUX=0\r\n");
        r.drain();
        check_eq("CON-07", "guest input during a connect is deferred, not answered early",
                 r.take(), "");
        r.settle();
        check_eq("CON-07b", "...then replayed in order once the connect settles", r.take(),
                 "\r\nOK\r\n\r\nOK\r\n\r\nOK\r\n"); }
    {   Rig r;
        r.connect();
        r.send("AT+CIPCLOSE\r\n");
        r.drain();
        check_eq("CON-08", "closing a live connection reports CLOSED then OK", r.take(),
                 "\r\nCLOSED\r\n\r\nOK\r\n");
        check("CON-08b", "...and the transport was really closed", r.tr.close_calls > 0); }
    {   Rig r;
        r.send("AT+CIPSTART=\"TCP\",\"example.test\",0\r\n");
        r.settle();
        check_eq("CON-09", "port 0 answers ERROR", r.take(), "\r\nERROR\r\n"); }
    {   // A well-formed keepalive followed by junk must not be waved through
        // just because the field before it parsed.
        Rig r;
        r.send("AT+CIPSTART=\"TCP\",\"example.test\",2048,7200,XYZ\r\n");
        r.settle();
        check_eq("CON-04c", "trailing garbage after a VALID keepalive still answers ERROR",
                 r.take(), "\r\nERROR\r\n");
        check("CON-04d", "...and no connect was attempted", r.tr.begin_calls == 0); }
    {   // A host that silently black-holes SYN. Without a deadline the guest
        // gets NOTHING until the OS abandons the handshake (~127 s on Linux),
        // and NXtel's post-Connect wait has no timeout and runs under `di` —
        // so this is a guest freeze, not a slow connect.
        Rig r;
        r.tr.never_settles = true;
        r.eng.set_connect_timeout(std::chrono::milliseconds(0));
        r.send("AT+CIPSTART=\"TCP\",\"blackhole.test\",2048\r\n");
        r.eng.poll();
        r.drain();
        const std::string first = r.take();
        // Bounded: a working deadline fires on one of the first few polls.
        for (int i = 0; i < 10 && r.eng.awaiting_connect(); ++i) r.settle();
        check_eq("CON-11", "a connect that never completes is abandoned with ERROR",
                 first + r.take(), "\r\nERROR\r\n");
        check("CON-11b", "...and the engine stops waiting", !r.eng.awaiting_connect());
        check("CON-11c", "...having released the socket", r.tr.close_calls > 0);
        // The slot must be REUSABLE, not wedged.
        r.tr.never_settles = false;
        r.eng.set_connect_timeout(std::chrono::milliseconds(10000));
        r.send("AT+CIPSTART=\"TCP\",\"good.test\",80\r\n");
        r.settle();
        check_eq("CON-12", "...and the slot is reusable afterwards", r.take(), "\r\nOK\r\n");
        check("CON-12b", "...really connected", r.eng.connected()); }
    {   // The deadline must not fire on a connect that is merely in progress.
        Rig r;
        r.tr.never_settles = true;
        r.send("AT+CIPSTART=\"TCP\",\"slow.test\",2048\r\n");
        for (int i = 0; i < 20; ++i) r.settle();
        check_eq("CON-13", "a connect inside its deadline is still awaited, not refused",
                 r.take(), "");
        check("CON-13b", "...and remains pending", r.eng.awaiting_connect()); }
    {   Rig r;
        r.tr.refuse_begin = true;
        r.send("AT+CIPSTART=\"TCP\",\"example.test\",2048\r\n");
        r.drain();
        check_eq("CON-10", "a transport that refuses the request answers ERROR immediately",
                 r.take(), "\r\nERROR\r\n"); }

    // ══ Group C — the send path ═════════════════════════════════════════

    {   Rig r;
        r.connect();
        r.send("AT+CIPSEND=3\r\n");
        r.drain();
        check_eq("SEND-01",
                 "AT+CIPSEND answers \\r\\nOK\\r\\n> - TRAILING SPACE INCLUDED; three "
                 "parsers busy-wait on this with no timeout",
                 r.take(), "\r\nOK\r\n> ");
        check("SEND-01b", "...and 3 payload bytes are outstanding",
              r.eng.payload_outstanding() == 3); }
    {   Rig r;
        r.connect();
        r.send("AT+CIPSEND=3\r\n");
        r.drain(); r.take();
        r.send("abc");
        r.drain();
        check_eq("SEND-02", "the completed payload answers \\r\\nSEND OK\\r\\n", r.take(),
                 "\r\nSEND OK\r\n");
        check("SEND-02b", "...and exactly the payload reached the peer", r.tr.sent == "abc"); }
    {   // NXtel's REAL byte accounting, from esp.asm:44-49:
        //   ESPSend("AT+CIPSEND=3") / ESPSendBytes(db 255,253,39,CR,LF)  -> 5 bytes
        // The trailing CR,LF is structural (ESPSendProc resumes with `jp (hl)`
        // after the inline block), NOT payload.
        Rig r;
        r.connect();
        r.send("AT+CIPSEND=3\r\n");
        r.drain(); r.take();
        r.send(std::vector<std::uint8_t>{255, 253, 39, '\r', '\n'});
        r.drain();
        check_eq("SEND-03",
                 "NXtel's 5 bytes after CIPSEND=3: 3 are payload and the trailing CRLF "
                 "becomes an empty command line",
                 r.take(), "\r\nSEND OK\r\n\r\nERROR\r\n");
        check("SEND-03b", "...and the peer got exactly the 3 IAC bytes, not 5",
              r.tr.sent == std::string("\xFF\xFD\x27", 3)); }
    {   Rig r;
        r.connect();
        r.send("AT+CIPSENDEX=3\r\n");
        r.drain();
        check_eq("SEND-04", "AT+CIPSENDEX is a distinct command with the same prompt", r.take(),
                 "\r\nOK\r\n> ");
        r.send("xyz"); r.drain();
        check_eq("SEND-04b", "...and the same completion", r.take(), "\r\nSEND OK\r\n");
        check("SEND-04c", "...delivering the payload", r.tr.sent == "xyz"); }
    {   Rig r;
        r.send("AT+CIPSEND=1\r\n"); r.drain();
        check_eq("SEND-05", "AT+CIPSEND with no connection answers ERROR - and no prompt, "
                            "which would hang the guest waiting to send",
                 r.take(), "\r\nERROR\r\n"); }
    {   Rig r;
        r.connect();
        r.send("AT+CIPSEND=0\r\n"); r.drain();
        check_eq("SEND-06", "a zero length answers ERROR", r.take(), "\r\nERROR\r\n");
        r.send("AT+CIPSEND=2049\r\n"); r.drain();
        check_eq("SEND-06b", "...as does one over the 2048-byte ceiling", r.take(),
                 "\r\nERROR\r\n");
        // The boundary itself: rejecting 2049 proves nothing about where the
        // limit is unless the largest LEGAL length is proven to be accepted.
        r.send("AT+CIPSEND=2048\r\n"); r.drain();
        check_eq("SEND-06c", "...but exactly 2048 IS accepted, prompt and all", r.take(),
                 "\r\nOK\r\n> ");
        check("SEND-06d", "...with the full payload outstanding",
              r.eng.payload_outstanding() == 2048); }
    {   // 8-bit clean is a stated goal: CSpect fails here and NXtel needs it.
        Rig r;
        r.connect();
        r.send("AT+CIPSEND=4\r\n"); r.drain(); r.take();
        r.send(std::vector<std::uint8_t>{0x00, 0x1B, 0x80, 0xFF});
        r.drain();
        check("SEND-07", "the send path is 8-bit clean, NUL and ESC included",
              r.tr.sent == std::string("\x00\x1B\x80\xFF", 4)); }
    {   Rig r;
        r.connect();
        r.tr.send_cap = 2;  // kernel accepts 2 bytes at a time
        r.send("AT+CIPSEND=6\r\n"); r.drain(); r.take();
        r.send("abcdef"); r.drain();
        check_eq("SEND-08", "a partial socket accept still answers SEND OK exactly once",
                 r.take(), "\r\nSEND OK\r\n");
        check("SEND-08b", "...with only what the kernel took so far delivered",
              r.tr.sent == "ab");
        r.settle(); r.settle(); r.settle();
        check("SEND-08c", "...and the remainder flushed by later polls", r.tr.sent == "abcdef"); }
    {   Rig r;
        r.connect();
        r.send("ATE1\r\n"); r.drain(); r.take();
        r.send("AT+CIPSEND=2\r\n"); r.drain(); r.take();
        r.send("hi"); r.drain();
        check_eq("SEND-09", "payload bytes are never echoed, even with echo on", r.take(),
                 "\r\nSEND OK\r\n"); }

    // ══ Group D — +IPD framing ══════════════════════════════════════════

    {   Rig r;
        r.connect();
        r.tr.queue_from_peer("HELLO");
        r.settle();
        check_eq("IPD-01", "inbound data is framed as the unmultiplexed +IPD,<len>: form",
                 r.take(), "\r\n+IPD,5:HELLO"); }
    {   Rig r;
        r.connect();
        r.tr.queue_from_peer(std::string("\x00\x1B\x80\xFF+", 5));
        r.settle();
        check_eq("IPD-02", "+IPD is 8-bit clean and <len> counts raw bytes",
                 r.take(), std::string("\r\n+IPD,5:\x00\x1B\x80\xFF+", 14)); }
    {   // A chunk is cut only when the guest-bound queue has DRAINED, which is
        // what keeps a busy peer producing few large chunks instead of many
        // tiny ones — nextsync budgets 5 chunks per server packet. Here four
        // bytes trickle in one poll at a time while an earlier chunk is still
        // going out: they must leave as ONE following chunk, not four.
        Rig r;
        r.connect();
        r.tr.queue_from_peer("AAAA");
        r.eng.poll();
        for (int i = 0; i < 4; ++i) {
            r.tr.queue_from_peer("B");
            r.eng.poll();
            r.eng.tick(BYTE_TICKS, BYTE_TICKS);
        }
        r.drain();
        check_eq("IPD-03",
                 "bytes trickling in while a chunk drains coalesce into ONE following chunk",
                 r.take(), "\r\n+IPD,4:AAAA\r\n+IPD,4:BBBB"); }
    {   // nextsync's FSM scans for the FIRST '+', so nothing between a sent
        // payload and its +IPD may contain one.
        Rig r;
        r.connect();
        r.send("AT+CIPSEND=2\r\n"); r.drain(); r.take();
        r.tr.queue_from_peer("PONG");
        r.send("hi");
        r.drain();
        r.settle();
        const std::string stream = r.take();
        const std::size_t plus   = stream.find('+');
        check_eq("IPD-04", "SEND OK then +IPD, with no stray '+' between them", stream,
                 "\r\nSEND OK\r\n\r\n+IPD,4:PONG");
        check("IPD-04b", "...the first '+' in the stream is the +IPD's own",
              plus != std::string::npos && stream.compare(plus, 5, "+IPD,") == 0); }
    {   Rig r;
        r.connect();
        r.tr.queue_from_peer(std::string(3000, 'z'));
        r.settle();
        const std::string s = r.take();
        check("IPD-05", "a 3000-byte burst is split at the 2048-byte chunk ceiling",
              s.compare(0, 12, "\r\n+IPD,2048:") == 0);
        check("IPD-05b", "...and the remainder is a second chunk, not a dribble",
              s.find("\r\n+IPD,952:") == 2 + 10 + 2048);
        check("IPD-05c", "...totalling exactly the payload plus two headers",
              s.size() == 12 + 2048 + 11 + 952); }
    {   // The header must not straddle a delivery gap: after the leading '+'
        // every header byte gets one ~314 us window with no outer retry.
        Rig r;
        r.connect();
        r.tr.queue_from_peer("QQQQ");
        r.eng.poll();
        std::string  seen;
        bool         gap_after_plus = false;
        bool         started        = false;
        for (int i = 0; i < 64 && r.eng.wants_tick(); ++i) {
            const std::size_t before = r.guest.size();
            r.eng.tick(BYTE_TICKS, BYTE_TICKS);
            const std::size_t after = r.guest.size();
            if (started && after == before) gap_after_plus = true;
            if (!started && r.guest.find('+') != std::string::npos) started = true;
        }
        seen = r.take();
        check("IPD-07",
              "once the header starts, every byte-slot delivers a byte - no gap can open "
              "inside +IPD,<len>:",
              !gap_after_plus);
        check("IPD-07b", "...and the header arrived intact", seen == "\r\n+IPD,4:QQQQ"); }
    {   Rig r;
        r.connect();
        // Data and the close land in the SAME poll — the case in which an
        // eager CLOSED would overtake the peer's last bytes.
        r.tr.queue_from_peer("BYE");
        r.tr.peer_closes();
        r.settle();
        check_eq("IPD-08",
                 "a peer close is reported only AFTER its last bytes have been framed",
                 r.take(), "\r\n+IPD,3:BYE\r\nCLOSED\r\n"); }
    {   Rig r;
        r.connect();
        r.send("AT+CIPM");   // a half-typed command line, so the wire is not quiet
        r.tr.queue_from_peer("DATA");
        r.eng.poll();
        r.drain();
        check_eq("IPD-09", "no +IPD is cut while a command line is half-received", r.take(), "");
        r.send("UX=0\r\n");
        r.drain();
        check_eq("IPD-09b", "...it follows the completed command's reply", r.take(),
                 "\r\nOK\r\n\r\n+IPD,4:DATA"); }
    {   Rig r;
        r.connect();
        r.send("AT+CIPSEND=4\r\n"); r.drain(); r.take();
        r.tr.queue_from_peer("LATE");
        r.eng.poll();
        r.send("ab");        // payload only half sent
        r.drain();
        check_eq("IPD-10", "no +IPD is cut between the '>' prompt and the payload's SEND OK",
                 r.take(), "");
        r.send("cd"); r.drain();
        check_eq("IPD-10b", "...it follows SEND OK", r.take(),
                 "\r\nSEND OK\r\n\r\n+IPD,4:LATE"); }

    // ══ Group D2 — UDP (GH #198) ════════════════════════════════════════
    //
    // THE SPECIFICATION IS TWO DOCUMENTS, AND THEY AGREE. The wire forms come
    // from Espressif's own AT command set — `AT+CIPSTART=<"type">,<"remote
    // host">,<remote port>[,<local port>,<mode>]` answered `CONNECT` then `OK`,
    // `AT+CIPSEND=<length>` answered `OK` + `>` then `SEND OK`, and one
    // `+IPD,<len>:` per received datagram in single-connection mode. The
    // CONSUMER is newt (github.com/chris-y/newt, GPLv3), whose `sntp` command
    // issues exactly that sequence: `net_connect_udp` reads ONE line and
    // returns false unless it begins `CONNECT`; `net_send_data` sends
    // `AT+CIPSEND=48` and then the 48-byte NTP packet; `net_recv_data` scans
    // for `+IPD,`, reads the length up to `:`, and then reads exactly that many
    // bytes. Every row below asserts one of those, and NONE of them was written
    // by reading this engine's output back.
    //
    // Datagram boundaries are the thread running through the group. A lone
    // request/response — which is all SNTP is — would pass just as well against
    // a byte-coalescing implementation, so the rows that matter are the ones
    // with TWO messages in flight.

    {   Rig r;
        r.send("AT+CIPSTART=\"UDP\",\"time.test\",123\r\n");
        r.settle();
        const std::string reply = r.take();
        check_eq("UDP-01",
                 "AT+CIPSTART=\"UDP\" answers CONNECT then OK - newt reads ONE line and "
                 "demands it start with CONNECT",
                 reply, "CONNECT\r\n\r\nOK\r\n");
        // Stated as the property rather than as a substring of the literal
        // above, because it is the one that was got WRONG first time and the
        // one no amount of reading the code revealed: with a leading CRLF the
        // first line is EMPTY, `strncmp(buf, "CONNECT", 7)` fails, and newt
        // gives up without ever sending its request. `CONNECT` is a status
        // line, not a result code; the blank line belongs to the OK after it.
        check_eq("UDP-01c",
                 "...and the FIRST CRLF-terminated line is CONNECT itself - no leading CRLF, "
                 "or newt's one-line read sees an empty line and gives up",
                 reply.substr(0, reply.find('\n') + 1), "CONNECT\r\n");
        check("UDP-01b", "...and the engine is connected", r.eng.connected());
        check("UDP-02", "...over UDP, to the parsed host and port, with an OS-chosen local port",
              r.tr.last_protocol == Protocol::Udp && r.tr.last_host == "time.test" &&
                  r.tr.last_port == 123 && r.tr.last_local_port == 0); }
    {   Rig r;
        r.send("AT+CIPSTART=\"udp\",\"time.test\",123\r\n");
        r.settle();
        check_eq("UDP-03", "the protocol token is case-insensitive, like every command name",
                 r.take(), "CONNECT\r\n\r\nOK\r\n"); }
    {   Rig r;
        r.send("AT+CIPSTART=\"UDP\",\"time.test\",123,4567\r\n");
        r.settle();
        check_eq("UDP-04", "the optional <local port> is accepted", r.take(),
                 "CONNECT\r\n\r\nOK\r\n");
        check("UDP-04b", "...and reaches the transport, which is what binds it",
              r.tr.last_local_port == 4567); }
    {   Rig r;
        r.send("AT+CIPSTART=\"UDP\",\"time.test\",123,4567,0\r\n");
        r.settle();
        check_eq("UDP-05", "<mode> 0 - the fixed peer every client uses - is accepted",
                 r.take(), "CONNECT\r\n\r\nOK\r\n"); }
    {   Rig r;
        r.send("AT+CIPSTART=\"UDP\",\"time.test\",123,4567,1\r\n");
        r.settle();
        check_eq("UDP-06",
                 "<mode> 1 (peer re-points once) is REFUSED, not accepted-and-ignored",
                 r.take(), "\r\nERROR\r\n");
        check("UDP-06b", "...and no connect was started", r.tr.begin_calls == 0); }
    {   Rig r;
        r.send("AT+CIPSTART=\"UDP\",\"time.test\",123,4567,2\r\n");
        r.settle();
        check_eq("UDP-07", "<mode> 2 (peer re-points per datagram) is REFUSED too", r.take(),
                 "\r\nERROR\r\n"); }
    {   Rig r;
        r.send("AT+CIPSTART=\"UDP\",\"time.test\",123,notaport\r\n");
        r.settle();
        check_eq("UDP-08", "an unparseable <local port> answers ERROR rather than binding 0",
                 r.take(), "\r\nERROR\r\n");
        check("UDP-08b", "...and no connect was started", r.tr.begin_calls == 0); }
    {   // newt's payload: AT+CIPSEND=48 then a 48-byte NTP packet.
        Rig r;
        r.connect_udp();
        r.send("AT+CIPSEND=48\r\n"); r.drain();
        check_eq("UDP-09", "AT+CIPSEND on a UDP link issues the same OK + '> ' prompt",
                 r.take(), "\r\nOK\r\n> ");
        std::string ntp(48, '\0');
        ntp[0] = static_cast<char>(0x23);  // LI 0, VN 4, mode 3 (client)
        r.send(ntp);
        r.settle();
        check_eq("UDP-09b", "...and the completed payload answers SEND OK", r.take(),
                 "\r\nSEND OK\r\n");
        check("UDP-09c", "...having emitted EXACTLY ONE datagram of exactly 48 bytes",
              r.tr.sent_datagrams.size() == 1 && r.tr.sent_datagrams[0] == ntp); }
    {   // TWO messages in flight, which is the case a byte queue gets wrong.
        // The socket refuses everything until the second is queued, so both are
        // still pending when it opens up.
        Rig r;
        r.connect_udp();
        r.tr.send_cap = 0;                       // nothing accepted yet
        r.send("AT+CIPSEND=3\r\nAAA"); r.settle(); r.take();
        r.send("AT+CIPSEND=3\r\nBBB"); r.settle(); r.take();
        r.tr.send_cap = static_cast<std::size_t>(-1);
        r.settle();
        check("UDP-10",
              "two queued datagrams leave as TWO datagrams, never concatenated into one",
              r.tr.sent_datagrams.size() == 2 && r.tr.sent_datagrams[0] == "AAA" &&
                  r.tr.sent_datagrams[1] == "BBB"); }
    {   Rig r;
        r.connect_udp();
        r.tr.queue_datagram_from_peer(std::string(48, 'N'));
        r.settle();
        check_eq("UDP-11", "one received datagram is one +IPD carrying its own length",
                 r.take(), "\r\n+IPD,48:" + std::string(48, 'N')); }
    {   Rig r;
        r.connect_udp();
        r.tr.queue_datagram_from_peer("ONE");
        r.tr.queue_datagram_from_peer("TWO");
        r.settle();
        check_eq("UDP-12",
                 "two datagrams are framed as two +IPDs - merging them would hand the guest "
                 "a message boundary that never existed",
                 r.take(), "\r\n+IPD,3:ONE\r\n+IPD,3:TWO"); }
    {   // THE newt BUG, REPRODUCED EXACTLY. `uart_tx_bin` is
        // `do {…} while (size--)`, so after AT+CIPSEND=3 it puts FOUR bytes on
        // the wire. The 4th is heap debris that lands in the command-line
        // buffer; while any non-empty line held a URC back, the +IPD newt was
        // waiting for was never framed and it died on its own 5 s timeout.
        Rig r;
        r.connect_udp();
        r.send("AT+CIPSEND=3\r\n"); r.settle(); r.take();
        r.send(std::string("XYZ") + '\x9E');   // 3 payload bytes + one stray
        r.tr.queue_datagram_from_peer("PONG");
        r.settle();
        check_eq("UDP-13",
                 "a stray byte left over from a guest that overran its own CIPSEND does NOT "
                 "hold the +IPD back - it cannot become an AT command",
                 r.take(), "\r\nSEND OK\r\n\r\n+IPD,4:PONG");
        check("UDP-13b", "...and only the declared 3 bytes were transmitted",
              r.tr.sent_datagrams.size() == 1 && r.tr.sent_datagrams[0] == "XYZ");
        r.send("AT+CIPCLOSE\r\n"); r.drain();
        check_eq("UDP-13c", "...while the stray byte still spoils the NEXT line, as it must",
                 r.take(), "\r\nERROR\r\n"); }
    {   // The other half of that narrowing: a genuinely half-typed command must
        // still hold a URC back (IPD-09 pins the TCP case; this is the boundary
        // itself). 'A' is where debris and a command in the making become
        // indistinguishable — the documented 1-in-256 residual.
        Rig r;
        r.connect_udp();
        r.send("AT");                       // two bytes of a real command
        r.tr.queue_datagram_from_peer("HELD");
        r.settle();
        check_eq("UDP-14", "a half-typed AT command still holds the +IPD back", r.take(), "");
        r.send("\r\n"); r.drain();
        check_eq("UDP-14b", "...and it follows the completed command's reply", r.take(),
                 "\r\nOK\r\n\r\n+IPD,4:HELD"); }
    {   Rig r;
        r.connect_udp();
        // The command line is opened FIRST so the datagram is buffered but not
        // yet framed when the close arrives — otherwise `poll()` would frame it
        // on the spot and the row would prove nothing about dropping.
        r.send("AT+CIPCLOS");
        r.tr.queue_datagram_from_peer("DROPPED");
        r.eng.poll();
        r.send("E\r\n"); r.drain();
        check_eq("UDP-15", "AT+CIPCLOSE on a UDP link reports CLOSED then OK", r.take(),
                 "\r\nCLOSED\r\n\r\nOK\r\n");
        check("UDP-15b", "...and drops the datagrams buffered for a connection that is gone",
              r.eng.pending_from_peer() == 0); }
    {   Rig r;
        r.connect_udp();
        r.send("AT+RST\r\n"); r.drain(); r.take();
        check("UDP-16", "AT+RST puts the slot back to the TCP power-on default",
              r.eng.protocol() == Protocol::Tcp && !r.eng.connected()); }
    {   Rig r;
        r.connect_udp();
        check("UDP-17", "a live UDP connection reports itself as UDP",
              r.eng.protocol() == Protocol::Udp);
        r.send("AT");                  // holds the framing back, as UDP-14 pins
        r.tr.queue_datagram_from_peer("SIZE");
        r.eng.poll();
        check("UDP-17b", "...and pending_from_peer counts buffered datagram bytes",
              r.eng.pending_from_peer() == 4); }

    // ══ Group E — pacing ════════════════════════════════════════════════

    {   Rig r;
        r.connect();
        r.tr.queue_from_peer(std::string(100, 'p'));
        r.eng.poll();
        for (int i = 0; i < 10; ++i) r.eng.tick(BYTE_TICKS, BYTE_TICKS);
        check("PACE-01",
              "a burst is drip-fed one byte per byte-time, never dumped into the 512-byte FIFO",
              r.guest.size() == 10); }
    {   Rig r;
        r.connect();
        r.tr.queue_from_peer(std::string(100, 'p'));
        r.eng.poll();
        r.eng.tick(BYTE_TICKS * 10, BYTE_TICKS);
        check("PACE-02", "a 10-byte-time span releases exactly 10 bytes",
              r.guest.size() == 10); }
    {   Rig r;
        r.connect();
        r.tr.queue_from_peer(std::string(10, 'p'));
        r.eng.poll();
        r.eng.tick(BYTE_TICKS / 2, BYTE_TICKS);
        const bool none_yet = r.guest.empty();
        r.eng.tick(BYTE_TICKS / 2, BYTE_TICKS);
        check("PACE-03", "sub-byte spans accumulate rather than rounding up to a byte",
              none_yet && r.guest.size() == 1); }
    {   Rig r;
        r.connect();
        // Long idle with nothing queued, then data appears.
        for (int i = 0; i < 50; ++i) r.eng.tick(BYTE_TICKS, BYTE_TICKS);
        r.tr.queue_from_peer(std::string(100, 'p'));
        r.eng.poll();
        r.eng.tick(BYTE_TICKS, BYTE_TICKS);
        check("PACE-04",
              "idle time banks no credit - otherwise a quiet link would burst at unbounded "
              "speed the instant data arrived",
              r.guest.size() == 1); }
    {   // The rate follows the LIVE prescaler, which is what makes .ESPBAUD
        // and nextsync's 1.152 Mbaud switch work without any extra plumbing.
        Rig r;
        r.connect();
        r.tr.queue_from_peer(std::string(100, 'p'));
        r.eng.poll();
        r.eng.tick(BYTE_TICKS, BYTE_TICKS / 10);   // 10x faster link
        check("PACE-05", "a faster byte-time delivers proportionally more bytes",
              r.guest.size() == 10); }
    {   // The post-drain reset, pinned across a drain -> refill boundary that
        // is mediated by a DIRECT queue() (another AT reply), not by poll().
        // Without the reset the sub-byte remainder of the first burst survives
        // and the next burst's first byte leaves up to a whole byte-time early.
        Rig r;
        r.send("AT\r\n");                                   // 6 bytes queued
        r.eng.tick(BYTE_TICKS * 6 + (BYTE_TICKS - 1), BYTE_TICKS);
        check("PACE-07", "a span drains the whole reply", r.guest.size() == 6);
        r.send("AT\r\n");                                   // 6 more, via queue(), not poll()
        r.eng.tick(1, BYTE_TICKS);
        check("PACE-07b",
              "...and the leftover sub-byte credit does NOT survive into the next burst",
              r.guest.size() == 6);
        r.eng.tick(BYTE_TICKS - 1, BYTE_TICKS);
        check("PACE-07c", "...the next byte arrives a full byte-time after the refill",
              r.guest.size() == 7); }
    {   Rig r;
        r.connect();
        r.tr.queue_from_peer("x");
        r.eng.poll();
        r.eng.tick(1, 0);   // degenerate prescaler
        check("PACE-06", "a zero byte-time neither divides by zero nor hangs",
              r.guest.size() == 1); }

    // ══ Group F — the tick gate ═════════════════════════════════════════
    //
    // The gate itself is the module's; jnext's `UartDevice` mirror of it, and
    // the `Uart::tick` call site that consumes it, are tested where they live
    // — test/esp/esp_uart_adapter_test.cpp.

    {   Rig r;
        check("HOOK-01", "an idle engine lowers the tick gate", !r.eng.wants_tick());
        r.send("AT\r\n");
        check("HOOK-02", "queued output raises it", r.eng.wants_tick());
        r.drain();
        check("HOOK-02b", "...and draining lowers it again", !r.eng.wants_tick()); }

    // ══ Group G — static diagnostics (NXtel's Network Settings screen) ══

    {   Rig r; r.send("AT+CWJAP?\r\n"); r.drain();
        const std::string s = r.take();
        check("DIAG-01", "AT+CWJAP? carries NXtel's CWJAP:\" SSID anchor",
              s.find("+CWJAP:\"JNextWifiHost\"") != std::string::npos);
        check("DIAG-01b", "...and the \",\" anchor that precedes the AP MAC",
              s.find("\",\"" ) != std::string::npos);
        check("DIAG-01c", "...ending in an OK", s.size() >= 6 &&
              s.compare(s.size() - 6, 6, "\r\nOK\r\n") == 0); }
    {   Rig r; r.send("AT+CIFSR\r\n"); r.drain();
        const std::string s = r.take();
        check("DIAG-02", "AT+CIFSR carries the TAIP,\" and TAMAC,\" anchors",
              s.find("TAIP,\"") != std::string::npos &&
              s.find("TAMAC,\"") != std::string::npos); }
    {   Rig r; r.send("AT+CIPSTA?\r\n"); r.drain();
        const std::string s = r.take();
        check("DIAG-03", "AT+CIPSTA? carries the gateway:\" and netmask:\" anchors",
              s.find("gateway:\"") != std::string::npos &&
              s.find("netmask:\"") != std::string::npos); }
    {   Rig r; r.send("AT+GMR\r\n"); r.drain();
        const std::string s = r.take();
        const std::size_t at  = s.find("T version:");
        const std::size_t sdk = s.find("DK version:");
        check("DIAG-04", "AT+GMR carries both version anchors", at != std::string::npos &&
              sdk != std::string::npos);
        // NXtel prints from the anchor up to the next '('. If the '(' is on a
        // LATER line the field renders as several lines of garbage, so the
        // terminator must sit inside the anchor's own line.
        auto paren_on_same_line = [&s](std::size_t anchor) {
            if (anchor == std::string::npos) return false;
            const std::size_t eol   = s.find("\r\n", anchor);
            const std::size_t paren = s.find('(', anchor);
            return paren != std::string::npos && (eol == std::string::npos || paren < eol);
        };
        check("DIAG-04b",
              "...each terminated by a '(' on its OWN line, so neither field renders as garbage",
              paren_on_same_line(at) && paren_on_same_line(sdk)); }

    {   Rig r; r.send("AT+CIPDNS_CUR?\r\n"); r.drain();
        const std::string s = r.take();
        check("DIAG-05", "AT+CIPDNS_CUR? carries the +CIPDNS_CUR: anchor twice",
              s.find("+CIPDNS_CUR:") != std::string::npos &&
              s.find("+CIPDNS_CUR:", s.find("+CIPDNS_CUR:") + 1) != std::string::npos); }
    {   Rig r;
        bool all_ok = true;
        for (const char* cmd : {"AT+CWJAP?\r\n", "AT+CIFSR\r\n", "AT+CIPSTA?\r\n",
                                "AT+GMR\r\n", "AT+CIPDNS_CUR?\r\n"}) {
            r.send(cmd);
            r.drain();
            const std::string s = r.take();
            if (s.size() < 6 || s.compare(s.size() - 6, 6, "\r\nOK\r\n") != 0) all_ok = false;
        }
        check("DIAG-06",
              "every diagnostic reply terminates with the exact OK framing .ESPBAUD compares",
              all_ok); }
    {   check("DIAG-07",
              "the advertised SSID is the fixed synthetic literal, never a host network",
              std::string(AtEngine::SSID) == "JNextWifiHost"); }

    // ══ Group G2 — losing and regaining the association (GH #246) ═══════
    //
    // The module is taken off its network by the HOST, never by the guest, and
    // exactly one reply changes: `AT+CIFSR`'s station address. These rows own
    // both halves of that sentence — what changes, and what must not.

    {   Rig r;
        check("ASSOC-01", "a fresh module is associated", r.eng.associated());
        r.send("AT+CIFSR\r\n"); r.drain();
        const std::string s = r.take();
        check("ASSOC-02", "...so AT+CIFSR reports the station address",
              s.find(std::string("STAIP,\"") + AtEngine::STA_IP + "\"") != std::string::npos); }
    {   Rig r;
        r.eng.set_associated(false);
        check("ASSOC-03", "set_associated(false) takes it off the network",
              !r.eng.associated());
        r.send("AT+CIFSR\r\n"); r.drain();
        const std::string s = r.take();
        // The EXACT line, not merely "the old address is absent": a reply that
        // dropped the STAIP line entirely would pass a negative assertion and
        // break every guest that parses the reply, which is the failure this
        // spelling exists to prevent.
        check("ASSOC-04", "AT+CIFSR reports STAIP 0.0.0.0 while unassociated",
              s.find("+CIFSR:STAIP,\"0.0.0.0\"\r\n") != std::string::npos);
        check("ASSOC-05", "...and the real address appears nowhere in the reply",
              s.find(AtEngine::STA_IP) == std::string::npos);
        check("ASSOC-06", "...while the STAMAC line is untouched - the MAC is the radio's own",
              s.find(std::string("STAMAC,\"") + AtEngine::STA_MAC + "\"") != std::string::npos);
        check("ASSOC-07", "...and the reply still ends in the exact OK framing",
              s.size() >= 6 && s.compare(s.size() - 6, 6, "\r\nOK\r\n") == 0); }
    {   Rig r;
        r.eng.set_associated(false);
        r.eng.set_associated(true);
        r.send("AT+CIFSR\r\n"); r.drain();
        const std::string s = r.take();
        check("ASSOC-08",
              "re-associating restores the SAME address - a short outage does not move it",
              s.find(std::string("STAIP,\"") + AtEngine::STA_IP + "\"") != std::string::npos); }
    {   // §16.3: the guest is not what took the network away, so nothing the
        // guest can send brings it back. AT+RST is the one command that resets
        // every other piece of module state, which makes it the row that
        // matters.
        Rig r;
        r.eng.set_associated(false);
        r.send("AT+RST\r\n"); r.settle(); r.take();
        check("ASSOC-09", "AT+RST does NOT restore the association", !r.eng.associated());
        r.send("AT+CIFSR\r\n"); r.drain();
        const std::string s = r.take();
        check("ASSOC-10", "...so AT+CIFSR still reports 0.0.0.0 after a reset",
              s.find("+CIFSR:STAIP,\"0.0.0.0\"\r\n") != std::string::npos); }
    {   // The deliberate NON-changes of §16.3, pinned so that a later
        // "consistency fix" has to argue with a failing row rather than with a
        // comment. Neither reply is read by any evidenced consumer, and what a
        // real module answers to them while unassociated has not been measured
        // on the firmware this emulates.
        Rig r;
        r.eng.set_associated(false);
        r.send("AT+CWJAP?\r\n"); r.drain();
        const std::string jap = r.take();
        check("ASSOC-11",
              "AT+CWJAP? deliberately still reports the joined AP while unassociated",
              jap.find(std::string("+CWJAP:\"") + AtEngine::SSID + "\"") != std::string::npos);
        r.send("AT+CIPSTA?\r\n"); r.drain();
        const std::string sta = r.take();
        check("ASSOC-12",
              "AT+CIPSTA? deliberately still reports the configured address too",
              sta.find(std::string("ip:\"") + AtEngine::STA_IP + "\"") != std::string::npos); }
    {   // §16.3: traffic is not modelled. A connection opened while the module
        // is off its network still opens, which is the bound the design states
        // and not an accident of where the flag is read.
        Rig r;
        r.eng.set_associated(false);
        r.connect();
        check("ASSOC-13", "a connection still opens while unassociated - traffic is not modelled",
              r.eng.connected()); }

    // ══ Group G3 — the configurable station address (GH #246 §16.5) ═════

    {   Rig r;
        check("STAIP-01", "the default station address is the synthetic constant",
              r.eng.station_ip() == AtEngine::STA_IP); }
    {   Rig r;
        r.eng.set_station_ip("10.0.0.42");
        r.send("AT+CIFSR\r\n"); r.drain();
        const std::string s = r.take();
        check("STAIP-02", "AT+CIFSR reports the substituted address",
              s.find("+CIFSR:STAIP,\"10.0.0.42\"\r\n") != std::string::npos);
        check("STAIP-03", "...and the default appears nowhere in the reply",
              s.find(AtEngine::STA_IP) == std::string::npos);
        check("STAIP-04", "...with the STAMAC line and the OK framing untouched",
              s.find(std::string("STAMAC,\"") + AtEngine::STA_MAC + "\"") != std::string::npos &&
              s.size() >= 6 && s.compare(s.size() - 6, 6, "\r\nOK\r\n") == 0); }
    {   // BOTH replies that carry the address move together. A substitution
        // that reached AT+CIFSR alone would leave the module contradicting
        // itself about where it is, which is exactly what §16.3 accepts for
        // the ASSOCIATION and refuses here — the address is one value.
        Rig r;
        r.eng.set_station_ip("10.0.0.42");
        r.send("AT+CIPSTA?\r\n"); r.drain();
        const std::string s = r.take();
        check("STAIP-05", "AT+CIPSTA? reports the substituted address too",
              s.find("+CIPSTA:ip:\"10.0.0.42\"\r\n") != std::string::npos);
        check("STAIP-06", "...while the gateway and netmask are NOT invented from it",
              s.find(std::string("gateway:\"") + AtEngine::GATEWAY_IP + "\"") !=
                  std::string::npos &&
              s.find(std::string("netmask:\"") + AtEngine::NETMASK + "\"") !=
                  std::string::npos); }
    {   // The unassociated report wins over the configured address: a module
        // with no network has no address, whichever one it was given.
        Rig r;
        r.eng.set_station_ip("10.0.0.42");
        r.eng.set_associated(false);
        r.send("AT+CIFSR\r\n"); r.drain();
        const std::string s = r.take();
        check("STAIP-07", "an unassociated module still reports 0.0.0.0, not the configured one",
              s.find("+CIFSR:STAIP,\"0.0.0.0\"\r\n") != std::string::npos &&
              s.find("10.0.0.42") == std::string::npos);
        r.eng.set_associated(true);
        r.send("AT+CIFSR\r\n"); r.drain();
        const std::string back = r.take();
        check("STAIP-08", "...and re-associating brings back the CONFIGURED address",
              back.find("+CIFSR:STAIP,\"10.0.0.42\"\r\n") != std::string::npos); }
    {   // Configuration, not session state — the same rule `associated_`
        // follows, and for a stronger reason: a real module's station address
        // is what its network gave it, and AT+RST does not renegotiate it into
        // something the host never asked for.
        Rig r;
        r.eng.set_station_ip("10.0.0.42");
        r.send("AT+RST\r\n"); r.settle(); r.take();
        r.send("AT+CIFSR\r\n"); r.drain();
        const std::string s = r.take();
        check("STAIP-09", "AT+RST does not restore the default address",
              s.find("+CIFSR:STAIP,\"10.0.0.42\"\r\n") != std::string::npos); }

    // ══ Group H — what must NEVER be emitted ════════════════════════════

    {   // One full session across every code path that could tempt a real
        // firmware into one of the forbidden URCs.
        Rig r;
        r.send("\r\nATE0\r\nAT+CIPCLOSE\r\nAT+CIPMUX=0\r\n");
        r.settle();
        r.send("AT+CIPSTART=\"TCP\",\"example.test\",2048\r\n");
        r.settle();
        r.send("AT+CIPSTART=\"TCP\",\"example.test\",2048\r\n");  // already connected
        r.settle();
        r.send("AT+CIPSEND=2\r\n");
        r.settle();
        r.tr.send_cap = 0;                                        // peer will take nothing
        r.send("hi");
        r.settle();
        r.tr.queue_from_peer("D");
        r.settle();
        r.send("AT+RST\r\n");
        r.settle();
        const std::string s = r.take();
        bool clean = true;
        for (const char* forbidden : {"busy p", "ALREADY CONNECTED", "SEND FAIL",
                                      "link is not valid", "no ip", "\r\nready\r\n"}) {
            if (s.find(forbidden) != std::string::npos) {
                clean = false;
                std::printf("        forbidden URC in stream: \"%s\"\n", forbidden);
            }
        }
        check("NEVER-01", "a full session emits none of the never-emit URCs", clean);
        check("NEVER-02",
              "...and AT+RST drops the connection without an unsolicited CLOSED",
              s.find("CLOSED") == std::string::npos); }

    // ══ Group I — the tracing contract ══════════════════════════════════
    //
    // The owner made tracing a first-class requirement with a hard default:
    // NOTHING on by default except connection open/close. These rows pin that
    // from the outside, by capturing what the engine hands to the MODULE'S OWN
    // logging seam (esp01/esp_log.h) — not to spdlog. That is what makes them
    // runnable by a consumer who binds a different sink, and it makes them a
    // test of the seam rather than of somebody else's logging library.
    {
        auto capture = [](LogLevel level, const std::function<void()>& work) {
            g_log.clear();
            set_log_sink([](LogLevel, const std::string& m) { g_log += m; });
            set_log_threshold(level);
            work();
            set_log_sink(nullptr);
            set_log_threshold(LogLevel::Info);
            return g_log;
        };

        // A whole session — commands, prompt, payload, +IPD, close — run at
        // the DEFAULT level. Only the two connection events may appear.
        const std::string quiet = capture(LogLevel::Info, [] {
            Rig r;
            r.send("ATE0\r\nAT+CIPMUX=0\r\n");
            r.settle();
            r.connect();
            r.send("AT+CIPSEND=2\r\n"); r.settle();
            r.send("hi");               r.settle();
            r.tr.queue_from_peer("yo"); r.settle();
            r.send("AT+CIPCLOSE\r\n");  r.settle();
        });
        check("TRACE-01", "at the default level a connection open is reported",
              quiet.find("opened") != std::string::npos);
        check("TRACE-02", "...and the close",
              quiet.find("closed by the guest") != std::string::npos);
        check("TRACE-03",
              "...and NOTHING else - no AT chatter, no prompt, no +IPD, no pacing",
              quiet.find("AT <-") == std::string::npos &&
                  quiet.find("AT ->") == std::string::npos &&
                  quiet.find("+IPD framing") == std::string::npos &&
                  quiet.find("paced") == std::string::npos);

        const std::string dbg = capture(LogLevel::Debug, [] {
            Rig r;
            r.connect();
            r.send("AT+CIPSEND=2\r\n"); r.settle();
            r.send("hi");               r.settle();
            r.tr.queue_from_peer("yo"); r.settle();
        });
        check("TRACE-04", "at debug every AT command received is traced",
              dbg.find("AT <- \"AT+CIPSEND=2\"") != std::string::npos);
        check("TRACE-05", "...every response emitted is traced, escaped so framing is visible",
              dbg.find("AT -> \"\\r\\nOK\\r\\n> \"") != std::string::npos);
        check("TRACE-06", "...the payload byte count is traced",
              dbg.find("payload complete: 2 byte(s)") != std::string::npos);
        check("TRACE-07", "...and the +IPD framing decision is traced",
              dbg.find("+IPD framing 2 byte(s)") != std::string::npos);
        check("TRACE-08", "...but per-byte pacing is not - that is trace level",
              dbg.find("paced") == std::string::npos);

        const std::string trc = capture(LogLevel::Trace, [] {
            Rig r;
            r.connect();
            r.tr.queue_from_peer("yo");
            r.settle();
        });
        check("TRACE-09", "at trace the RX pacing and queue state are visible",
              trc.find("paced") != std::string::npos &&
                  trc.find("ticks/byte") != std::string::npos);
    }

    // ══ Group J — BOTH DRIVE MODES ══════════════════════════════════════
    //
    // The threaded wrapper is OPTIONAL: the core must stay drivable inline, or
    // the wrapper is not optional, it is mandatory-with-extra-steps. So both
    // modes are exercised here, against the same fake transport and the same
    // expected bytes — an alternative mode nothing runs is an alternative mode
    // that rots.
    //
    // Determinism: no row sleeps for a guessed interval. `wait_idle` reports
    // when the worker has drained what it was given and completed a pass, and
    // every loop below is bounded so a stuck wrapper FAILS rather than hangs.

    {   // (a) Constructed but NEVER STARTED — the wrapper must behave exactly
        //     like the bare core, byte for byte. This is the block that proves
        //     "optional" is true, and it deliberately exercises `receive` and
        //     `poll` SEPARATELY: an earlier version called both before
        //     asserting, so either path alone satisfied it and mutations that
        //     broke one were masked by the other (both verified to survive).
        FakeTransport tr;
        ThreadedEsp   esp{tr};
        std::string   guest;
        esp.set_output([&guest](std::uint8_t b) { guest.push_back(static_cast<char>(b)); });
        check("MODE-01", "an unstarted wrapper is not running", !esp.running());

        // No poll() at all: with no worker, `receive` must reach the core
        // directly rather than parking the byte in the inbound queue.
        for (char c : std::string("AT\r\n")) esp.receive(static_cast<std::uint8_t>(c));
        for (int i = 0; i < 64 && esp.wants_tick(); ++i) esp.tick(BYTE_TICKS, BYTE_TICKS);
        check_eq("MODE-02", "driven INLINE, receive() alone answers as the bare core does",
                 guest, "\r\nOK\r\n");
        guest.clear();

        // And the WALL-CLOCK half must still be reachable inline: a connect's
        // reply is deferred until the transport settles, which only `poll()`
        // does. Without a working inline poll() this reply never comes.
        for (char c : std::string("AT+CIPSTART=\"TCP\",\"example.test\",2048\r\n"))
            esp.receive(static_cast<std::uint8_t>(c));
        for (int i = 0; i < 64 && esp.wants_tick(); ++i) esp.tick(BYTE_TICKS, BYTE_TICKS);
        check("MODE-02b", "...and a connect's reply is still deferred, not invented",
              guest.empty());
        esp.poll();
        for (int i = 0; i < 64 && esp.wants_tick(); ++i) esp.tick(BYTE_TICKS, BYTE_TICKS);
        check_eq("MODE-02c", "...until an inline poll() settles the transport", guest,
                 "\r\nOK\r\n"); }

    {   // (b) Started. Same stimulus, same bytes — only the thread differs.
        FakeTransport tr;
        ThreadedEsp   esp{tr};
        std::string   guest;
        esp.set_output([&guest](std::uint8_t b) { guest.push_back(static_cast<char>(b)); });
        esp.start();
        check("MODE-03", "start() brings the worker up", esp.running());
        for (char c : std::string("AT\r\n")) esp.receive(static_cast<std::uint8_t>(c));
        bool settled = esp.wait_idle(2000);
        for (int i = 0; i < 64 && esp.wants_tick(); ++i) esp.tick(BYTE_TICKS, BYTE_TICKS);
        check("MODE-04", "the worker drains guest input without being polled", settled);
        check_eq("MODE-05", "driven THREADED it answers with the identical bytes", guest,
                 "\r\nOK\r\n");
        esp.stop();
        check("MODE-06", "stop() joins and reports it", !esp.running());
        esp.stop();
        check("MODE-07", "...and stop() is idempotent", !esp.running()); }

    {   // (c) A full session on the worker: connect, prompt, payload, +IPD.
        //     The socket half is what actually runs on the other thread, so a
        //     row that only sent `AT` would not exercise it.
        FakeTransport tr;
        ThreadedEsp   esp{tr};
        std::string   guest;
        esp.set_output([&guest](std::uint8_t b) { guest.push_back(static_cast<char>(b)); });
        esp.start();

        auto pump = [&](const std::string& s) {
            for (unsigned char c : s) esp.receive(c);
            for (int i = 0; i < 200; ++i) {
                esp.wait_idle(50);
                for (int j = 0; j < 4096 && esp.wants_tick(); ++j)
                    esp.tick(BYTE_TICKS, BYTE_TICKS);
                if (!esp.wants_tick()) break;
            }
        };
        pump("AT+CIPSTART=\"TCP\",\"example.test\",2048\r\n");
        check_eq("MODE-08", "a connect completes on the worker thread", guest, "\r\nOK\r\n");
        guest.clear();

        pump("AT+CIPSEND=2\r\n");
        check_eq("MODE-09", "...the CIPSEND prompt still comes back byte-exact", guest,
                 "\r\nOK\r\n> ");
        guest.clear();

        pump("hi");
        check_eq("MODE-10", "...the payload is acknowledged", guest, "\r\nSEND OK\r\n");
        check("MODE-11", "...and really reached the transport", tr.sent == "hi");
        guest.clear();

        tr.queue_from_peer("yo");
        // No guest input this time: the worker must notice peer data on its own.
        for (int i = 0; i < 200 && guest.size() < 12; ++i) {
            esp.wait_idle(50);
            for (int j = 0; j < 4096 && esp.wants_tick(); ++j)
                esp.tick(BYTE_TICKS, BYTE_TICKS);
        }
        check_eq("MODE-12", "unsolicited peer data is framed and paced out unprompted", guest,
                 "\r\n+IPD,2:yo");
        esp.stop(); }

    {   // (d) THE DESTRUCTOR JOINS. This is the row the lifetime contract
        //     exists for: a wrapper that detached instead of joining would
        //     leave a thread running over a destroyed object, and under
        //     jnext's cold boot — placement-new at the same address — that is
        //     silent corruption of the newly booted machine, not a crash.
        //
        //     "It did not crash" is NOT a test of that, and neither is "the
        //     thread stopped eventually": a detach plus a stop flag usually
        //     does stop promptly, which is why the first version of this row
        //     SURVIVED replacing join() with detach(). What distinguishes them
        //     is WHEN the destructor returns, so the wrapper is destroyed
        //     while the worker is provably inside a long poll(): a join cannot
        //     return until that poll() has, a detach returns straight through
        //     it. `in_poll` right after destruction is therefore a direct
        //     observation of the join, needing no sleep and no guesswork.
        BlockingPollTransport tr;   // outlives the wrapper, deliberately
        tr.block_for = std::chrono::milliseconds(200);
        {
            ThreadedEsp esp{tr};
            esp.start();
            for (int i = 0; i < 2000 && !tr.in_poll.load(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            check("MODE-13", "the worker really ran while the wrapper was alive",
                  tr.in_poll.load() && tr.polls.load() > 0);
            // Destroyed here, WITHOUT an explicit stop() and with the worker
            // mid-poll — the shape a forgetful owner produces.
        }
        check("MODE-14",
              "destroying a running wrapper JOINS: the destructor cannot return "
              "while the worker is still inside poll()",
              !tr.in_poll.load()); }

    {   // (e) `tick()` must not inherit a worker stall. Any transport that
        //     blocks inside a call the worker makes under the core lock — a
        //     third-party one, since the shipped transport no longer blocks
        //     anywhere — would be handed straight to the emulation thread by a
        //     blocking lock in `tick()`, which is the whole thing this class
        //     exists to avoid.
        //
        //     The bound is deliberately huge — the worker blocks for 300 ms
        //     and `tick()` is allowed 200 ms — because a try-lock `tick()`
        //     takes microseconds. Only a genuinely blocking implementation can
        //     exceed it, so this cannot flake under a loaded box; it just has
        //     to not be a blocking lock.
        BlockingPollTransport tr;
        ThreadedEsp           esp{tr};
        std::string           guest;
        esp.set_output([&guest](std::uint8_t b) { guest.push_back(static_cast<char>(b)); });
        tr.block_for = std::chrono::milliseconds(300);
        esp.start();
        // Wait until the worker is provably inside the blocking poll().
        for (int i = 0; i < 2000 && !tr.in_poll.load(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        check("MODE-15", "the worker is inside a long poll()", tr.in_poll.load());

        const auto t0 = std::chrono::steady_clock::now();
        esp.tick(BYTE_TICKS, BYTE_TICKS);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();
        check("MODE-16", "tick() returns immediately rather than waiting for it", ms < 200);
        tr.block_for = std::chrono::milliseconds(0);
        esp.stop(); }

    // ══ Group K — the worker must not starve the wire ═══════════════════
    //
    // Three properties, all of them found MISSING by review rather than by a
    // green test, and all three measured on the version that lacked them.
    // Their common cause was one line: the worker held the engine lock across
    // `EspTransport::poll()`.

    {   // STALL-01 — THE ONE THAT MATTERS. Bytes already queued for the guest
        //     must keep flowing at their paced rate while the transport is
        //     stalled. Measured on the version that held the lock across the
        //     transport poll: 11 827 226 `tick()` calls over 400 ms of a
        //     500 ms stall delivered ZERO of these 39 bytes.
        //
        //     This is not a latency nicety. The emulation thread is not
        //     blocked — that is the entire point of the wrapper — so real
        //     T-states elapse throughout, and the receivers on the far end of
        //     this wire have no retry.
        SlowResolveTransport tr;
        tr.block_for = std::chrono::milliseconds(500);
        ThreadedEsp esp{tr};
        std::string guest;
        esp.set_output([&guest](std::uint8_t b) { guest.push_back(static_cast<char>(b)); });

        // Both events land INLINE, before the worker exists, so the ordering
        // is deterministic rather than raced: AT+RST queues its 36-byte reply
        // into the guest-bound wire, then AT+CIPSTART puts the transport into Resolving.
        for (unsigned char c : std::string("AT+RST\r\n")) esp.receive(c);
        const std::string reset_reply = "\r\nOK\r\n\r\nWIFI CONNECTED\r\n\r\nWIFI GOT IP\r\n";
        for (unsigned char c : std::string("AT+CIPSTART=\"TCP\",\"example.test\",80\r\n"))
            esp.receive(c);
        check("STALL-01a", "nothing has been delivered yet - no tick() has run", guest.empty());

        esp.start();
        for (int i = 0; i < 5000 && !tr.in_poll.load(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        check("STALL-01b", "the worker is provably stalled inside the transport poll",
              tr.in_poll.load());

        // Pace from THIS thread — standing in for the emulation thread, which
        // keeps executing Z80 instructions regardless of any ESP-side stall.
        for (int i = 0; i < 4096 && guest.size() < reset_reply.size(); ++i)
            esp.tick(BYTE_TICKS, BYTE_TICKS);
        const bool still_stalled = tr.in_poll.load();
        check_eq("STALL-01", "queued bytes reach the wire DURING a transport stall", guest,
                 reset_reply);
        check("STALL-01c", "...and they did so while the stall was still in progress",
              still_stalled);
        esp.stop(); }

    {   // STALL-02 — shutdown is bounded when the transport honours its
        //     contract. Measured on a CONTRACT-VIOLATING transport that blocks
        //     2000 ms in poll(): the destructor took 2007 ms, which in jnext
        //     is the emulator frozen for two seconds on Reset. That case
        //     cannot be fixed here — joining a thread parked in a syscall is
        //     unbounded for anyone — so it is a stated contract
        //     (`EspTransport::poll`) and the row pins the other side of it:
        //     given a transport that does NOT block, destruction while a
        //     connect is still outstanding must be prompt.
        //
        //     The poll interval is deliberately 2 SECONDS, far longer than the
        //     bound asserted. That is what makes the row discriminative: it
        //     fails unless shutdown actively wakes the worker, rather than
        //     waiting for its next scheduled pass.
        //
        //     KNOWN LIMIT OF THIS ROW'S SHAPE, recorded because the identical
        //     trap was found in esp_socket_test's ASYNC-06/07 during review and
        //     the lesson is worth more than either row: IT TIMES THE
        //     DESTRUCTOR, which is a call that merely FOLLOWS the operation
        //     that could stall, not one that contains it. It discriminates only
        //     because `AsyncResolveTransport` never blocks anywhere, so there
        //     is no earlier call for a stall to hide in. Give that fake a slow
        //     `poll()` and the stall relocates to `start()`/the first pass:
        //     this row goes quiet and still passes. TIME THE CALL THAT
        //     CONTAINS THE STALL. (ASYNC-11 in esp_socket_test is that fix
        //     applied on the other side: it times the `poll()` that starts a
        //     lookup, not a later one.)
        AsyncResolveTransport tr;
        auto esp = std::unique_ptr<ThreadedEsp>(
            new ThreadedEsp(tr, /*listener=*/nullptr, /*resolver=*/nullptr, /*pinger=*/nullptr, /*sntp=*/nullptr,
                            std::chrono::milliseconds(2000)));
        esp->start();
        for (unsigned char c : std::string("AT+CIPSTART=\"TCP\",\"example.test\",80\r\n"))
            esp->receive(c);
        // Wait for the WORKER to have picked the command up — the transport
        // reaching Resolving is proof, and it costs nothing, whereas
        // `wait_idle` would wait out the deliberately long poll interval and
        // swallow the very window this row is timing.
        for (int i = 0; i < 5000 && tr.state() != TransportState::Resolving; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        check("STALL-02a", "the connect is outstanding on the worker at destruction",
              tr.state() == TransportState::Resolving);

        // Time the DESTRUCTOR and nothing else.
        const auto t0 = std::chrono::steady_clock::now();
        esp.reset();
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();
        check("STALL-02",
              "destroying the wrapper mid-connect completes promptly, not at the next "
              "scheduled pass",
              ms < 500); }

    {   // STALL-03 — installing a sink must never wait on the worker.
        //     `set_output` used to take the engine lock, which meant it
        //     inherited whatever the worker was doing. A slow `send()` is used
        //     to hold that lock: it is another deliberate contract violation,
        //     and it is the only way to make the LOCKED half of the worker
        //     pass long enough to observe the difference — with the transport
        //     poll now unlocked, a slow poll() no longer holds it at all.
        SlowSendTransport tr;
        tr.send_delay = std::chrono::milliseconds(400);
        ThreadedEsp esp{tr};
        esp.set_output([](std::uint8_t) {});
        for (unsigned char c : std::string("AT+CIPSTART=\"TCP\",\"example.test\",80\r\n"))
            esp.receive(c);
        esp.poll();                       // inline: settles the connect
        for (unsigned char c : std::string("AT+CIPSEND=2\r\n")) esp.receive(c);
        esp.start();
        for (unsigned char c : std::string("hi")) esp.receive(c);   // -> flush_outbound -> send()
        for (int i = 0; i < 5000 && !tr.in_send.load(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        check("STALL-03a", "the worker is inside a slow send(), holding the engine lock",
              tr.in_send.load());

        const auto t0 = std::chrono::steady_clock::now();
        esp.set_output([](std::uint8_t) {});
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();
        check("STALL-03", "set_output() returns without waiting for the engine lock", ms < 150);
        esp.stop(); }

    {   // STALL-04 — A THROWING TRANSPORT MUST NOT ABORT THE PROCESS.
        //     `EspTransport`'s methods run on the worker thread, and an
        //     exception escaping a std::thread entry point is `std::terminate`
        //     — a process abort, not an error anyone can handle. The wrapper
        //     has to lose the pass and keep going, which is the same policy
        //     the resolver thread uses in esp_socket.cpp.
        //
        //     The transport throws on its FIRST poll only, then behaves. That
        //     is what makes this a real row rather than a crash test: with the
        //     guard, the worker survives and the LATER passes still complete
        //     the connect, so the guest gets its `OK` — proving the worker was
        //     not merely alive but still working. Without the guard the suite
        //     dies with SIGABRT and the harness reports a crashed suite, which
        //     is loud but tells you less.
        //
        //     Deliberately not forked, unlike esp_socket_test's SIG rows: this
        //     suite is portable by construction (nothing here names a POSIX
        //     header) and buying a tidier failure mode with <sys/wait.h> would
        //     cost the property that a consumer can run it anywhere.
        ThrowOnceTransport tr;
        ThreadedEsp esp{tr};
        std::string guest;
        esp.set_output([&guest](std::uint8_t b) { guest.push_back(static_cast<char>(b)); });
        esp.start();
        for (unsigned char c : std::string("AT+CIPSTART=\"TCP\",\"example.test\",80\r\n"))
            esp.receive(c);

        bool ok_seen = false;
        for (int i = 0; i < 3000 && !ok_seen; ++i) {
            for (int k = 0; k < 256 && esp.wants_tick(); ++k) esp.tick(1, 1);
            if (guest.find("OK") != std::string::npos) ok_seen = true;
            else std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        check("STALL-04a", "the worker recorded the exception rather than dying on it",
              esp.pass_exceptions() >= 1 && tr.threw.load());
        check("STALL-04",
              "a transport that throws on the worker costs one service pass, not the "
              "process: the connect still completes afterwards",
              ok_seen);
        esp.stop(); }

    {   // STALL-05 / STALL-06 — GH #327. BYTES THE ESP HAS ALREADY COMMITTED TO
        //     ITS UART MUST LEAVE AT THE BAUD RATE WHILE THE WORKER HOLDS THE
        //     ENGINE LOCK. A real ESP-01 clocks a framed message out back to
        //     back and never idles mid-message; NextSync 1.2's `receive_slow()`
        //     (nextsync.c:187-201) polls the UART status only 20 times between
        //     the bytes of a `+IPD,<n>:` header and abandons the packet on a
        //     longer gap (ESP-AT firmware / NextSync 1.2). Under wine the worker
        //     holds the lock across Winsock send/recv for 1-25 ms, and tick()
        //     used to drop the elapsed time then.
        //
        //     Here the lock is held by a 400 ms send(); the 8 bytes of the
        //     AT+CIPSEND prompt were queued BEFORE and not ticked out.
        SlowSendTransport tr;
        tr.send_delay = std::chrono::milliseconds(400);
        ThreadedEsp esp{tr};
        std::string guest;
        esp.set_output([&guest](std::uint8_t b) { guest.push_back(static_cast<char>(b)); });
        for (unsigned char c : std::string("AT+CIPSTART=\"TCP\",\"example.test\",80\r\n"))
            esp.receive(c);
        esp.poll();                       // inline: settles the connect
        for (int i = 0; i < 4096 && esp.wants_tick(); ++i) esp.tick(BYTE_TICKS, BYTE_TICKS);
        guest.clear();
        for (unsigned char c : std::string("AT+CIPSEND=2\r\n")) esp.receive(c);   // queues "\r\nOK\r\n> ", not ticked
        esp.start();
        for (unsigned char c : std::string("hi")) esp.receive(c);   // -> flush_outbound -> send()
        for (int i = 0; i < 5000 && !tr.in_send.load(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        check("STALL-05a", "the worker is inside a slow send(), holding the engine lock",
              tr.in_send.load());

        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < 64; ++i) esp.tick(BYTE_TICKS, BYTE_TICKS);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();
        const bool still_held = tr.in_send.load();
        check_eq("STALL-05", "committed bytes reach the guest DURING the worker's lock hold",
                 guest, "\r\nOK\r\n> ");
        check("STALL-05b", "...and they were delivered while the lock was still held", still_held);
        check("STALL-06", "tick() never blocks on the engine lock (64 ticks well inside the 400 ms hold)",
              ms < 150);
        esp.stop(); }

    {   // GWIRE-01 — GH #327. A +IPD message (header AND payload) is committed
        //     to the guest-bound wire as ONE unit. With a concurrent consumer a
        //     producer preempted between header and payload would leave the
        //     wire idle mid-message, the gap NextSync cannot tolerate.
        Rig r;
        r.connect();
        const std::uint64_t before = r.eng.wire_commits();
        r.tr.queue_from_peer(std::string(300, 'x'));
        r.eng.poll();
        check("GWIRE-01", "one 300-byte +IPD is one wire commit of header + payload",
              r.eng.wire_commits() == before + 1 &&
                  r.eng.pending_to_guest() == std::string("\r\n+IPD,300:").size() + 300); }

    {   // GWIRE-02 — GH #327. The NEXT chunk is cut by tick() the moment the
        //     wire drains, not by the worker's next pass: with the worker
        //     asleep for 2 s, 2 100 bytes (> MAX_IPD_CHUNK 2048) must still
        //     reach the guest as two frames inside 200 ms.
        FakeTransport tr;
        ThreadedEsp esp{tr, nullptr, nullptr, nullptr, nullptr, std::chrono::milliseconds(2000)};
        std::string guest;
        esp.set_output([&guest](std::uint8_t b) { guest.push_back(static_cast<char>(b)); });
        for (unsigned char c : std::string("AT+CIPSTART=\"TCP\",\"example.test\",2048\r\n"))
            esp.receive(c);
        esp.poll();
        for (int i = 0; i < 4096 && esp.wants_tick(); ++i) esp.tick(BYTE_TICKS, BYTE_TICKS);
        guest.clear();
        const std::string payload(2100, 'z');
        tr.queue_from_peer(payload);
        esp.start();
        esp.wait_idle(1000);              // the worker's first pass has run; it now sleeps 2 s
        const std::string want = "\r\n+IPD,2048:" + payload.substr(0, 2048) +
                                 "\r\n+IPD,52:" + payload.substr(2048);
        const auto t0 = std::chrono::steady_clock::now();
        while (guest.size() < want.size() &&
               std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(200))
            esp.tick(BYTE_TICKS, BYTE_TICKS);
        check("GWIRE-02", "the second chunk is cut by tick() when the first drains, not by the worker",
              guest == want);
        esp.stop(); }

    {   // GWIRE-03 — GH #327. tick() is span-based (PACE-02): a span of N byte
        //     times releases N bytes, however many that is. The wire hands bytes
        //     to the sink in 64-byte chunks, so a span of 150 must cross chunks.
        Rig r;
        r.connect();
        r.tr.queue_from_peer(std::string(200, 'p'));
        r.eng.poll();
        r.eng.tick(BYTE_TICKS * 150, BYTE_TICKS);
        check("GWIRE-03", "one 150-byte-time span releases exactly 150 bytes (more than one 64-byte chunk)",
              r.guest.size() == 150); }

    {   // GWIRE-04 — GH #327. The UDP +IPD (datagram branch of frame_ipd) is
        //     also ONE commit, header + payload, for the same reason as GWIRE-01.
        Rig r;
        r.connect_udp();
        const std::uint64_t before = r.eng.wire_commits();
        r.tr.queue_datagram_from_peer(std::string(48, 'N'));
        r.eng.poll();
        check("GWIRE-04", "one 48-byte datagram is one wire commit of header + payload",
              r.eng.wire_commits() == before + 1 &&
                  r.eng.pending_to_guest() == std::string("\r\n+IPD,48:").size() + 48); }

    {   // GWIRE-05 — GH #327. queue()/queue_raw() commit a reply as ONE unit: a
        //     reply pushed byte by byte would reopen the mid-message gap.
        Rig r;
        r.send("ATE0\r\n");
        r.settle();
        r.take();
        const std::uint64_t before = r.eng.wire_commits();
        r.send("AT\r\n");
        check("GWIRE-05", "the six-byte reply to AT is one wire commit",
              r.eng.wire_commits() == before + 1 && r.eng.pending_to_guest() == 6); }

    {   // GWIRE-06 — GH #327. tick() frames a waiting +IPD itself the moment the
        //     wire is idle and quiet, before releasing (the inline drive mode).
        //     Setup: a command line is in flight when the data is polled, so
        //     poll() cannot frame it; the guest then types a non-command byte,
        //     which makes the wire quiet without any poll in between.
        Rig r;
        r.send("ATE0\r\n");
        r.settle();
        r.connect();
        r.send("A");
        r.tr.queue_from_peer("hello");
        r.eng.poll();
        const bool held = r.eng.pending_to_guest() == 0 && r.eng.pending_from_peer() == 5;
        r.send("X");
        r.eng.tick(1, 1);
        check("GWIRE-06", "tick() frames the waiting +IPD itself once the wire is quiet",
              held && r.eng.pending_to_guest() + r.guest.size() == std::string("\r\n+IPD,5:hello").size()); }

    // ══ Group K — multiplexing and server mode (GH #210) ═══════════════
    //
    // THE FIRST FOUR ROWS ARE THE ONES THAT MATTER, and they are first for that
    // reason. `AT+CIPMUX=1` exists now, but the power-on default does not
    // change and nextsync — which never sends the command and whose `+IPD`
    // reader silently CORRUPTS the multiplexed form rather than rejecting it —
    // must keep seeing exactly the bytes it saw before. MUX-10..13 pin both
    // wire forms against each other so that neither can drift into the other's
    // session.

    {   Rig r;
        check("MUX-01",
              "the power-on default is CIPMUX=0 - no command can correct a wrong "
              "default at run time, so this is the value nextsync depends on",
              !r.eng.cipmux()); }
    {   Rig r;
        r.send("AT+CIPMUX=1\r\n"); r.drain();
        check("MUX-02", "...and AT+CIPMUX=1 really changes it, rather than being humoured",
              r.eng.cipmux()); }

    {   // THE NEXTSYNC GUARD. A session that never mentioned CIPMUX gets the
        // unmultiplexed form, byte for byte, exactly as it did before GH #210.
        Rig r;
        r.connect();
        r.tr.queue_from_peer("hello");
        r.settle();
        check_eq("MUX-10",
                 "a CIPMUX=0 session still sees the unmultiplexed +IPD,<len>: - the one "
                 "thing GH #210 could have broken silently",
                 r.take(), "\r\n+IPD,5:hello"); }
    {   // The other side of the same guard, on the SAME outbound connection.
        Rig r;
        r.send("AT+CIPMUX=1\r\n"); r.settle(); r.take();
        r.connect();
        r.tr.queue_from_peer("hello");
        r.settle();
        check_eq("MUX-11",
                 "a CIPMUX=1 session's outbound connection sees +IPD,<id>,<len>: with "
                 "id 0",
                 r.take(), "\r\n+IPD,0,5:hello"); }
    {   // And a connection opened BEFORE the mode changed keeps its framing.
        // The mode cannot in fact change under it (MUX-05 is why), so this is
        // the belt to that braces: the flag is per connection, not global.
        Rig r;
        r.connect();
        r.send("AT+CIPMUX=1\r\n"); r.settle();
        r.take();
        r.tr.queue_from_peer("hi");
        r.settle();
        check_eq("MUX-12",
                 "a connection opened under CIPMUX=0 keeps the unmultiplexed +IPD even "
                 "after the mode command is attempted",
                 r.take(), "\r\n+IPD,2:hi"); }
    {   Rig r;
        r.connect();
        r.tr.peer_closes();
        r.settle();
        check_eq("MUX-13",
                 "and its CLOSED stays unprefixed - NXtel matches a 5-byte 'OSED\\r' "
                 "window",
                 r.take(), "\r\nCLOSED\r\n"); }
    {   // THE GUEST-INITIATED CLOSE TAKES THE SAME DECISION, which it did not
        // before: `cmd_cipclose` emitted a bare `CLOSED` unconditionally. That
        // was unreachable-by-construction until CIPMUX=1 existed, and once it
        // did, a session framed `+IPD,0,<len>:` throughout would have been
        // handed an unprefixed `CLOSED` by this one path.
        Rig r;
        r.connect();
        r.send("AT+CIPCLOSE\r\n"); r.settle();
        check_eq("MUX-14",
                 "AT+CIPCLOSE on a CIPMUX=0 connection answers the v1.0 bytes exactly",
                 r.take(), "\r\nCLOSED\r\n\r\nOK\r\n"); }
    {   Rig r;
        r.send("AT+CIPMUX=1\r\n"); r.settle(); r.take();
        r.connect();
        r.send("AT+CIPCLOSE\r\n"); r.settle();
        check_eq("MUX-15",
                 "...and on a CIPMUX=1 connection it carries the id, like every other "
                 "CLOSED path",
                 r.take(), "\r\n0,CLOSED\r\n\r\nOK\r\n"); }

    {   Rig r; r.send("AT+CIPMUX=2\r\n"); r.drain();
        check_eq("MUX-03", "AT+CIPMUX=2 is not a mode - ERROR", r.take(), "\r\nERROR\r\n"); }
    {   Rig r; r.send("AT+CIPMUX=\r\n"); r.drain();
        check_eq("MUX-04", "AT+CIPMUX with no argument - ERROR", r.take(), "\r\nERROR\r\n"); }

    {   // Real firmware: "This mode can only be changed after all connections
        // are disconnected". The peer was promised one framing and cannot
        // renegotiate.
        Rig r;
        r.connect();
        r.send("AT+CIPMUX=1\r\n"); r.drain();
        check_eq("MUX-05", "AT+CIPMUX=1 is refused while a connection is open", r.take(),
                 "\r\nERROR\r\n");
        check("MUX-05b", "...and the mode really did not move", !r.eng.cipmux()); }
    {   // The deliberate deviation (simplification 8c): a request for the mode
        // already in force is a no-op, not a change — which is what keeps
        // NXtel's init `AT+CIPMUX=0` answering OK in every circumstance it
        // answered OK before.
        Rig r;
        r.connect();
        r.send("AT+CIPMUX=0\r\n"); r.drain();
        check_eq("MUX-06", "AT+CIPMUX=0 while a connection is open is a NO-OP, still OK",
                 r.take(), "\r\nOK\r\n"); }
    {   Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.settle(); r.take();
        r.send("AT+CIPMUX=0\r\n"); r.drain();
        check_eq("MUX-07",
                 "AT+CIPMUX=0 is refused while the server is listening - a server is a "
                 "promise of multiplexed framing to whoever connects next",
                 r.take(), "\r\nERROR\r\n");
        check("MUX-07b", "...and the server is still up", r.eng.server_listening()); }
    {   Rig r;
        r.send("AT+CIPMUX=1\r\n"); r.settle(); r.take();
        r.send("AT+RST\r\n"); r.drain(); r.take();
        check("MUX-08", "AT+RST restores the CIPMUX=0 power-on default", !r.eng.cipmux()); }

    // ── AT+CIPSERVER ──────────────────────────────────────────────────────

    {   Rig r;
        r.send("AT+CIPSERVER=1,4000\r\n"); r.drain();
        check_eq("SRV-01",
                 "AT+CIPSERVER=1 without AT+CIPMUX=1 first is ERROR (ESP-AT: a server "
                 "can only be created when multiple connections are activated)",
                 r.take(), "\r\nERROR\r\n");
        check("SRV-01b", "...and nothing was bound", r.lsn.open_calls == 0); }
    {   Rig r;
        r.send("AT+CIPMUX=1\r\n"); r.drain(); r.take();
        r.send("AT+CIPSERVER=1,4000\r\n"); r.drain();
        check_eq("SRV-02", "AT+CIPSERVER=1,<port> answers OK", r.take(), "\r\nOK\r\n");
        check("SRV-02b", "...and the listener really bound that port",
              r.eng.server_listening() && r.eng.server_port() == 4000); }
    {   Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,0\r\n"); r.drain(); r.take();
        check("SRV-03",
              "port 0 is refused although the socket layer accepts it: it means 'let "
              "the OS choose', and a guest that named no port cannot be told which it got",
              !r.eng.server_listening()); }
    {   Rig r;
        r.send("AT+CIPMUX=1\r\n"); r.drain(); r.take();
        r.send("AT+CIPSERVER=1\r\n"); r.drain();
        check_eq("SRV-04", "AT+CIPSERVER=1 with no port is ERROR", r.take(), "\r\nERROR\r\n"); }
    {   Rig r;
        r.send("AT+CIPMUX=1\r\n"); r.drain(); r.take();
        r.send("AT+CIPSERVER=1,4000,7\r\n"); r.drain();
        check_eq("SRV-05", "trailing arguments are refused, not ignored", r.take(),
                 "\r\nERROR\r\n"); }
    {   Rig r;
        r.send("AT+CIPMUX=1\r\n"); r.drain(); r.take();
        r.send("AT+CIPSERVER=2,4000\r\n"); r.drain();
        check_eq("SRV-06", "mode 2 does not exist - ERROR", r.take(), "\r\nERROR\r\n"); }
    {   // A BIND FAILURE MUST NEVER WIDEN ANYTHING. The engine has one answer
        // available and it is `ERROR`; there is no second port and no second
        // address to try, which is the whole consequence of design doc §13.4.
        Rig r;
        r.lsn.refuse_open = true;
        r.send("AT+CIPMUX=1\r\n"); r.drain(); r.take();
        r.send("AT+CIPSERVER=1,4000\r\n"); r.drain();
        check_eq("SRV-07", "a bind failure answers ERROR", r.take(), "\r\nERROR\r\n");
        check("SRV-07b", "...and leaves nothing listening", !r.eng.server_listening());
        check("SRV-07c", "...having tried exactly once - no retry, no fallback port",
              r.lsn.open_calls == 1); }
    {   Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.drain(); r.take();
        r.send("AT+CIPSERVER=1,4001\r\n"); r.drain();
        check_eq("SRV-08", "a second AT+CIPSERVER=1 while one is running is ERROR",
                 r.take(), "\r\nERROR\r\n");
        check("SRV-08b", "...and the running server is untouched",
              r.eng.server_port() == 4000 && r.lsn.open_calls == 1); }
    {   // A consumer that built no listener. Indistinguishable from a failed
        // bind on purpose: neither tells the guest anything it can act on.
        FakeTransport tr;
        AtEngine      eng{tr};
        std::string   guest;
        eng.set_output([&guest](std::uint8_t b) { guest.push_back(static_cast<char>(b)); });
        for (unsigned char c : std::string("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"))
            eng.receive(c);
        for (int i = 0; i < 200000 && eng.wants_tick(); ++i) eng.tick(1, 1);
        check_eq("SRV-09", "an engine built with NO listener answers ERROR to CIPSERVER",
                 guest, "\r\nOK\r\n\r\nERROR\r\n");
        check("SRV-09b", "...and reports no server", !eng.server_listening()); }
    {   Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.drain(); r.take();
        r.send("AT+CIPSERVER=0\r\n"); r.drain();
        check_eq("SRV-10", "AT+CIPSERVER=0 stops the server and answers OK", r.take(),
                 "\r\nOK\r\n");
        check("SRV-10b", "...and the port is released", !r.eng.server_listening() &&
              r.lsn.close_calls == 1); }
    {   // Deliberate deviation (simplification 8b): real firmware says OK. The
        // one evidenced sender of this line turns the server off at init and
        // has always been answered ERROR here, because v1.0 had no such command
        // at all — so ERROR is the spelling that changes nothing for it.
        Rig r;
        r.send("AT+CIPSERVER=0\r\n"); r.drain();
        check_eq("SRV-11", "AT+CIPSERVER=0 with no server running is ERROR", r.take(),
                 "\r\nERROR\r\n"); }
    {   Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.drain(); r.take();
        r.send("AT+CIPSERVER=0,1\r\n"); r.drain();
        check_eq("SRV-12", "ESP-AT's <close_all> argument is refused, not ignored",
                 r.take(), "\r\nERROR\r\n");
        check("SRV-12b", "...and the server is still running", r.eng.server_listening()); }
    {   Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.drain(); r.take();
        r.send("AT+RST\r\n"); r.drain(); r.take();
        check("SRV-13",
              "AT+RST closes the server - a listening port that outlived the module "
              "that opened it is how this leaks",
              !r.eng.server_listening() && r.lsn.close_calls == 1); }

    // ── Accepted connections ──────────────────────────────────────────────

    {   Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.settle(); r.take();
        add_inbound(r.lsn);
        r.settle();
        // `[<conn_id>,]CONNECT` — "A network connection of which ID is
        // <conn_id> is established" (ESP-AT, AT Messages table).
        check_eq("SRV-14", "an accepted connection is announced as <id>,CONNECT", r.take(),
                 "\r\n1,CONNECT\r\n");
        check("SRV-14b", "...and occupies one inbound slot", r.eng.inbound_connections() == 1); }
    {   Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.settle(); r.take();
        FakeTransport* peer = add_inbound(r.lsn);
        r.settle(); r.take();
        peer->queue_from_peer("DZRP");
        r.settle();
        check_eq("SRV-15", "its inbound data is framed with the multiplexed +IPD",
                 r.take(), "\r\n+IPD,1,4:DZRP"); }
    {   Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.settle(); r.take();
        FakeTransport* peer = add_inbound(r.lsn);
        r.settle(); r.take();
        r.send("AT+CIPSEND=1,5\r\n"); r.drain();
        check_eq("SRV-16", "AT+CIPSEND=<id>,<len> issues the same prompt, byte for byte",
                 r.take(), "\r\nOK\r\n> ");
        r.send("PONG!"); r.settle();
        check_eq("SRV-16b", "...and the payload is acknowledged", r.take(),
                 "\r\nSEND OK\r\n");
        check("SRV-16c", "...having reached THAT connection's transport", peer->sent == "PONG!");
        check("SRV-16d", "...and not the outbound one", r.tr.sent.empty()); }
    {   Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.settle(); r.take();
        add_inbound(r.lsn);
        r.settle(); r.take();
        r.send("AT+CIPSEND=5\r\n"); r.drain();
        check_eq("SRV-17",
                 "the single-connection AT+CIPSEND=<len> form is ERROR under CIPMUX=1 - "
                 "the argument list is read from the MODE, never sniffed from the text",
                 r.take(), "\r\nERROR\r\n"); }
    {   Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.settle(); r.take();
        add_inbound(r.lsn);
        r.settle(); r.take();
        r.send("AT+CIPSEND=2,5\r\n"); r.drain();
        check_eq("SRV-18", "AT+CIPSEND to a link id with no connection is ERROR", r.take(),
                 "\r\nERROR\r\n"); }
    {   Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.settle(); r.take();
        FakeTransport* peer = add_inbound(r.lsn);
        r.settle(); r.take();
        peer->peer_closes();
        r.settle();
        // `[<conn_id>,]CLOSED` — "A network connection of which ID is
        // <conn_id> ends" (ESP-AT, AT Messages table).
        check_eq("SRV-19", "a peer close is announced as <id>,CLOSED", r.take(),
                 "\r\n1,CLOSED\r\n");
        check("SRV-19b", "...and the slot is free again", r.eng.inbound_connections() == 0); }
    {   Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.settle(); r.take();
        FakeTransport* first = add_inbound(r.lsn);
        r.settle(); r.take();
        first->peer_closes();
        r.settle(); r.take();
        add_inbound(r.lsn);
        r.settle();
        check_eq("SRV-20", "a released slot is reused, so the next peer is id 1 again",
                 r.take(), "\r\n1,CONNECT\r\n"); }
    {   // FOUR inbound slots, because slot 0 is the outbound one
        // (simplification 8a). The fifth peer is closed at once rather than
        // left open on its own side and invisible on ours.
        Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.settle(); r.take();
        // Counted through `close_tally`: the fifth peer is deleted in the same
        // pass that closes it (GH #241).
        int closes[5] = {};
        for (int i = 0; i < 5; ++i) add_inbound(r.lsn)->close_tally = &closes[i];
        for (int i = 0; i < 8; ++i) r.settle();
        check_eq("SRV-21", "four peers are accepted as ids 1..4, in order", r.take(),
                 "\r\n1,CONNECT\r\n\r\n2,CONNECT\r\n\r\n3,CONNECT\r\n\r\n4,CONNECT\r\n");
        check("SRV-21b", "...and the fifth is closed rather than silently held",
              r.eng.inbound_connections() == 4 && closes[4] == 1); }
    {   // The reason for 8a, asserted rather than asserted about: accepting a
        // peer must not cost the guest the connection slot it dials out on.
        Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.settle(); r.take();
        add_inbound(r.lsn);
        r.settle(); r.take();
        r.send("AT+CIPSTART=\"TCP\",\"example.test\",2048\r\n"); r.settle();
        check_eq("SRV-22", "an inbound connection never takes slot 0 - AT+CIPSTART still "
                 "works while a peer is connected",
                 r.take(), "\r\nOK\r\n");
        check("SRV-22b", "...and both connections are live",
              r.eng.connected() && r.eng.inbound_connections() == 1); }
    {   // AT+CIPSERVER=0 stops ACCEPTING. Dropping a live debug session because
        // its listener was retired would be a surprise nothing asked for.
        Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.settle(); r.take();
        FakeTransport* peer = add_inbound(r.lsn);
        r.settle(); r.take();
        r.send("AT+CIPSERVER=0\r\n"); r.settle(); r.take();
        peer->queue_from_peer("still here");
        r.settle();
        check_eq("SRV-23",
                 "an established inbound connection survives AT+CIPSERVER=0 and keeps "
                 "delivering",
                 r.take(), "\r\n+IPD,1,10:still here"); }

    {   // THE BORROWED TRANSPORT IS NEVER RELEASED. Slot 0's transport belongs
        // to the host and outlives the engine, so the paths that free an
        // ACCEPTED one — a CLOSED that retires a connection, and AT+RST, which
        // sweeps every slot — must leave it alone. Freeing it does not crash
        // here (the deleter refuses), it NULLS the slot, and the next
        // AT+CIPSTART dereferences it. Both routes are exercised because they
        // are separate call sites.
        Rig r;
        r.connect();
        r.tr.peer_closes();
        r.settle(); r.take();
        r.send("AT+CIPSTART=\"TCP\",\"example.test\",2048\r\n"); r.settle();
        check_eq("SRV-24",
                 "slot 0's transport survives its own connection closing - a reconnect "
                 "after CLOSED still works",
                 r.take(), "\r\nOK\r\n"); }
    {   Rig r;
        r.connect();
        r.send("AT+RST\r\n"); r.settle(); r.take();
        r.send("AT+CIPSTART=\"TCP\",\"example.test\",2048\r\n"); r.settle();
        check_eq("SRV-25", "...and survives AT+RST sweeping every slot", r.take(),
                 "\r\nOK\r\n"); }

    // ── AT+CIPCLOSE=<id> (GH #211) ────────────────────────────────────────
    //
    // GH #210 shipped without the argument form because DeZog closes from its
    // end. A peer that WEDGES rather than closing is the case that reopened it:
    // four wedged peers occupy all four inbound slots for the rest of the
    // session, and the guest had nothing to say about it.
    //
    // TWO PROPERTIES CARRY THE WHOLE GROUP. The named connection — and ONLY the
    // named one — goes, slot included; and the bare spelling is untouched,
    // because nextsync loops that one and never sends `AT+CIPMUX`.

    {   Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.settle(); r.take();
        // The engine deletes the peer inside the close it answers, so the close
        // is counted somewhere that outlives it (GH #241).
        int closes = 0;
        add_inbound(r.lsn)->close_tally = &closes;
        r.settle(); r.take();
        r.send("AT+CIPCLOSE=1\r\n"); r.settle();
        // `[<conn_id>,]CLOSED` then the result code, exactly as the bare
        // spelling frames its own close (MUX-14/MUX-15).
        check_eq("CLS-01", "AT+CIPCLOSE=<id> answers <id>,CLOSED then OK", r.take(),
                 "\r\n1,CLOSED\r\n\r\nOK\r\n");
        check("CLS-01b", "...and the slot is free again", r.eng.inbound_connections() == 0);
        check("CLS-01c", "...having really closed that peer's socket", closes == 1);
        r.settle();
        check_eq("CLS-01d",
                 "...and the peer-close path does not then announce it a second time",
                 r.take(), ""); }

    {   // EVERY inbound slot, and the id in the notification is the slot's own.
        // Closed out of order on purpose: a bug that closed "the first live
        // one" would pass a 1,2,3,4 sweep.
        Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.settle(); r.take();
        // One tally per peer, each outliving its transport (GH #241).
        int closes[4] = {};
        for (int i = 0; i < 4; ++i) add_inbound(r.lsn)->close_tally = &closes[i];
        for (int i = 0; i < 8; ++i) r.settle();
        r.take();
        r.send("AT+CIPCLOSE=2\r\n"); r.settle();
        check_eq("CLS-02", "the notification carries the id that was asked for, not the "
                 "first live one", r.take(), "\r\n2,CLOSED\r\n\r\nOK\r\n");
        check("CLS-02b", "...and only THAT peer's socket was closed",
              closes[1] == 1 && closes[0] == 0 && closes[2] == 0 && closes[3] == 0);
        check("CLS-02c", "...leaving the other three connected",
              r.eng.inbound_connections() == 3);
        r.send("AT+CIPCLOSE=4\r\n"); r.settle();
        check_eq("CLS-03", "the top inbound slot closes the same way", r.take(),
                 "\r\n4,CLOSED\r\n\r\nOK\r\n");
        r.send("AT+CIPCLOSE=3\r\n"); r.settle();
        check_eq("CLS-04", "...and so does the one between them", r.take(),
                 "\r\n3,CLOSED\r\n\r\nOK\r\n");
        r.send("AT+CIPCLOSE=1\r\n"); r.settle();
        check_eq("CLS-05", "...and the first", r.take(), "\r\n1,CLOSED\r\n\r\nOK\r\n");
        check("CLS-05b", "so four wedged peers can all be freed - the exhaustion this "
              "command exists for", r.eng.inbound_connections() == 0 &&
              closes[0] == 1 && closes[1] == 1 && closes[2] == 1 && closes[3] == 1); }

    {   // THE SLOT IS REALLY BACK IN THE POOL, not merely marked not-open: the
        // next peer is given the same id.
        Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.settle(); r.take();
        add_inbound(r.lsn);
        r.settle(); r.take();
        r.send("AT+CIPCLOSE=1\r\n"); r.settle(); r.take();
        add_inbound(r.lsn);
        r.settle();
        check_eq("CLS-06", "a slot freed by AT+CIPCLOSE=<id> is reused, so the next peer "
                 "is id 1 again", r.take(), "\r\n1,CONNECT\r\n"); }

    {   Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.settle(); r.take();
        FakeTransport* peer = add_inbound(r.lsn);
        r.settle(); r.take();
        r.send("AT+CIPCLOSE=2\r\n"); r.settle();
        // The bare spelling's answer for "nothing was open", for the same
        // reason: a guest told OK would believe it had freed a slot.
        check_eq("CLS-07", "AT+CIPCLOSE to a link id with no connection is ERROR", r.take(),
                 "\r\nERROR\r\n");
        peer->queue_from_peer("alive");
        r.settle();
        check_eq("CLS-07b", "...and the connection that DOES exist is untouched", r.take(),
                 "\r\n+IPD,1,5:alive"); }

    {   // ESP-AT reads id 5 as "close every connection". Refused here, and the
        // refusal is a DECISION rather than a consequence of the slot count:
        // a bulk close promises a choice about connections the guest did not
        // name — which order, and whether the outbound slot 0 is included —
        // and that is the promise AT+CIPSERVER=0,<close_all> is refused for
        // (SRV-12).
        Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.settle(); r.take();
        FakeTransport* peer = add_inbound(r.lsn);
        r.settle(); r.take();
        r.send("AT+CIPCLOSE=5\r\n"); r.settle();
        check_eq("CLS-08", "ESP-AT's close-all id 5 is refused, not honoured", r.take(),
                 "\r\nERROR\r\n");
        check("CLS-08b", "...and nothing was closed",
              r.eng.inbound_connections() == 1 && peer->close_calls == 0); }
    {   Rig r;
        r.send("AT+CIPMUX=1\r\n"); r.settle(); r.take();
        r.send("AT+CIPCLOSE=9\r\n"); r.drain();
        check_eq("CLS-09", "an id past the connection ceiling is ERROR", r.take(),
                 "\r\nERROR\r\n"); }
    {   Rig r;
        r.send("AT+CIPMUX=1\r\n"); r.settle(); r.take();
        r.send("AT+CIPCLOSE=x\r\n"); r.drain();
        check_eq("CLS-10", "a non-numeric id is ERROR", r.take(), "\r\nERROR\r\n"); }
    {   // `AT+CIPCLOSE=` IS NOT THE BARE SPELLING. It names no connection, so
        // it closes none — falling back on the outbound one would close a
        // connection the guest did not ask about.
        Rig r;
        r.send("AT+CIPMUX=1\r\n"); r.settle(); r.take();
        r.connect();
        r.send("AT+CIPCLOSE=\r\n"); r.settle();
        check_eq("CLS-11", "AT+CIPCLOSE= with no id is ERROR, not the no-argument form",
                 r.take(), "\r\nERROR\r\n");
        check("CLS-11b", "...and the outbound connection it would have closed is still up",
              r.eng.connected()); }
    {   Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.settle(); r.take();
        add_inbound(r.lsn);
        r.settle(); r.take();
        r.send("AT+CIPCLOSE=1,1\r\n"); r.settle();
        check_eq("CLS-12", "trailing arguments are refused, not ignored", r.take(),
                 "\r\nERROR\r\n");
        check("CLS-12b", "...and the connection is still live",
              r.eng.inbound_connections() == 1); }

    {   // The mirror of SRV-17: the argument list is read from the MODE, never
        // sniffed from the text. Real firmware rejects the parameter in
        // single-connection mode too.
        Rig r;
        r.connect();
        r.send("AT+CIPCLOSE=0\r\n"); r.settle();
        check_eq("CLS-13", "the argument form is ERROR under CIPMUX=0", r.take(),
                 "\r\nERROR\r\n");
        check("CLS-13b", "...and the connection is untouched", r.eng.connected()); }

    {   // THE NO-ARGUMENT FORM IS UNCHANGED, which is the requirement the whole
        // group is built around: nextsync loops that exact spelling and never
        // sends AT+CIPMUX, so it must keep meaning "close the outbound
        // connection" even in a session that has four inbound ones.
        Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.settle(); r.take();
        FakeTransport* peer = add_inbound(r.lsn);
        r.settle(); r.take();
        r.connect();
        r.send("AT+CIPCLOSE\r\n"); r.settle();
        check_eq("CLS-14", "the no-argument AT+CIPCLOSE still closes the OUTBOUND slot, "
                 "even with inbound connections present", r.take(),
                 "\r\n0,CLOSED\r\n\r\nOK\r\n");
        check("CLS-14b", "...and leaves the inbound connections alone",
              r.eng.inbound_connections() == 1 && peer->close_calls == 0 &&
              !r.eng.connected()); }
    {   Rig r;
        r.send("AT+CIPMUX=1\r\n"); r.settle(); r.take();
        r.connect();
        r.send("AT+CIPCLOSE=0\r\n"); r.settle();
        check_eq("CLS-15", "AT+CIPCLOSE=0 closes the outbound connection with the same "
                 "bytes the bare spelling emits", r.take(), "\r\n0,CLOSED\r\n\r\nOK\r\n");
        r.send("AT+CIPSTART=\"TCP\",\"example.test\",2048\r\n"); r.settle();
        check_eq("CLS-15b", "...and slot 0's BORROWED transport survives it - a reconnect "
                 "still works", r.take(), "\r\nOK\r\n"); }

    {   // The race the recovery path actually runs into: the peer drops while
        // the guest is already typing the close. The engine has not polled yet,
        // so the connection is still live to it and the close succeeds — and
        // the deferred peer-close notification must NOT then arrive as a
        // second CLOSED for a connection the guest has been told about once.
        Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.settle(); r.take();
        FakeTransport* peer = add_inbound(r.lsn);
        r.settle(); r.take();
        peer->peer_closes();
        r.send("AT+CIPCLOSE=1\r\n"); r.settle(); r.settle();
        check_eq("CLS-16", "a guest close racing a peer drop emits exactly one CLOSED",
                 r.take(), "\r\n1,CLOSED\r\n\r\nOK\r\n"); }
    {   Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.settle(); r.take();
        FakeTransport* peer = add_inbound(r.lsn);
        r.settle(); r.take();
        peer->peer_closes();
        r.settle();
        check_eq("CLS-17", "and once the peer close HAS been announced...", r.take(),
                 "\r\n1,CLOSED\r\n");
        r.send("AT+CIPCLOSE=1\r\n"); r.settle();
        check_eq("CLS-17b", "...closing the same id again is ERROR - the slot is already "
                 "back in the pool", r.take(), "\r\nERROR\r\n"); }

    {   // Buffered-but-unframed peer data dies with a guest-requested close.
        // Stated rather than hidden: the guest asked for the close, and this is
        // what the bare spelling has always done.
        //
        // THE COMMAND IS SENT WITHOUT ITS TERMINATOR FIRST, and that is the
        // whole row. A command line in flight makes the wire non-quiet, so the
        // settle below reads the peer's bytes into the CONNECTION's buffer and
        // frames nothing — which is the only state in which "discarded on
        // close" means anything. Delivering the close in one go instead would
        // pass against an engine that never buffered the data at all.
        Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.settle(); r.take();
        FakeTransport* peer = add_inbound(r.lsn);
        r.settle(); r.take();
        peer->queue_from_peer("unread");
        r.send("AT+CIPCLOSE=1"); r.settle();
        check_eq("CLS-18", "a command line in flight holds the +IPD back, so the peer's "
                 "bytes really are buffered when the close arrives", r.take(), "");
        r.send("\r\n"); r.settle(); r.settle();
        check_eq("CLS-18b", "...and they are discarded with the connection - no +IPD "
                 "follows the CLOSED", r.take(), "\r\n1,CLOSED\r\n\r\nOK\r\n"); }
    {   Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.settle(); r.take();
        add_inbound(r.lsn);
        r.settle(); r.take();
        r.send("AT+CIPCLOSE=1\r\n"); r.settle(); r.take();
        r.send("AT+CIPSEND=1,4\r\n"); r.settle();
        check_eq("CLS-19", "AT+CIPSEND to a closed id is ERROR - the slot is gone, not "
                 "merely idle", r.take(), "\r\nERROR\r\n"); }

    {   // THE FAILURE THE COMMAND EXISTS FOR, end to end. Four peers wedge
        // rather than close, a fifth is turned away — which on real hardware is
        // a power-cycle-level failure — and one AT+CIPCLOSE=<id> puts the
        // module back in service. This is the row that proves the slot is
        // returned to the POOL and not merely marked not-open.
        Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.settle(); r.take();
        for (int i = 0; i < 4; ++i) add_inbound(r.lsn);
        for (int i = 0; i < 8; ++i) r.settle();
        r.take();
        // Turned away and deleted in the same accept pass (GH #241).
        int turned_away_closes = 0;
        add_inbound(r.lsn)->close_tally = &turned_away_closes;
        for (int i = 0; i < 2; ++i) r.settle();
        check_eq("CLS-20", "with all four slots wedged, a fifth peer is announced to "
                 "nobody", r.take(), "");
        check("CLS-20b", "...and dropped at once", turned_away_closes == 1);
        r.send("AT+CIPCLOSE=2\r\n"); r.settle(); r.take();
        add_inbound(r.lsn);
        for (int i = 0; i < 2; ++i) r.settle();
        check_eq("CLS-21", "...and one AT+CIPCLOSE=<id> puts the module back in service, "
                 "the next peer landing in the freed slot", r.take(),
                 "\r\n2,CONNECT\r\n"); }

    // ── AT+CIPSTO — the server idle timeout (GH #240) ─────────────────────
    //
    // UNUSUALLY FOR THIS SUITE, THE ORACLE IS A MEASUREMENT. There is no VHDL
    // for a thing on the far end of a UART cable, so the authority is a real
    // Ai-Thinker ESP-01 (AT 1.2.0.0 / SDK 1.5.4.1) probed on 2026-08-08 — it
    // answers `+CIPSTO:180` and drops a silent server-accepted client after
    // 182.5 s and 181.8 s on two runs — plus the ESP8266 AT Instruction Set
    // v1.5.4 §5.17 for the range and the "0 means never" rule.
    //
    // THE CLOCK IS FROZEN, NOT WAITED ON. `Rig::freeze_clock()` exists for
    // exactly these rows: the default window is three minutes, so a row that
    // proved the timeout by sleeping would be a row that never runs. What that
    // buys is also what it costs — see the note above STO-11 for what these
    // rows do NOT prove.
    //
    // THE SETTING FORM NEEDS A SERVER (GH #249), which is why almost every row
    // below opens one first via `serve()`. That was measured on the same
    // module: freshly powered on it answered ERROR to 1800/900/240/180/60 —
    // including the firmware's own default, so not a range problem — and OK to
    // the same command once `AT+CIPMUX=1` + `AT+CIPSERVER=1,11000` had brought
    // a server up. The rows that assert an ERROR for a MALFORMED argument
    // (STO-05..09) open a server too, deliberately: on a bare module they
    // would answer ERROR for the wrong reason and prove nothing about parsing.
    // STO-15..19 are the refusal itself.

    /// Bring a server up the way the hardware session did, and discard the
    /// three OKs. Leaves the engine with `cipmux_` set and the listener open,
    /// which is the state `AT+CIPSTO=<time>` requires.
    auto serve = [](Rig& r) {
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.drain(); r.take();
    };

    {   Rig r;
        r.send("AT+CIPSTO?\r\n"); r.drain();
        check_eq("STO-01", "AT+CIPSTO? answers the default a real module reports, with no "
                 "server running", r.take(), "\r\n+CIPSTO:180\r\n\r\nOK\r\n"); }
    {   Rig r; serve(r);
        r.send("AT+CIPSTO=10\r\n"); r.drain();
        check_eq("STO-02", "an in-range AT+CIPSTO=<time> answers OK", r.take(), "\r\nOK\r\n");
        r.send("AT+CIPSTO?\r\n"); r.drain();
        check_eq("STO-02b", "...and the query reads back what was set", r.take(),
                 "\r\n+CIPSTO:10\r\n\r\nOK\r\n"); }
    {   Rig r; serve(r);
        r.send("AT+CIPSTO=0\r\n"); r.drain();
        check_eq("STO-03", "0 - \"it will never timeout\" - is a legal setting, not a "
                 "refusal", r.take(), "\r\nOK\r\n");
        r.send("AT+CIPSTO?\r\n"); r.drain();
        check_eq("STO-03b", "...and reads back as 0", r.take(), "\r\n+CIPSTO:0\r\n\r\nOK\r\n"); }
    {   Rig r; serve(r);
        r.send("AT+CIPSTO=7200\r\n"); r.drain();
        check_eq("STO-04", "the top of the documented 0~7200 range is INCLUSIVE", r.take(),
                 "\r\nOK\r\n");
        check("STO-04b", "...and really took", r.eng.server_timeout() == 7200); }
    {   Rig r; serve(r);
        r.send("AT+CIPSTO=7201\r\n"); r.drain();
        check_eq("STO-05", "one past the range is ERROR even with a server up", r.take(),
                 "\r\nERROR\r\n");
        r.send("AT+CIPSTO?\r\n"); r.drain();
        check_eq("STO-05b", "...and a refused value changes nothing", r.take(),
                 "\r\n+CIPSTO:180\r\n\r\nOK\r\n"); }
    {   Rig r; serve(r);
        r.send("AT+CIPSTO=-1\r\n"); r.drain();
        check_eq("STO-06", "a negative time is ERROR", r.take(), "\r\nERROR\r\n");
        check("STO-06b", "...and did not wrap into a huge unsigned window",
              r.eng.server_timeout() == 180); }
    {   Rig r; serve(r);
        r.send("AT+CIPSTO=\r\n"); r.drain();
        check_eq("STO-07", "AT+CIPSTO= with no time is ERROR, not a reset to 0", r.take(),
                 "\r\nERROR\r\n");
        check("STO-07b", "...and 0 is emphatically not what it meant",
              r.eng.server_timeout() == 180); }
    {   Rig r; serve(r);
        r.send("AT+CIPSTO=abc\r\n"); r.drain();
        check_eq("STO-08", "a non-numeric time is ERROR", r.take(), "\r\nERROR\r\n"); }
    {   Rig r; serve(r);
        r.send("AT+CIPSTO=10,20\r\n"); r.drain();
        check_eq("STO-09", "a trailing argument is refused, not ignored", r.take(),
                 "\r\nERROR\r\n");
        check("STO-09b", "...and nothing was taken from the part that did parse",
              r.eng.server_timeout() == 180); }
    {   // v1.5.4 lists the commands that write to flash and AT+CIPSTO is NOT
        // among them — which is why a module that had been running for weeks
        // still answered 180. A restart forgets it.
        //
        // AT+RST also closes the server (cmd_reset, esp_at.cpp:324-327), so the
        // refusal is re-armed by a restart. That is ASSERTED below rather than
        // asserted-by-reference: SRV-13 proves AT+RST closes the listener and
        // this row proves the value resets, but neither proves the two compose
        // — deleting the close from cmd_reset fails SRV-13 and no STO row, so
        // without STO-10c nothing here would notice.
        Rig r; serve(r);
        r.send("AT+CIPSTO=7200\r\n"); r.drain(); r.take();
        r.send("AT+RST\r\n"); r.drain(); r.take();
        r.send("AT+CIPSTO?\r\n"); r.drain();
        check_eq("STO-10", "the value does not survive AT+RST - the command does not "
                 "persist to flash", r.take(), "\r\n+CIPSTO:180\r\n\r\nOK\r\n");
        r.send("AT+CIPSTO=900\r\n"); r.drain();
        check_eq("STO-10c", "...and the restart re-arms the refusal: the server went with "
                 "the module", r.take(), "\r\nERROR\r\n");
        check("STO-10d", "...so nothing was set", r.eng.server_timeout() == 180); }

    {   // THE ARM THAT MATTERS, and the limit of what it proves. These rows
        // drive the engine's own notion of time, so they prove the ENGINE
        // closes an idle inbound connection at the window it was given and
        // tells the guest in the bytes below. They do NOT prove the window a
        // real ESP-01 uses — that took a hardware probe, is recorded in the
        // issue, and is what fixed the default at 180 (STO-01/STO-12).
        Rig r;
        r.freeze_clock();
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\nAT+CIPSTO=30\r\n"); r.settle(); r.take();
        int            closes = 0;
        FakeTransport* peer   = add_inbound(r.lsn);
        peer->close_tally     = &closes;  // outlives the transport — see close_tally
        r.settle(); r.take();
        r.advance(29);
        r.settle();
        check_eq("STO-11", "a client one second short of the window is left alone", r.take(),
                 "");
        check("STO-11b", "...and is still connected",
              r.eng.inbound_connections() == 1 && closes == 0);
        r.advance(1);
        r.settle();
        // `[<id>,]CLOSED` and nothing else: the module hung up, the guest did
        // not ask it to, so this is a URC and no `OK` follows. That the guest
        // sees this spelling at all is INFERRED for AT 1.2.0.0 — v1.5.4's
        // CIPSTO entry does not say (esp_at.h simplification 9d).
        check_eq("STO-11c", "an idle client is dropped at the window, announced as "
                 "<id>,CLOSED with no OK", r.take(), "\r\n1,CLOSED\r\n");
        check("STO-11d", "...having really closed the socket", closes == 1);
        check("STO-11e", "...and returned the slot to the pool",
              r.eng.inbound_connections() == 0); }
    {   // The DEFAULT is enforced, not merely reported. A module that answered
        // `+CIPSTO:180` and then never timed anything out would pass STO-01.
        Rig r;
        r.freeze_clock();
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.settle(); r.take();
        add_inbound(r.lsn);
        r.settle(); r.take();
        r.advance(179);
        r.settle();
        check_eq("STO-12", "the 180 s default really governs, with no AT+CIPSTO sent at all",
                 r.take(), "");
        r.advance(1);
        r.settle();
        check_eq("STO-12b", "...and fires at 180", r.take(), "\r\n1,CLOSED\r\n"); }
    {   // "If AT+CIPSTO=0, it will never timeout" (v1.5.4 §5.17).
        //
        // THE ACCEPT PASS IS ASSERTED RATHER THAN DISCARDED, deliberately: a
        // zero window read as "expired the instant it was armed" closes the
        // connection in the SAME settle that announces it, so a row that
        // take()s the CONNECT away and only looks afterwards sees silence and
        // passes. Reading both URCs out of one take() is what makes 0 mean
        // never rather than always.
        Rig r;
        r.freeze_clock();
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\nAT+CIPSTO=0\r\n"); r.settle(); r.take();
        int            closes = 0;
        FakeTransport* peer   = add_inbound(r.lsn);
        peer->close_tally     = &closes;
        r.settle();
        check_eq("STO-13", "AT+CIPSTO=0 does not close the client the moment it arrives",
                 r.take(), "\r\n1,CONNECT\r\n");
        r.advance(100000);  // well past the 7200 s ceiling of the setting form
        r.settle(); r.settle();
        check_eq("STO-13b", "...nor 100 000 seconds later - 0 really is never", r.take(), "");
        check("STO-13c", "...and the socket was left alone",
              r.eng.inbound_connections() == 1 && closes == 0); }
    {   // CLIENT SILENCE IS WHAT ARMS IT — the requirement's wording, and the
        // whole reason the refresh lives in `drain_socket`. Nothing here says
        // anything about the OTHER direction: whether server-initiated traffic
        // restarts the timer is what v1.5.4 does not state and what this
        // module deliberately does not model (esp_at.h simplification 9a).
        Rig r;
        r.freeze_clock();
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\nAT+CIPSTO=30\r\n"); r.settle(); r.take();
        FakeTransport* peer = add_inbound(r.lsn);
        r.settle(); r.take();
        r.advance(20);
        peer->queue_from_peer("x");
        r.settle();
        check_eq("STO-14", "the client speaks at 20 s and is heard", r.take(),
                 "\r\n+IPD,1,1:x");
        r.advance(20);
        r.settle();
        check_eq("STO-14b", "...which restarts the window: 40 s after connecting, but 20 s "
                 "after speaking, it is still up", r.take(), "");
        check("STO-14c", "...and really still connected", r.eng.inbound_connections() == 1);
        r.advance(11);
        r.settle();
        check_eq("STO-14d", "...and it is the SILENCE that is measured - 31 s after the last "
                 "byte it goes", r.take(), "\r\n1,CLOSED\r\n"); }
    {   // AT+CIPSTO is the TCP *SERVER* timeout. Slot 0 is the guest's own
        // outbound connection and no server ever accepted into it
        // (simplification 8a), so a silent outbound peer stays connected
        // exactly as it did before this feature existed.
        //
        // The server is opened FIRST so the 10 s window genuinely takes
        // (GH #249). It USED to take without one — the command was accepted on
        // a bare module, so this row was sound before the refusal existed. The
        // refusal is what would have broken it: unchanged, the setting would
        // now be refused and the row would quietly fall back to the 180 s
        // default, which its own 1000 s advance also clears — passing while
        // proving nothing. STO-15pre is the guard against that, and it is a
        // FUTURE risk this change introduced, not a past defect.
        Rig r;
        r.freeze_clock();
        serve(r);
        r.send("AT+CIPSTO=10\r\n"); r.settle(); r.take();
        check("STO-15pre", "fixture: the 10 s window really took", r.eng.server_timeout() == 10);
        r.connect();
        r.settle(); r.take();
        r.advance(1000);
        r.settle(); r.settle();
        check_eq("STO-15", "the OUTBOUND connection is not subject to the server timeout",
                 r.take(), "");
        check("STO-15b", "...and is still live", r.eng.connected() && r.tr.close_calls == 0); }

    // ── The refusal itself (GH #249) ──────────────────────────────────────
    //
    // Measured on an Ai-Thinker ESP-01 (AT 1.2.0.0 / SDK 1.5.4.1) driven from
    // NextZXOS's .UART terminal with no emulator in the path. What was NOT
    // isolated is whether AT+CIPMUX=1 alone suffices — the two commands were
    // issued together — so STO-18 pins this module's CHOICE of predicate
    // rather than a hardware observation, and says so.

    {   Rig r;
        r.send("AT+CIPSTO=1800\r\n"); r.drain();
        check_eq("STO-16", "an in-range AT+CIPSTO=<time> on a bare module is ERROR, as "
                 "hardware answers", r.take(), "\r\nERROR\r\n");
        check("STO-16b", "...and the refused value did not take",
              r.eng.server_timeout() == 180);
        r.send("AT+CIPSTO?\r\n"); r.drain();
        check_eq("STO-16c", "...while the QUERY form still answers, on the same bare module",
                 r.take(), "\r\n+CIPSTO:180\r\n\r\nOK\r\n"); }
    {   // 180 is the firmware's OWN default, and hardware refused it too — the
        // one measurement that rules out a range or parse explanation.
        Rig r;
        r.send("AT+CIPSTO=180\r\n"); r.drain();
        check_eq("STO-17", "even the module's own default value is refused with no server "
                 "- it is the precondition, not the number", r.take(), "\r\nERROR\r\n"); }
    {   // NOT A HARDWARE MEASUREMENT — a deliberate choice, recorded as
        // simplification (9e). The probe issued AT+CIPMUX=1 and AT+CIPSERVER=1
        // together, so what a real module answers HERE is unknown. Gating on
        // the listener is the narrower reading: it refuses everything hardware
        // was seen to refuse and invents nothing. If a later probe isolates
        // CIPMUX, this is the row that changes.
        Rig r;
        r.send("AT+CIPMUX=1\r\n"); r.drain(); r.take();
        check_eq("STO-18", "AT+CIPMUX=1 alone does NOT unlock it - this module gates on the "
                 "listener (choice, not measurement)", [&]{
                     r.send("AT+CIPSTO=1800\r\n"); r.drain(); return r.take(); }(),
                 "\r\nERROR\r\n");
        r.send("AT+CIPSERVER=1,4000\r\n"); r.drain(); r.take();
        r.send("AT+CIPSTO=1800\r\n"); r.drain();
        check_eq("STO-18b", "...and the server coming up is what unlocks it, in the same "
                 "session - the hardware sequence exactly", r.take(), "\r\nOK\r\n");
        check("STO-18c", "...with the value really taken", r.eng.server_timeout() == 1800); }
    {   // Symmetry: stopping the server puts it back to refusing. Follows from
        // reading the precondition as "a server is running"; likewise
        // unobserved on hardware (simplification 9e).
        Rig r; serve(r);
        r.send("AT+CIPSTO=1800\r\n"); r.drain(); r.take();
        r.send("AT+CIPSERVER=0\r\n"); r.drain(); r.take();
        r.send("AT+CIPSTO=900\r\n"); r.drain();
        check_eq("STO-19", "after AT+CIPSERVER=0 the setting form is refused again",
                 r.take(), "\r\nERROR\r\n");
        check("STO-19b", "...leaving the value the running server had set",
              r.eng.server_timeout() == 1800);
        r.send("AT+CIPSTO?\r\n"); r.drain();
        check_eq("STO-19c", "...and the query still answers with no server", r.take(),
                 "\r\n+CIPSTO:1800\r\n\r\nOK\r\n"); }
    {   // An engine built with NO listener at all — the `!listener_` half of
        // the guard, which `listening()` alone cannot reach. Same construction
        // as SRV-09. ERROR is the self-consistent answer: no server can ever
        // run on such an engine, so the precondition can never be met.
        FakeTransport tr;
        AtEngine      eng{tr};
        std::string   guest;
        eng.set_output([&guest](std::uint8_t b) { guest.push_back(static_cast<char>(b)); });
        for (unsigned char c : std::string("AT+CIPMUX=1\r\nAT+CIPSTO=1800\r\n"))
            eng.receive(c);
        for (int i = 0; i < 200000 && eng.wants_tick(); ++i) eng.tick(1, 1);
        check_eq("STO-21", "an engine built with NO listener answers ERROR to AT+CIPSTO=",
                 guest, "\r\nOK\r\n\r\nERROR\r\n");
        check("STO-21b", "...and kept its default", eng.server_timeout() == 180); }
    {   // A CONSEQUENCE OF THE CHOSEN PREDICATE, named here so it is not a
        // surprise (simplification 9e): AT+CIPSERVER=0 leaves established
        // connections alive and `enforce_server_timeout` keeps timing them out
        // — but the guest can no longer adjust the window that governs them.
        // Unobserved on hardware, like the rest of (9e).
        Rig r;
        r.freeze_clock();
        serve(r);
        r.send("AT+CIPSTO=30\r\n"); r.drain(); r.take();
        add_inbound(r.lsn);
        r.settle(); r.take();
        r.send("AT+CIPSERVER=0\r\n"); r.drain(); r.take();
        check("STO-22", "the client outlives the listener that accepted it",
              r.eng.inbound_connections() == 1);
        r.send("AT+CIPSTO=600\r\n"); r.drain();
        check_eq("STO-22b", "...but its window can no longer be changed", r.take(),
                 "\r\nERROR\r\n");
        r.advance(30);
        r.settle();
        check_eq("STO-22c", "...so the window it already had is what still governs it",
                 r.take(), "\r\n1,CLOSED\r\n"); }
    {   // The consumer's exact bug: CIPSTO between CIPMUX and
        // CIPSERVER. Six builds shipped believing 1800 was in force; the
        // module hung up at 182 s on the 180 s default it had kept. This row
        // is the one that would have caught it at the point it was written.
        Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSTO=1800\r\nAT+CIPSERVER=1,4000\r\n"); r.drain();
        check_eq("STO-20", "the consumer's CIPMUX/CIPSTO/CIPSERVER order: the middle command "
                 "is refused and the other two succeed", r.take(),
                 "\r\nOK\r\n\r\nERROR\r\n\r\nOK\r\n");
        check("STO-20b", "...so the module is left on its 180 s default, which is what "
                 "hardware did for six builds", r.eng.server_timeout() == 180); }

    // ══ Group J — GH #154: the Wi-Fi configuration category ═════════════
    //
    // WHY THESE ROWS EXIST. The ZX Spectrum Next's own shipped WiFi
    // documentation (`tbblue/docs/extra-hw/wifi/WIFIand UARTReadME1st.txt`)
    // walks a user through a terminal session, and before GH #154 jnext
    // answered ERROR to five of its first six lines. The oracle for this group
    // is therefore that document plus the ESP8266 AT instruction set — NOT the
    // implementation, which is what `feedback_test_from_vhdl` requires.

    // ── AT+CWMODE ──────────────────────────────────────────────────────
    {   Rig r; r.send("AT+CWMODE?\r\n"); r.drain();
        check_eq("CWM-01", "the module powers on in station mode, which is what the Next's "
                 "own WiFi walk-through opens by checking", r.take(),
                 "\r\n+CWMODE:1\r\n\r\nOK\r\n"); }
    {   Rig r; r.send("AT+CWMODE=1\r\n"); r.drain();
        check_eq("CWM-02", "AT+CWMODE=1 answers OK (readme:238)", r.take(), "\r\nOK\r\n"); }
    {   Rig r; r.send("AT+CWMODE=3\r\nAT+CWMODE?\r\n"); r.drain();
        check_eq("CWM-03", "station+AP is accepted and reported back - the mode the Next's "
                 "own OTA instructions use (readme:553)", r.take(),
                 "\r\nOK\r\n\r\n+CWMODE:3\r\n\r\nOK\r\n"); }
    {   Rig r; r.send("AT+CWMODE=3\r\n"); r.drain(); r.take();
        r.send("AT+CIFSR\r\n"); r.drain();
        check("CWM-04", "mode 3 still has a station, so the address is still reported",
              r.take().find("STAIP,\"192.168.1.50\"") != std::string::npos); }
    {   Rig r; r.send("AT+CWMODE=2\r\n"); r.drain();
        check_eq("CWM-05", "SoftAP-only is ACCEPTED, not refused", r.take(), "\r\nOK\r\n"); }
    {   Rig r; r.send("AT+CWMODE=2\r\n"); r.drain(); r.take();
        r.send("AT+CIFSR\r\n"); r.drain();
        check("CWM-06", "...and it really removes the station: no address to report",
              r.take().find("STAIP,\"0.0.0.0\"") != std::string::npos); }
    {   Rig r; r.send("AT+CWMODE=2\r\n"); r.drain(); r.take();
        r.send("AT+CIPSTART=\"TCP\",\"example.test\",2048\r\n"); r.settle();
        check_eq("CWM-07", "...so an outbound connect has nothing to connect from",
                 r.take(), "\r\nERROR\r\n"); }
    {   Rig r; r.send("AT+CWMODE=2\r\n"); r.drain(); r.take();
        r.send("AT+CWJAP?\r\n"); r.drain();
        check_eq("CWM-08", "...and the module reports no AP rather than a stale join",
                 r.take(), "\r\nNo AP\r\n\r\nOK\r\n"); }
    {   Rig r; r.send("AT+CWMODE=2\r\nAT+CWMODE=1\r\n"); r.drain(); r.take();
        r.send("AT+CIFSR\r\n"); r.drain();
        check("CWM-09", "going back to station mode restores the address",
              r.take().find("STAIP,\"192.168.1.50\"") != std::string::npos); }
    {   Rig r; r.send("AT+CWMODE=0\r\n"); r.drain();
        check_eq("CWM-10", "mode 0 does not exist - ERROR", r.take(), "\r\nERROR\r\n"); }
    {   Rig r; r.send("AT+CWMODE=4\r\n"); r.drain();
        check_eq("CWM-11", "nor does mode 4", r.take(), "\r\nERROR\r\n"); }
    {   Rig r; r.send("AT+CWMODE=x\r\n"); r.drain();
        check_eq("CWM-12", "a non-numeric mode is refused, never coerced", r.take(),
                 "\r\nERROR\r\n"); }
    {   // The TEST form is refused BY DECISION, not only by accident: ESP-AT
        // v2.3.0.0 documents the `=?` form of no command at all, so its reply
        // would have to be invented.
        Rig r; r.send("AT+CWMODE=?\r\n"); r.drain();
        check_eq("CWM-13", "the =? test form is refused - no version documents its reply",
                 r.take(), "\r\nERROR\r\n"); }
    {   Rig r; r.send("AT+CWMODE=2\r\nAT+RST\r\n"); r.drain(); r.take();
        r.send("AT+CWMODE?\r\n"); r.drain();
        check_eq("CWM-14", "AT+RST restores station mode - a STATED deviation from 1.x, where "
                 "the bare command persists, taken so AT+RST's WIFI GOT IP is never a lie",
                 r.take(), "\r\n+CWMODE:1\r\n\r\nOK\r\n"); }

    // ── AT+CWJAP (set form) ────────────────────────────────────────────
    {   Rig r; r.send("AT+CWJAP=\"wifinetwork\",\"password\"\r\n"); r.drain();
        check_eq("CWJ-01", "joining answers the two WIFI URCs and then OK - the readme's "
                 "\"CONNECTED and GOT IP\"", r.take(),
                 "\r\nWIFI CONNECTED\r\n\r\nWIFI GOT IP\r\n\r\nOK\r\n"); }
    {   Rig r; r.send("AT+CWJAP=\"wifinetwork\",\"password\"\r\n"); r.drain(); r.take();
        r.send("AT+CWJAP?\r\n"); r.drain();
        check_eq("CWJ-02", "the SSID the guest asked for is what the query reports back",
                 r.take(),
                 "\r\n+CWJAP:\"wifinetwork\",\"02:00:00:00:00:01\",1,-55\r\n\r\nOK\r\n"); }
    {   // THE JOIN POLICY. The Next's own documentation tells the user to type
        // their REAL network name, so the one SSID guaranteed not to be typed
        // is the module's own synthetic one. A join must therefore succeed for
        // any name at all.
        Rig r; r.send("AT+CWJAP=\"some other network\",\"hunter2\"\r\n"); r.drain();
        check_eq("CWJ-03", "any SSID is accepted - jnext's network is synthetic, so no name "
                 "is more reachable than another", r.take(),
                 "\r\nWIFI CONNECTED\r\n\r\nWIFI GOT IP\r\n\r\nOK\r\n"); }
    {   Rig r; r.send("AT+CWJAP=wifinetwork,password\r\n"); r.drain();
        check_eq("CWJ-04", "an unquoted SSID is refused", r.take(), "\r\nERROR\r\n"); }
    {   Rig r; r.send("AT+CWJAP=\"\",\"password\"\r\n"); r.drain();
        check_eq("CWJ-05", "an empty SSID is refused", r.take(), "\r\nERROR\r\n"); }
    {   // Leniency here would be leniency in the one direction that costs a
        // developer real time: real firmware needs BOTH arguments, so a join
        // jnext accepted and hardware refused would look like a jnext success
        // and a hardware bug.
        Rig r; r.send("AT+CWJAP=\"wifinetwork\"\r\n"); r.drain();
        check_eq("CWJ-08", "a join with no password is refused, as it is on hardware",
                 r.take(), "\r\nERROR\r\n"); }
    {   Rig r; r.send("AT+CWJAP=\"wifinetwork\",unquoted\r\n"); r.drain();
        check_eq("CWJ-09", "...and so is an unquoted password", r.take(), "\r\nERROR\r\n"); }
    {   Rig r; r.send("AT+CWJAP=\"wifinetwork\",\"pw\",\"02:00:00:00:00:01\"\r\n"); r.drain();
        check_eq("CWJ-10", "a third argument is the optional BSSID and is accepted",
                 r.take(), "\r\nWIFI CONNECTED\r\n\r\nWIFI GOT IP\r\n\r\nOK\r\n"); }
    {   Rig r; r.send("AT+CWJAP=?\r\n"); r.drain();
        check_eq("CWJ-06", "the =? test form is refused here too", r.take(), "\r\nERROR\r\n"); }
    {   Rig r; r.send("AT+CWJAP=\"other\",\"pw\"\r\nAT+RST\r\n"); r.drain(); r.take();
        r.send("AT+CWJAP?\r\n"); r.drain();
        check_eq("CWJ-07", "AT+RST forgets the guest's SSID - this module has no flash",
                 r.take(),
                 "\r\n+CWJAP:\"JNextWifiHost\",\"02:00:00:00:00:01\",1,-55\r\n\r\nOK\r\n"); }

    // ── AT+CWLAP ───────────────────────────────────────────────────────
    {   Rig r; r.send("AT+CWLAP\r\n"); r.drain();
        check_eq("CWL-01", "the scan lists exactly one AP: the module's own synthetic one, "
                 "never a scan of the host's radio (design doc §8.3)", r.take(),
                 "\r\n+CWLAP:(3,\"JNextWifiHost\",-55,\"02:00:00:00:00:01\",1)\r\n\r\nOK\r\n"); }
    {   // A guest that scans and then asks what it is joined to must not be
        // told two different stories about one access point.
        Rig r; r.send("AT+CWLAP\r\n"); r.drain();
        const std::string lap = r.take();
        r.send("AT+CWJAP?\r\n"); r.drain();
        const std::string jap = r.take();
        check("CWL-02", "the scan's BSSID agrees with the join report",
              lap.find("02:00:00:00:00:01") != std::string::npos &&
              jap.find("02:00:00:00:00:01") != std::string::npos);
        check("CWL-03", "...and so do its channel and RSSI",
              lap.find("-55") != std::string::npos && jap.find(",1,-55") != std::string::npos); }
    {   Rig r; r.send("AT+CWLAPX\r\n"); r.drain();
        check_eq("CWL-04", "AT+CWLAP is an exact entry - trailing text is not swallowed",
                 r.take(), "\r\nERROR\r\n"); }

    // ── AT+CWQAP ───────────────────────────────────────────────────────
    {   Rig r; r.send("AT+CWQAP\r\n"); r.drain();
        check_eq("CWQ-01", "leaving the AP emits WIFI DISCONNECT - the ONE exception to the "
                 "never-emit list, because the guest asked for it", r.take(),
                 "\r\nWIFI DISCONNECT\r\n\r\nOK\r\n"); }
    {   Rig r; r.send("AT+CWQAP\r\n"); r.drain(); r.take();
        r.send("AT+CIFSR\r\n"); r.drain();
        check("CWQ-02", "...the station address goes away, as it does for a real outage",
              r.take().find("STAIP,\"0.0.0.0\"") != std::string::npos); }
    {   Rig r; r.send("AT+CWQAP\r\n"); r.drain(); r.take();
        r.send("AT+CWJAP?\r\n"); r.drain();
        check_eq("CWQ-03", "...and the join query says No AP", r.take(),
                 "\r\nNo AP\r\n\r\nOK\r\n"); }
    {   Rig r; r.send("AT+CWQAP\r\n"); r.drain(); r.take();
        r.send("AT+CIPSTART=\"TCP\",\"example.test\",2048\r\n"); r.settle();
        check_eq("CWQ-04", "...and there is nothing to connect from", r.take(),
                 "\r\nERROR\r\n"); }
    {   Rig r; r.send("AT+CWQAP\r\nAT+CWJAP=\"back\",\"pw\"\r\n"); r.drain(); r.take();
        r.send("AT+CIFSR\r\n"); r.drain();
        check("CWQ-05", "rejoining restores the address",
              r.take().find("STAIP,\"192.168.1.50\"") != std::string::npos); }
    {   Rig r; r.send("AT+CWQAP\r\nAT+RST\r\n"); r.drain(); r.take();
        r.send("AT+CIFSR\r\n"); r.drain();
        check("CWQ-06", "AT+RST rejoins too, which is what makes its WIFI GOT IP honest",
              r.take().find("STAIP,\"192.168.1.50\"") != std::string::npos); }
    {   // THE GH #246 BOUNDARY, ASSERTED AT THIS NEW SEAM. A HOST-scheduled
        // outage changes the address REPORT and nothing else — §16.3 and the
        // user guide both promise it, and ASSOC-13 pins the traffic half. A
        // first draft of the CIPSTART guard used the wrong predicate and broke
        // exactly this; these two rows are why it cannot come back.
        Rig r; r.eng.set_associated(false);
        r.send("AT+CWJAP?\r\n"); r.drain();
        check("CWQ-07", "a HOST outage does NOT make the join query say No AP - only the "
              "guest's own AT+CWQAP does",
              r.take().find("+CWJAP:\"JNextWifiHost\"") != std::string::npos); }
    {   Rig r; r.eng.set_associated(false);
        r.send("AT+CIPSTART=\"TCP\",\"example.test\",2048\r\n"); r.settle();
        check_eq("CWQ-08", "a HOST outage does NOT refuse a new connection either "
                 "(design doc §16.3: \"new ones still open\")", r.take(), "\r\nOK\r\n"); }

    // ── Query forms of commands that shipped set-only ──────────────────
    {   Rig r; r.send("AT+CIPMUX?\r\n"); r.drain();
        check_eq("QRY-01", "AT+CIPMUX? reports the power-on single-connection default",
                 r.take(), "\r\n+CIPMUX:0\r\n\r\nOK\r\n"); }
    {   Rig r; r.send("AT+CIPMUX=1\r\nAT+CIPMUX?\r\n"); r.drain();
        check_eq("QRY-02", "...and follows a real change", r.take(),
                 "\r\nOK\r\n\r\n+CIPMUX:1\r\n\r\nOK\r\n"); }
    {   Rig r; r.send("AT+UART_CUR?\r\n"); r.drain();
        check_eq("QRY-03", "AT+UART_CUR? reports the power-on frame before the guest sets one",
                 r.take(), "\r\n+UART_CUR:115200,8,1,0,0\r\n\r\nOK\r\n"); }
    {   Rig r; r.send("AT+UART_CUR=1152000,8,1,0,0\r\nAT+UART_CUR?\r\n"); r.drain();
        check_eq("QRY-04", "...and reports nextsync's baud once it has been set", r.take(),
                 "\r\nOK\r\n\r\n+UART_CUR:1152000,8,1,0,0\r\n\r\nOK\r\n"); }
    {   Rig r; r.send("AT+UART_DEF?\r\n"); r.drain();
        check_eq("QRY-05", "AT+UART_DEF? answers under its OWN prefix", r.take(),
                 "\r\n+UART_DEF:115200,8,1,0,0\r\n\r\nOK\r\n"); }
    {   Rig r; r.send("AT+UART?\r\n"); r.drain();
        check_eq("QRY-06", "and the plain AT+UART? under its own", r.take(),
                 "\r\n+UART:115200,8,1,0,0\r\n\r\nOK\r\n"); }
    {   Rig r; r.send("AT+CIPSERVER?\r\n"); r.drain();
        check_eq("QRY-07", "AT+CIPSERVER? reports no server without inventing a port",
                 r.take(), "\r\n+CIPSERVER:0\r\n\r\nOK\r\n"); }
    {   Rig r; r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.drain(); r.take();
        r.send("AT+CIPSERVER?\r\n"); r.drain();
        check_eq("QRY-08", "...and reports the guest's own chosen port once one is up",
                 r.take(), "\r\n+CIPSERVER:1,4000\r\n\r\nOK\r\n"); }

    // ── AT+CIPMODE — refuse a CHANGE, not the command ──────────────────
    {   Rig r; r.send("AT+CIPMODE=0\r\n"); r.drain();
        check_eq("CPM-01", "AT+CIPMODE=0 asks for the mode jnext is permanently in, so it "
                 "succeeds - refusing the status quo failed a defensive client for nothing",
                 r.take(), "\r\nOK\r\n"); }
    {   Rig r; r.send("AT+CIPMODE=1\r\n"); r.drain();
        check_eq("CPM-02", "passthrough is accepted (GH #650: nbnget, wget and TerminexII "
                 "send it, and nbnget fails with 'ESP AT protocol error' when refused)",
                 r.take(), "\r\nOK\r\n"); }
    {   Rig r; r.send("AT+CIPMODE?\r\n"); r.drain();
        check_eq("CPM-03", "the query reports mode 0", r.take(),
                 "\r\n+CIPMODE:0\r\n\r\nOK\r\n"); }
    {   Rig r; r.send("AT+CIPMODE=2\r\n"); r.drain();
        check_eq("CPM-04", "mode 2 does not exist", r.take(), "\r\nERROR\r\n"); }
    {   Rig r; r.send("AT+CIPMODE=?\r\n"); r.drain();
        check_eq("CPM-05", "and the =? test form is refused", r.take(), "\r\nERROR\r\n"); }

    // ── Passthrough (transparent) mode, GH #650 ─────────────────────────
    // Oracle: Espressif "ESP8266 AT Instruction Set" (AT+CIPMODE, AT+CIPSEND)
    // and ESP-AT v2.3.0.0 for ESP8266; the 20 ms gap and the `+++` escape are
    // the firmware's, in EMULATED time. GAP = 20 ms at 28 MHz = 560 000 ticks.
    {
        static constexpr std::uint64_t GAP = 560000;
        // Let `ticks` of emulated time pass with the guest silent.
        auto quiet = [](Rig& r, std::uint64_t ticks) {
            while (ticks != 0) {
                const std::uint32_t e = ticks > 100000 ? 100000u : static_cast<std::uint32_t>(ticks);
                r.eng.tick(e, BYTE_TICKS);
                ticks -= e;
            }
        };
        // A live link, CIPMODE=1, and the bare CIPSEND's prompt discarded.
        auto enter = [](Rig& r, bool udp = false) {
            if (udp) r.connect_udp(); else r.connect();
            r.send("AT+CIPMODE=1\r\n");
            r.send("AT+CIPSEND\r\n");
            r.settle();
            r.take();
        };

        {   Rig r; r.send("AT+CIPMODE=1\r\n"); r.drain();
            std::string ok = r.take();
            r.send("AT+CIPMODE?\r\n"); r.drain();
            check_eq("TPM-01", "AT+CIPMODE=1 is accepted and the query reports 1",
                     ok + r.take(), "\r\nOK\r\n\r\n+CIPMODE:1\r\n\r\nOK\r\n"); }
        {   Rig r; r.send("AT+CIPMUX=1\r\n"); r.drain(); r.take();
            r.send("AT+CIPMODE=1\r\n"); r.drain();
            std::string e = r.take();
            r.send("AT+CIPMODE?\r\n"); r.drain();
            check_eq("TPM-02", "AT+CIPMODE=1 while CIPMUX=1 is ERROR and the mode stays 0",
                     e + r.take(), "\r\nERROR\r\n\r\n+CIPMODE:0\r\n\r\nOK\r\n"); }
        {   Rig r; r.send("AT+CIPMODE=1\r\n"); r.drain(); r.take();
            r.send("AT+CIPMUX=1\r\n"); r.drain();
            std::string e = r.take();
            r.send("AT+CIPMUX=0\r\n"); r.drain();
            check_eq("TPM-03", "AT+CIPMUX=1 while CIPMODE=1 is ERROR; a no-op CIPMUX=0 is OK",
                     e + r.take(), "\r\nERROR\r\n\r\nOK\r\n"); }
        {   Rig r; r.connect(); r.send("AT+CIPSEND\r\n"); r.drain();
            check_eq("TPM-04", "bare AT+CIPSEND with CIPMODE=0 is ERROR, no prompt", r.take(),
                     "\r\nERROR\r\n"); }
        {   Rig r; r.send("AT+CIPMODE=1\r\n"); r.drain(); r.take();
            r.send("AT+CIPSEND\r\n"); r.drain();
            check_eq("TPM-05", "bare AT+CIPSEND with no open link is ERROR", r.take(),
                     "\r\nERROR\r\n"); }
        {   Rig r; r.connect(); r.send("AT+CIPMODE=1\r\n"); r.drain(); r.take();
            r.send("AT+CIPSEND\r\n"); r.drain();
            check_eq("TPM-06", "the passthrough prompt is OK then '>' with NO trailing space "
                     "(nbnget reads the next byte as its version byte)", r.take(),
                     "\r\nOK\r\n\r\n>"); }
        {   Rig r; r.connect(); r.send("AT+CIPMODE=1\r\n"); r.drain(); r.take();
            r.send("AT+CIPSEND=5\r\n"); r.drain();
            std::string a = r.take();
            r.send("AT+CIPSENDEX=5\r\n"); r.drain();
            check_eq("TPM-07", "a length-counted send under CIPMODE=1 is ERROR, both spellings",
                     a + r.take(), "\r\nERROR\r\n\r\nERROR\r\n"); }
        {   Rig r; enter(r);
            r.send("GET x\n"); quiet(r, GAP); r.eng.poll();
            check("TPM-08", "the packet reaches the peer once the gap passes, without the "
                  "LF of the AT+CIPSEND line and with nothing queued to the guest",
                  r.tr.sent == "GET x\n" && r.take().empty()); }
        {   Rig r; enter(r);
            r.send("hello"); quiet(r, GAP - 1); r.eng.poll();
            const bool early = r.tr.sent.empty();
            quiet(r, 1); r.eng.poll();
            check("TPM-09", "nothing is sent before the 20 ms gap and all of it at the gap",
                  early && r.tr.sent == "hello"); }
        {   Rig r; enter(r);
            r.send(std::string(2048, 'a')); r.eng.poll();
            const bool cap = r.tr.sent.size() == 2048;
            r.send("b"); r.eng.poll();
            const bool held = r.tr.sent.size() == 2048;
            quiet(r, GAP); r.eng.poll();
            check("TPM-10", "2048 bytes close a packet at once; the 2049th waits for the gap",
                  cap && held && r.tr.sent.size() == 2049); }
        {   Rig r; enter(r);
            r.send("+++"); quiet(r, GAP); r.eng.poll();
            const bool silent = r.tr.sent.empty() && r.take().empty() && !r.eng.in_passthrough();
            r.send("AT\r\n"); r.drain();
            check("TPM-11", "+++ alone is not sent, prints nothing and leaves passthrough",
                  silent && r.take() == "\r\nOK\r\n"); }
        {   Rig r; enter(r);
            r.send("x+++"); quiet(r, GAP); r.eng.poll();
            check("TPM-12", "x+++ in one packet is data, passthrough continues",
                  r.tr.sent == "x+++" && r.eng.in_passthrough()); }
        {   Rig r; enter(r);
            r.send("+++"); quiet(r, GAP / 2); r.send("y"); quiet(r, GAP); r.eng.poll();
            check("TPM-13", "+++ followed by a byte inside the gap is data",
                  r.tr.sent == "+++y" && r.eng.in_passthrough()); }
        {   Rig r; enter(r);
            r.send("++++"); quiet(r, GAP); r.eng.poll();
            check("TPM-14", "++++ is data", r.tr.sent == "++++" && r.eng.in_passthrough()); }
        {   Rig r; enter(r);
            r.send("+++"); quiet(r, GAP);
            r.send("AT+CIPMODE?\r\n"); r.drain();
            std::string q = r.take();
            r.send("AT+CIPMODE=0\r\n"); r.drain();
            std::string m = r.take();
            r.send("AT+CIPCLOSE\r\n"); r.settle();
            check_eq("TPM-15", "after +++ the link is open and CIPMODE is 1; nbnget's exit "
                     "(CIPMODE=0, CIPCLOSE) works", q + m + r.take(),
                     "\r\n+CIPMODE:1\r\n\r\nOK\r\n\r\nOK\r\n\r\nCLOSED\r\n\r\nOK\r\n"); }
        {   Rig r; enter(r);
            r.tr.queue_from_peer("HELLO"); r.settle();
            check_eq("TPM-16", "peer data reaches the guest raw, no +IPD", r.take(), "HELLO"); }
        {   Rig r; enter(r);
            std::string big;
            for (int i = 0; i < 5000; ++i) big.push_back(static_cast<char>('A' + i % 23));
            r.tr.queue_from_peer(big);
            std::string got;
            for (int i = 0; i < 20 && got.size() < big.size(); ++i) { r.settle(); got += r.take(); }
            check("TPM-17", "5000 raw bytes arrive whole and in order", got == big); }
        {   Rig r; enter(r);
            r.send("+++"); quiet(r, GAP);
            r.tr.queue_from_peer("ABC"); r.settle();
            check_eq("TPM-18", "after +++ the peer's data is framed with +IPD again",
                     r.take(), "\r\n+IPD,3:ABC"); }
        {   Rig r; r.send("ATE1\r\n"); r.drain();
            r.connect(); r.send("AT+CIPMODE=1\r\n"); r.send("AT+CIPSEND\r\n"); r.settle(); r.take();
            r.send("xyz"); quiet(r, GAP); r.eng.poll(); r.drain();
            check("TPM-19", "passthrough data is not echoed even with ATE1",
                  r.take().empty() && r.tr.sent == "xyz"); }
        {   Rig r; enter(r);
            r.tr.peer_closes(); r.settle();
            const bool quiet_in = r.take().empty();
            const bool gate_down = !r.eng.wants_tick();
            r.send("zz"); quiet(r, GAP); r.eng.poll();
            const bool dropped = r.tr.sent.empty();
            r.send("+++"); quiet(r, GAP); r.settle();
            const std::string closed = r.take();
            r.send("AT+CIPCLOSE\r\n"); r.drain();
            check("TPM-20", "peer close in passthrough: nothing printed, guest bytes dropped, "
                  "the tick gate drops, CLOSED after +++ (no redial: known divergence), "
                  "CIPCLOSE is ERROR",
                  quiet_in && gate_down && dropped && closed == "\r\nCLOSED\r\n" &&
                  r.take() == "\r\nERROR\r\n"); }
        {   Rig r; enter(r, true);
            r.send("ab"); quiet(r, GAP); r.send("cd"); quiet(r, GAP); r.eng.poll();
            check("TPM-21", "UDP: one packet is one datagram, never concatenated",
                  r.tr.sent_datagrams.size() == 2 && r.tr.sent_datagrams[0] == "ab" &&
                  r.tr.sent_datagrams[1] == "cd"); }
        {   Rig r; enter(r, true);
            r.tr.queue_datagram_from_peer("PONG"); r.settle();
            check_eq("TPM-22", "a UDP datagram reaches the guest raw", r.take(), "PONG"); }
        {   Rig r; enter(r);
            r.send("+++"); quiet(r, GAP);
            r.send("AT+RST\r\n"); r.settle(); r.take();
            r.send("AT+CIPMODE?\r\n"); r.drain();
            check_eq("TPM-23", "AT+RST puts CIPMODE back to 0", r.take(),
                     "\r\n+CIPMODE:0\r\n\r\nOK\r\n"); }
        {   Rig r; enter(r, true);
            std::uint64_t t = 1000;
            r.eng.set_emulated_clock([&t] { return t; }, 28000000);
            r.send("ab"); t += 840000; r.send("cd"); t += 840000; r.eng.tick(1, 1); r.eng.poll();
            check("TPM-24", "host clock: bytes 30 ms apart make two packets with no tick between",
                  r.tr.sent_datagrams.size() == 2 && r.tr.sent_datagrams[0] == "ab" &&
                  r.tr.sent_datagrams[1] == "cd"); }
        {   Rig r; enter(r, true);
            std::uint64_t t = 10000000;
            r.eng.set_emulated_clock([&t] { return t; }, 28000000);
            r.send("xy"); t = 5000000; r.eng.tick(1, 1); r.eng.poll();
            check("TPM-25", "a clock that goes backwards closes the open packet",
                  r.tr.sent_datagrams.size() == 1 && r.tr.sent_datagrams[0] == "xy"); }
        {   // The worker: bytes are stamped on the caller's thread, not when the
            // worker gets to them.
            FakeTransport tr;
            ThreadedEsp   esp{tr};
            std::uint64_t t = 1000;
            esp.set_emulated_clock([&t] { return t; }, 28000000);
            std::string guest;
            esp.set_output([&guest](std::uint8_t b) { guest.push_back(static_cast<char>(b)); });
            esp.start();
            auto pump = [&](const std::string& s) {
                for (unsigned char c : s) esp.receive(c);
                for (int i = 0; i < 200; ++i) {
                    esp.wait_idle(50);
                    for (int j = 0; j < 4096 && esp.wants_tick(); ++j) esp.tick(BYTE_TICKS, BYTE_TICKS);
                    if (!esp.wants_tick()) break;
                }
            };
            pump("AT+CIPSTART=\"TCP\",\"example.test\",2048\r\n");
            pump("AT+CIPMODE=1\r\n");
            pump("AT+CIPSEND\r\n");
            guest.clear();
            for (unsigned char c : std::string("GET\n")) esp.receive(c);
            t += 2240000;                                  // 80 ms
            for (unsigned char c : std::string("+++")) esp.receive(c);
            t += 33600000;                                 // 1.2 s
            pump("AT\r\n");
            esp.wait_idle(200);
            const std::string reply = guest;
            esp.stop();
            check("TPM-26", "ThreadedEsp: +++ after a packet, 1.2 s before the next command, "
                  "leaves passthrough (OK) and is never sent; the packet before it is",
                  reply == "\r\nOK\r\n" && tr.sent == "GET\n"); }
        {   FakeTransport tr;
            ThreadedEsp   esp{tr};
            std::uint64_t t = 1000;
            esp.set_emulated_clock([&t] { return t; }, 28000000);
            std::string guest;
            esp.set_output([&guest](std::uint8_t b) { guest.push_back(static_cast<char>(b)); });
            esp.start();
            auto pump = [&](const std::string& s) {
                for (unsigned char c : s) esp.receive(c);
                for (int i = 0; i < 200; ++i) {
                    esp.wait_idle(50);
                    for (int j = 0; j < 4096 && esp.wants_tick(); ++j) esp.tick(BYTE_TICKS, BYTE_TICKS);
                    if (!esp.wants_tick()) break;
                }
            };
            pump("AT+CIPSTART=\"UDP\",\"time.test\",123\r\n");
            pump("AT+CIPMODE=1\r\n");
            pump("AT+CIPSEND\r\n");
            for (unsigned char c : std::string("ab")) esp.receive(c);
            t += 840000;                                   // 30 ms
            for (unsigned char c : std::string("cd")) esp.receive(c);
            t += 840000;
            // Tick unconditionally: the worker's end-of-pass mirror can lower the
            // gate for a moment after `receive()` raised it (the next pass raises it
            // again), so waiting on `wants_tick()` here would race the worker.
            for (int i = 0; i < 300; ++i) {
                esp.tick(1, 1);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            esp.wait_idle(500);
            esp.wait_idle(500);
            esp.stop();
            check("TPM-26b", "ThreadedEsp: bytes 30 ms apart (emulated) are two UDP datagrams",
                  tr.sent_datagrams.size() == 2 && tr.sent_datagrams[0] == "ab" &&
                  tr.sent_datagrams[1] == "cd"); }
        {   Rig r; enter(r);
            const bool idle = !r.eng.wants_tick();
            r.send("x");
            const bool open = r.eng.wants_tick();
            quiet(r, GAP);
            check("TPM-27", "the tick gate is up only while a packet is open",
                  idle && open && !r.eng.wants_tick()); }
        {   Rig r; r.connect(); r.send("AT+CIPSEND=5\r\n"); r.drain();
            check_eq("TPM-28", "a session that never sets CIPMODE=1 keeps the counted prompt",
                     r.take(), "\r\nOK\r\n> "); }
        {   Rig r; enter(r);
            r.send("AT+CIPMODE=0\r\n");           // data, not a command: still in passthrough
            quiet(r, GAP); r.eng.poll();
            r.send("+++"); quiet(r, GAP);
            r.send("AT+CIPMODE=0\r\n"); r.drain();
            std::string z = r.take();
            r.send("AT+CIPMODE?\r\n"); r.drain();
            std::string q = r.take();
            r.send("AT+CIPSEND\r\n"); r.drain();
            std::string b = r.take();
            r.send("AT+CIPSEND=5\r\n"); r.drain();
            check_eq("TPM-29", "after +++ and AT+CIPMODE=0: OK, the query says 0, a bare "
                     "AT+CIPSEND is ERROR and the counted send is back", z + q + b + r.take(),
                     "\r\nOK\r\n\r\n+CIPMODE:0\r\n\r\nOK\r\n\r\nERROR\r\n\r\nOK\r\n> "); }
        {   FakeTransport tr;                    // started, NO clock installed
            ThreadedEsp   esp{tr};
            std::string guest;
            esp.set_output([&guest](std::uint8_t b) { guest.push_back(static_cast<char>(b)); });
            esp.start();
            auto pump = [&](const std::string& s) {
                for (unsigned char c : s) esp.receive(c);
                for (int i = 0; i < 200; ++i) {
                    esp.wait_idle(50);
                    for (int j = 0; j < 4096 && esp.wants_tick(); ++j) esp.tick(BYTE_TICKS, BYTE_TICKS);
                    if (!esp.wants_tick()) break;
                }
            };
            // Emulated time with the guest silent: tick() alone must advance it.
            auto gap = [&] {
                for (int i = 0; i < 8; ++i) {
                    esp.tick(100000, 100000);
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                esp.wait_idle(200);
            };
            pump("AT+CIPSTART=\"TCP\",\"example.test\",2048\r\n");
            pump("AT+CIPMODE=1\r\n");
            pump("AT+CIPSEND\r\n");
            guest.clear();
            esp.receive('x');   gap();
            for (unsigned char c : std::string("+++")) esp.receive(c);
            gap();
            pump("AT\r\n");
            esp.wait_idle(200);
            const std::string reply = guest;
            esp.stop();
            check("TPM-30", "ThreadedEsp with no clock installed: tick() advances its own time, "
                  "so +++ still escapes and is never sent",
                  reply == "\r\nOK\r\n" && tr.sent == "x"); }
        {   FakeTransport tr;                    // NOT started, host clock installed
            ThreadedEsp   esp{tr};
            std::uint64_t t = 1000;
            esp.set_emulated_clock([&t] { return t; }, 28000000);
            esp.set_output([](std::uint8_t) {});
            auto pump = [&](const std::string& s) {
                for (unsigned char c : s) esp.receive(c);
                for (int i = 0; i < 200; ++i) {
                    esp.poll();
                    if (!esp.wants_tick()) break;
                    for (int j = 0; j < 4096 && esp.wants_tick(); ++j) esp.tick(BYTE_TICKS, BYTE_TICKS);
                }
                esp.poll();
            };
            pump("AT+CIPSTART=\"UDP\",\"time.test\",123\r\n");
            pump("AT+CIPMODE=1\r\n");
            pump("AT+CIPSEND\r\n");
            for (unsigned char c : std::string("ab")) esp.receive(c);
            t += 840000;                                   // 30 ms, no tick between
            for (unsigned char c : std::string("cd")) esp.receive(c);
            t += 840000;
            esp.tick(1, 1); esp.poll();
            check("TPM-31", "ThreadedEsp not started: bytes 30 ms apart on the host clock are "
                  "two UDP datagrams (the passive path stamps with the caller's clock)",
                  tr.sent_datagrams.size() == 2 && tr.sent_datagrams[0] == "ab" &&
                  tr.sent_datagrams[1] == "cd"); }
        {   Rig r; enter(r);
            std::string big(5000, 'q');
            r.tr.queue_from_peer(big);
            r.eng.poll(); r.eng.poll();
            check("TPM-32", "passthrough keeps the guest-bound wire one chunk deep across polls "
                  "with no tick", r.eng.pending_to_guest() <= 2048 && r.eng.pending_to_guest() > 0); }
    }

    // ── AT+CIPSTATUS — the missing half of AT+CIPCLOSE=<id> ────────────
    {   Rig r; r.send("AT+CIPSTATUS\r\n"); r.drain();
        check_eq("CSTAT-01", "with an address and no links, the status is 2 (got IP)",
                 r.take(), "\r\nSTATUS:2\r\n\r\nOK\r\n"); }
    {   Rig r; r.send("AT+CWQAP\r\n"); r.drain(); r.take();
        r.send("AT+CIPSTATUS\r\n"); r.drain();
        check_eq("CSTAT-02", "with no AP, the status is 5", r.take(),
                 "\r\nSTATUS:5\r\n\r\nOK\r\n"); }
    {   Rig r;
        r.send("AT+CIPSTART=\"TCP\",\"example.test\",2048\r\n"); r.settle(); r.take();
        r.send("AT+CIPSTATUS\r\n"); r.drain();
        check_eq("CSTAT-03", "an open outbound TCP link reports status 3 and one line naming "
                 "it: id 0, TCP, the RESOLVED peer address (the spec's <\"remote IP\">, not the "
                 "name the guest typed), its port, local port 0, tetype 0 (client)",
                 r.take(),
                 "\r\nSTATUS:3\r\n+CIPSTATUS:0,\"TCP\",\"192.0.2.1\",2048,0,0\r\n\r\nOK\r\n"); }
    {   // The local port is deliberately 0 rather than the host socket's real
        // ephemeral port: that is a HOST detail, and putting it inside the
        // guest buys nothing the guest does not already know.
        Rig r;
        r.send("AT+CIPSTART=\"UDP\",\"example.test\",123\r\n"); r.settle(); r.take();
        r.send("AT+CIPSTATUS\r\n"); r.drain();
        check_eq("CSTAT-04", "a UDP link reports its own protocol, and still no host port",
                 r.take(),
                 "\r\nSTATUS:3\r\n+CIPSTATUS:0,\"UDP\",\"192.0.2.1\",123,0,0\r\n\r\nOK\r\n"); }
    {   Rig r;
        r.send("AT+CIPSTART=\"TCP\",\"example.test\",2048\r\n"); r.settle(); r.take();
        r.send("AT+CIPCLOSE\r\n"); r.drain(); r.take();
        r.send("AT+CIPSTATUS\r\n"); r.drain();
        check_eq("CSTAT-05", "a closed link is gone from the report, which is the whole point "
                 "of pairing this with AT+CIPCLOSE=<id>", r.take(),
                 "\r\nSTATUS:2\r\n\r\nOK\r\n"); }
    {   // THE INBOUND HALF. Mutation testing found this missing: with only
        // outbound rows, `tetype` could be hardcoded to 0 and `<local port>` to
        // 0 and every row still passed. Those two fields are the only thing
        // that distinguishes a link the guest DIALLED from one that dialled IN,
        // which is precisely what a guest asks this command to find out.
        Rig r;
        r.send("AT+CIPMUX=1\r\nAT+CIPSERVER=1,4000\r\n"); r.settle(); r.take();
        add_inbound(r.lsn);
        r.settle(); r.take();
        r.send("AT+CIPSTATUS\r\n"); r.drain();
        const std::string st = r.take();
        check("CSTAT-08", "an accepted link is reported as id 1 - never id 0, which stays the "
              "guest's own outbound slot (design doc §13.7a)",
              st.find("+CIPSTATUS:1,") != std::string::npos);
        check("CSTAT-09", "...with tetype 1, marking it as one the module SERVES rather than "
              "one it dialled",
              st.rfind(",1\r\n") != std::string::npos);
        check("CSTAT-10", "...and <local port> is the listener's own port, which the guest "
              "chose and already knows",
              st.find(",4000,1\r\n") != std::string::npos); }
    {   // A HOST outage and a guest-commanded leave look the same HERE, and
        // that is right: both mean "no address", which is what status 5 says
        // and what `AT+CIFSR` reports as 0.0.0.0 in the very same state. It
        // does not re-open GH #246's boundary — this is the address REPORT,
        // which §16.3 says IS what an outage changes, and CWQ-08 pins that
        // traffic still flows.
        Rig r; r.eng.set_associated(false);
        r.send("AT+CIPSTATUS\r\n"); r.drain();
        check_eq("CSTAT-11", "a HOST outage reports status 5, exactly as AT+CIFSR reports no "
                 "address in the same state", r.take(), "\r\nSTATUS:5\r\n\r\nOK\r\n"); }
    {   Rig r; r.send("AT+CIPSTATUSX\r\n"); r.drain();
        check_eq("CSTAT-06", "AT+CIPSTATUS is an exact entry - trailing text is not swallowed",
                 r.take(), "\r\nERROR\r\n"); }
    {   // The one collision worth pinning: `AT+CIPSTA?` is an exact entry whose
        // 9th character is `?` where this command's is `T`, so neither can
        // shadow the other however the table is ordered.
        Rig r; r.send("AT+CIPSTA?\r\n"); r.drain();
        check("CSTAT-07", "AT+CIPSTA? is not shadowed by the new AT+CIPSTATUS row",
              r.take().find("+CIPSTA:ip:") != std::string::npos); }

    // ══ Group L — AT+CIPDOMAIN (GH #154) ════════════════════════════════
    //
    // THE ORACLE IS THE 1.x MANUAL, §5.2.2, which gives the reply as
    // `+CIPDOMAIN:<IP address>` — UNQUOTED, where ESP-AT v2.3.0.0 quotes it —
    // and the failure as `DNS Fail` then `ERROR`. jnext advertises AT 1.7.4.0
    // and ships `AT+CIPDNS_CUR?`, which does not exist in 2.x at all, so the
    // unquoted form is the one that matches what this module claims to be.

    {   // No resolver wired: the module genuinely cannot do this.
        FakeTransport tr; FakeListener lsn;
        AtEngine      e{tr, &lsn};
        std::string   out;
        e.set_output([&out](std::uint8_t b) { out.push_back(static_cast<char>(b)); });
        for (unsigned char c : std::string("AT+CIPDOMAIN=\"example.test\"\r\n")) e.receive(c);
        for (int i = 0; i < 200000 && e.wants_tick(); ++i) e.tick(1, 1);
        check_eq("DOM-01", "with no resolver wired the command answers ERROR", out,
                 "\r\nERROR\r\n"); }

    {   Rig r; parse_ip("93.184.216.34", r.rsv.answer);
        r.send("AT+CIPDOMAIN=\"example.test\"\r\n"); r.drain();
        check_eq("DOM-02",
                 "AT+CIPDOMAIN answers NOTHING from its own dispatch - the address is not "
                 "knowable yet",
                 r.take(), "");
        r.settle();
        check_eq("DOM-03", "...and the reply arrives from poll(), unquoted per the 1.x manual",
                 r.take(), "\r\n+CIPDOMAIN:93.184.216.34\r\n\r\nOK\r\n");
        check("DOM-03b", "...and the resolver was asked for the name the guest typed",
              r.rsv.last_host == "example.test"); }

    {   Rig r; r.rsv.fail = true;
        r.send("AT+CIPDOMAIN=\"nx.test\"\r\n"); r.settle();
        check_eq("DOM-04", "a lookup that finds nothing answers DNS Fail then ERROR (§5.2.2)",
                 r.take(), "\r\nDNS Fail\r\n\r\nERROR\r\n"); }

    {   // THE NON-DISCLOSURE PROPERTY, asserted as an EQUALITY rather than as
        // two separate expectations: if these two ever diverge, AT+CIPDOMAIN
        // becomes an oracle for "does this name point somewhere the policy
        // hides?" — which is the question AddressPolicy exists to refuse.
        Rig a; a.rsv.fail = true;
        a.send("AT+CIPDOMAIN=\"nx.test\"\r\n"); a.settle();
        Rig b; b.rsv.fail_with_policy = true;
        b.send("AT+CIPDOMAIN=\"metadata.test\"\r\n"); b.settle();
        check_eq("DOM-05",
                 "a POLICY refusal is byte-identical to a DNS miss - the guest cannot use "
                 "this command as an allowlist or address-policy oracle",
                 b.take(), a.take()); }

    {   Rig r; r.send("AT+CIPDOMAIN=example.test\r\n"); r.drain();
        check_eq("DOM-06", "an unquoted name is refused", r.take(), "\r\nERROR\r\n"); }
    {   Rig r; r.send("AT+CIPDOMAIN=\"\"\r\n"); r.drain();
        check_eq("DOM-07", "an empty name is refused", r.take(), "\r\nERROR\r\n"); }
    {   Rig r; r.send("AT+CIPDOMAIN\r\n"); r.drain();
        check_eq("DOM-08", "the bare command with no argument is refused", r.take(),
                 "\r\nERROR\r\n"); }
    {   Rig r; r.send("AT+CIPDOMAIN=?\r\n"); r.drain();
        check_eq("DOM-09", "the =? test form is refused, as everywhere else", r.take(),
                 "\r\nERROR\r\n"); }

    {   // THE DOCUMENTED BOUND, both sides of it. §5.2.2: "length should be
        // less than 64 bytes", so 63 is the longest accepted and 64 is the
        // first refused. A host string is the one guest-supplied value on this
        // path that leaves the module, so its bound is worth pinning exactly.
        Rig r; parse_ip("10.0.0.1", r.rsv.answer);
        r.send("AT+CIPDOMAIN=\"" + std::string(63, 'a') + "\"\r\n"); r.settle();
        check_eq("DOM-10", "a 63-byte name is accepted - the longest the manual allows",
                 r.take(), "\r\n+CIPDOMAIN:10.0.0.1\r\n\r\nOK\r\n"); }
    {   Rig r;
        r.send("AT+CIPDOMAIN=\"" + std::string(64, 'a') + "\"\r\n"); r.drain();
        check_eq("DOM-11", "a 64-byte name is the first one refused", r.take(),
                 "\r\nERROR\r\n");
        check("DOM-11b", "...and it never reached the resolver at all", r.rsv.begins == 0); }
    {   Rig r;
        r.send("AT+CIPDOMAIN=\"" + std::string(600, 'a') + "\"\r\n"); r.drain();
        check_eq("DOM-12",
                 "a name longer than the whole command buffer is refused WHOLE, never "
                 "truncated to something resolvable",
                 r.take(), "\r\nERROR\r\n");
        check("DOM-12b", "...and it too never reached the resolver", r.rsv.begins == 0); }

    {   // FORGING. The reply is built from the RESOLVED ADDRESS and nothing
        // else, so a hostname carrying reply-shaped bytes cannot smuggle them
        // onto the wire. If the name were ever echoed, this is the row that
        // would say so.
        Rig r; r.rsv.fail = true;
        r.send("AT+CIPDOMAIN=\"a\r\n+CIPDOMAIN:6.6.6.6\r\n\r\nOK\r\n\"\r\n");
        r.settle();
        const std::string out = r.take();
        check("DOM-13",
              "a hostname containing a forged +CIPDOMAIN reply cannot inject it - the "
              "answer is built from the resolved address, never from the name",
              out.find("6.6.6.6") == std::string::npos); }

    {   // BUILT BYTE BY BYTE, not from a literal: a `\0` inside a string
        // literal truncates it, so the first version of this row never sent a
        // complete line at all and was asserting against an empty reply.
        //
        // The NUL is the interesting byte. jnext's length check sees the WHOLE
        // name while a platform `getaddrinfo` would stop at the NUL, so the two
        // disagree about what was asked — which is only safe because the
        // allowlist compares the whole string (so a NUL can only make a name
        // match LESS, never more) and the address policy judges whatever came
        // back regardless of the name. Pinned so that reasoning stays true.
        Rig         r;
        r.rsv.fail = true;
        std::string name = "\xff\xfe binary ";
        name.push_back('\0');
        name += " name";
        r.send("AT+CIPDOMAIN=\"" + name + "\"\r\n");
        r.settle();
        check_eq("DOM-14",
                 "a name carrying 8-bit and NUL bytes produces only the ordinary failure "
                 "reply - no crash, no echo, nothing extra",
                 r.take(), "\r\nDNS Fail\r\n\r\nERROR\r\n");
        check("DOM-14b", "...and the resolver was handed the name WHOLE, NUL included",
              r.rsv.last_host == name); }

    {   // DEFERRAL. The guest types ahead while the answer is outstanding; the
        // bytes must be held and replayed IN ORDER afterwards, never answered
        // out of order.
        Rig r; parse_ip("1.2.3.4", r.rsv.answer);
        r.send("AT+CIPDOMAIN=\"example.test\"\r\n");
        r.send("AT\r\n");                       // typed ahead, must be held
        r.drain();
        check_eq("DOM-15", "input typed during a lookup is DEFERRED, not answered", r.take(),
                 "");
        r.settle();
        check_eq("DOM-16",
                 "...and once the answer is out, the deferred line is replayed in order",
                 r.take(), "\r\n+CIPDOMAIN:1.2.3.4\r\n\r\nOK\r\n\r\nOK\r\n"); }

    {   // A DEFERRED LINE THAT IS ITSELF A LOOKUP. The replay loop must stop
        // at it rather than dispatching everything behind it against a
        // half-finished transaction.
        Rig r; parse_ip("5.6.7.8", r.rsv.answer);
        r.send("AT+CIPDOMAIN=\"one.test\"\r\n");
        r.send("AT+CIPDOMAIN=\"two.test\"\r\n");
        r.send("AT\r\n");
        r.drain(); r.take();
        r.settle();
        check_eq("DOM-17", "the first lookup answers and the second is started, not merged",
                 r.take(), "\r\n+CIPDOMAIN:5.6.7.8\r\n\r\nOK\r\n");
        check("DOM-17b", "...and the second really is the one now in flight",
              r.rsv.last_host == "two.test");
        r.settle();
        check_eq("DOM-18", "the second answers next, and only then the line behind it",
                 r.take(), "\r\n+CIPDOMAIN:5.6.7.8\r\n\r\nOK\r\n\r\nOK\r\n"); }

    {   // THE DEADLINE. Simplification (6) said no command but AT+CIPSTART can
        // outlive its own dispatch; this is the second one that can, so it
        // needs the same bound — a guest busy-waiting with no timeout of its
        // own would otherwise wait for the OS resolver to give up.
        Rig r; r.freeze_clock(); r.rsv.park = true;
        r.send("AT+CIPDOMAIN=\"never-answers.test\"\r\n");
        r.settle();
        check_eq("DOM-19", "a resolver that never answers holds the guest, it does not "
                 "answer early", r.take(), "");
        r.advance(11);  // past the 10 s connect timeout
        r.settle();
        check_eq("DOM-20", "...and the deadline ends it with the ordinary failure reply",
                 r.take(), "\r\nDNS Fail\r\n\r\nERROR\r\n"); }

    {   Rig r; r.rsv.refuse_begin = true;
        r.send("AT+CIPDOMAIN=\"example.test\"\r\n"); r.drain();
        check_eq("DOM-21", "a resolver that rejects the request answers ERROR from dispatch",
                 r.take(), "\r\nERROR\r\n"); }

    {   // A LOOKUP NEEDS A STATION AT LEAST AS MUCH AS A CONNECT DOES. A real
        // ESP8266 with no AP association has no DNS server to ask, and
        // `AT+CIPSTART` already refuses in this state (CWM-07). The first
        // version of this command did not, and nothing caught it: not one of
        // the other DOM rows, none of RSLV-* or RGATE-*, and not the functional
        // row, because none of them turns the station off before looking a
        // name up.
        Rig r; parse_ip("1.2.3.4", r.rsv.answer);
        r.send("AT+CWMODE=2\r\n"); r.drain(); r.take();          // SoftAP only
        r.send("AT+CIPDOMAIN=\"example.test\"\r\n"); r.settle();
        check_eq("DOM-23", "with the station turned off by AT+CWMODE=2, a lookup is refused",
                 r.take(), "\r\nERROR\r\n");
        check("DOM-23b", "...and the resolver is never even asked", r.rsv.begins == 0); }

    {   Rig r; parse_ip("1.2.3.4", r.rsv.answer);
        r.send("AT+CWQAP\r\n"); r.drain(); r.take();             // left the AP
        r.send("AT+CIPDOMAIN=\"example.test\"\r\n"); r.settle();
        check_eq("DOM-24", "and the same after AT+CWQAP - no AP, no name server",
                 r.take(), "\r\nERROR\r\n");
        check("DOM-24b", "...resolver untouched here too", r.rsv.begins == 0); }

    {   // THE PREDICATE MATTERS, and this row is what pins WHICH one. A
        // HOST-scheduled outage must NOT refuse a lookup: GH #246 confined
        // itself to the address report, the user guide promises new
        // connections still open during one, and ASSOC-13 + CWQ-08 pin that
        // for `AT+CIPSTART`. Gating on `station_has_ip()` here would have been
        // the easy mistake and would have broken that precedent silently.
        Rig r; parse_ip("1.2.3.4", r.rsv.answer);
        r.eng.set_associated(false);
        r.send("AT+CIPDOMAIN=\"example.test\"\r\n"); r.settle();
        check_eq("DOM-25",
                 "a HOST outage does NOT refuse a lookup - only the guest's own "
                 "AT+CWMODE=2 / AT+CWQAP do",
                 r.take(), "\r\n+CIPDOMAIN:1.2.3.4\r\n\r\nOK\r\n"); }

    {   Rig r; parse_ip("9.9.9.9", r.rsv.answer);
        r.send("AT+CIPDOMAIN=\"a.test\"\r\n"); r.settle(); r.take();
        r.send("AT+CIPDOMAIN=\"b.test\"\r\n"); r.settle();
        check_eq("DOM-22", "a second lookup after the first has answered works normally",
                 r.take(), "\r\n+CIPDOMAIN:9.9.9.9\r\n\r\nOK\r\n");
        check("DOM-22b", "...and the engine really started two lookups", r.rsv.begins == 2); }

    // ══ Group M — AT+PING (GH #154, owner decision on Q6) ═══════════════
    //
    // THE ORACLE IS THE 1.x MANUAL, §5.2.21: success is `+<time>` — a bare
    // plus and the number — and failure is `+timeout`. ESP-AT v2.3.0.0 uses
    // `+PING:<time>` / `+PING:TIMEOUT` instead, and Q1 settled this module as
    // 1.x, so the bare form is the correct one here.

    {   FakeTransport tr; FakeListener lsn; FakeResolver rsv;
        AtEngine      e{tr, &lsn, &rsv};            // no pinger
        std::string   out;
        e.set_output([&out](std::uint8_t b) { out.push_back(static_cast<char>(b)); });
        for (unsigned char c : std::string("AT+PING=\"example.test\"\r\n")) e.receive(c);
        for (int i = 0; i < 200000 && e.wants_tick(); ++i) e.tick(1, 1);
        check_eq("PING-01", "with no pinger wired the command answers ERROR", out,
                 "\r\nERROR\r\n"); }

    {   Rig r; r.png.rtt = 12;
        r.send("AT+PING=\"example.test\"\r\n"); r.drain();
        check_eq("PING-02", "AT+PING answers NOTHING from its own dispatch", r.take(), "");
        r.settle();
        check_eq("PING-03", "...and the reply is the 1.x bare form: +<time> then OK",
                 r.take(), "\r\n+12\r\n\r\nOK\r\n");
        check("PING-03b", "...for the host the guest named", r.png.last_host == "example.test"); }

    {   Rig r; r.png.rtt = 0;
        r.send("AT+PING=\"127.0.0.1\"\r\n"); r.settle();
        check_eq("PING-04", "a sub-millisecond reply reports +0, which is a real answer",
                 r.take(), "\r\n+0\r\n\r\nOK\r\n"); }

    {   Rig r; r.png.fail = true;
        r.send("AT+PING=\"nx.test\"\r\n"); r.settle();
        check_eq("PING-05", "an unreachable host answers +timeout then ERROR (§5.2.21)",
                 r.take(), "\r\n+timeout\r\n\r\nERROR\r\n"); }

    {   // THE ANTI-ORACLE PROPERTY, as an EQUALITY. A host the allowlist
        // refused and a host that simply did not answer must be the same
        // bytes, or AT+PING becomes a way to enumerate the allowlist. The
        // gate's own half is pinned in esp_wiring_test; this is the engine's.
        Rig a; a.png.fail = true; a.png.fail_reason = "host did not answer";
        a.send("AT+PING=\"nx.test\"\r\n"); a.settle();
        Rig b; b.png.fail = true; b.png.fail_reason = "host is not in the --esp-allow list";
        b.send("AT+PING=\"blocked.test\"\r\n"); b.settle();
        check_eq("PING-06",
                 "an allowlist refusal is byte-identical to a host that did not answer",
                 b.take(), a.take()); }

    {   // NO STATION, NO ECHO — the gate whose absence was the last review's
        // blocker on AT+CIPDOMAIN, applied here from the start.
        Rig r; r.png.rtt = 5;
        r.send("AT+CWMODE=2\r\n"); r.drain(); r.take();
        r.send("AT+PING=\"example.test\"\r\n"); r.settle();
        check_eq("PING-07", "with the station off by AT+CWMODE=2, a ping is refused",
                 r.take(), "\r\nERROR\r\n");
        check("PING-07b", "...and the pinger is never even asked", r.png.begins == 0); }
    {   Rig r; r.png.rtt = 5;
        r.send("AT+CWQAP\r\n"); r.drain(); r.take();
        r.send("AT+PING=\"example.test\"\r\n"); r.settle();
        check_eq("PING-08", "and the same after AT+CWQAP", r.take(), "\r\nERROR\r\n");
        check("PING-08b", "...pinger untouched here too", r.png.begins == 0); }
    {   // ...but a HOST-scheduled outage must NOT refuse. Same predicate
        // question as DOM-25; mutating it to station_has_ip() fails this row.
        Rig r; r.png.rtt = 5;
        r.eng.set_associated(false);
        r.send("AT+PING=\"example.test\"\r\n"); r.settle();
        check_eq("PING-09", "a HOST outage does NOT refuse a ping - only the guest's own "
                 "AT+CWMODE=2 / AT+CWQAP do", r.take(), "\r\n+5\r\n\r\nOK\r\n"); }

    {   Rig r; r.send("AT+PING=example.test\r\n"); r.drain();
        check_eq("PING-10", "an unquoted host is refused", r.take(), "\r\nERROR\r\n"); }
    {   Rig r; r.send("AT+PING=\"\"\r\n"); r.drain();
        check_eq("PING-11", "an empty host is refused", r.take(), "\r\nERROR\r\n"); }
    {   Rig r; r.send("AT+PING=?\r\n"); r.drain();
        check_eq("PING-12", "the =? test form is refused", r.take(), "\r\nERROR\r\n"); }
    {   Rig r; r.png.refuse_begin = true;
        r.send("AT+PING=\"-f\"\r\n"); r.drain();
        check_eq("PING-13",
                 "a host the pinger refuses - a leading '-' would be an OPTION, not a host "
                 "- answers ERROR from dispatch",
                 r.take(), "\r\nERROR\r\n"); }
    {   Rig r; r.png.rtt = 1;
        r.send("AT+PING=\"" + std::string(63, 'a') + "\"\r\n"); r.settle();
        check_eq("PING-14", "a 63-byte host is accepted", r.take(), "\r\n+1\r\n\r\nOK\r\n"); }
    {   Rig r;
        r.send("AT+PING=\"" + std::string(64, 'a') + "\"\r\n"); r.drain();
        check_eq("PING-15", "a 64-byte host is the first refused", r.take(), "\r\nERROR\r\n");
        check("PING-15b", "...and never reaches the pinger", r.png.begins == 0); }

    {   // FORGING. The reply is built from the RTT and nothing else, so a host
        // carrying a reply-shaped string cannot smuggle it onto the wire.
        Rig r; r.png.fail = true;
        r.send("AT+PING=\"a\r\n+999\r\n\r\nOK\r\n\"\r\n"); r.settle();
        check("PING-16",
              "a host containing a forged +<time> reply cannot inject it - the answer is "
              "built from the measured RTT, never from the host string",
              r.take().find("+999") == std::string::npos); }

    {   Rig r; r.png.rtt = 3;
        r.send("AT+PING=\"example.test\"\r\n");
        r.send("AT\r\n");                        // typed ahead, must be held
        r.drain();
        check_eq("PING-17", "input typed during a ping is DEFERRED", r.take(), "");
        r.settle();
        check_eq("PING-18", "...and replayed in order once the answer is out", r.take(),
                 "\r\n+3\r\n\r\nOK\r\n\r\nOK\r\n"); }

    {   Rig r; r.freeze_clock(); r.png.park = true;
        r.send("AT+PING=\"never-answers.test\"\r\n"); r.settle();
        check_eq("PING-19", "a pinger that never answers holds the guest", r.take(), "");
        r.advance(11);
        r.settle();
        check_eq("PING-20", "...and the deadline ends it with the ordinary failure reply",
                 r.take(), "\r\n+timeout\r\n\r\nERROR\r\n"); }

    {   // ══ THE WORKER HOOK ═══════════════════════════════════════════════
        //
        // `ThreadedEsp`'s worker does NOT call `AtEngine::poll()`. It calls the
        // halves — `advance_transports()`, `service_transports()`,
        // `service_domain_lookup()`, `service_ping()` — directly, so the
        // transport pass can run unlocked. A service step added only to
        // `poll()` therefore never runs for ANY threaded consumer, which is
        // every real one: jnext builds a `ThreadedEsp`, never a bare engine.
        //
        // THAT EXACT BUG SHIPPED ONCE ON `AT+CIPDOMAIN` and cost a review
        // cycle; 744 unit rows passed while the product did nothing. Every
        // other row in this suite drives the PASSIVE core, so none of them can
        // see it — which mutation testing confirmed by deleting the worker's
        // `service_ping()` call and watching all 802 rows stay green.
        //
        // This row is the one that looks. It drives the REAL wrapper.
        FakeTransport tr;
        FakeListener  lsn;
        FakeResolver  rsv;
        FakePinger    png;
        png.rtt = 21;
        ThreadedEsp   esp{tr, &lsn, &rsv, &png};
        std::string   guest;
        esp.set_output([&guest](std::uint8_t b) { guest.push_back(static_cast<char>(b)); });

        // Fed INLINE, before the worker exists, so the command is dispatched
        // and `ping_pending_` is set deterministically rather than raced.
        for (unsigned char c : std::string("AT+PING=\"example.test\"\r\n")) esp.receive(c);
        esp.start();

        // Drain toward the guest for as long as the worker needs to service the
        // ping. Bounded so a missing hook FAILS rather than hanging the suite.
        for (int i = 0; i < 4000 && guest.find("OK\r\n") == std::string::npos; ++i) {
            esp.tick(BYTE_TICKS, BYTE_TICKS);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        esp.stop();
        check_eq("PWORK-01",
                 "the THREADED wrapper services a ping - a hook added only to poll() would "
                 "never run for any real consumer, and this is the only row that looks",
                 guest, "\r\n+21\r\n\r\nOK\r\n"); }

    // ══ Group N — SNTP (GH #154, owner decision on Q7) ══════════════════
    //
    // ORACLE: the 1.x manual §5.2.28-29. Timezone range [-11,13], required
    // when enabling; the reply is asctime style.

    {   Rig r; r.send("AT+CIPSNTPCFG?\r\n"); r.drain();
        check_eq("SCFG-01", "power-on: disabled, UTC, and the three servers the manual names",
                 r.take(),
                 "\r\n+CIPSNTPCFG:0,0,\"cn.ntp.org.cn\",\"ntp.sjtu.edu.cn\",\"us.pool.ntp.org\""
                 "\r\n\r\nOK\r\n"); }
    {   Rig r; r.send("AT+CIPSNTPCFG=1,8\r\nAT+CIPSNTPCFG?\r\n"); r.drain();
        check("SCFG-02", "enabling with a timezone is accepted and reported back",
              r.take().find("+CIPSNTPCFG:1,8,") != std::string::npos); }
    {   Rig r; r.send("AT+CIPSNTPCFG=1\r\n"); r.drain();
        check_eq("SCFG-03",
                 "enabling with NO timezone is refused - the manual makes it required there",
                 r.take(), "\r\nERROR\r\n"); }
    {   Rig r; r.send("AT+CIPSNTPCFG=0\r\n"); r.drain();
        check_eq("SCFG-04", "disabling needs no timezone", r.take(), "\r\nOK\r\n"); }
    {   Rig r; r.send("AT+CIPSNTPCFG=1,-11\r\n"); r.drain();
        check_eq("SCFG-05", "-11 is the documented lower bound and is accepted", r.take(),
                 "\r\nOK\r\n"); }
    {   Rig r; r.send("AT+CIPSNTPCFG=1,13\r\n"); r.drain();
        check_eq("SCFG-06", "+13 is the documented upper bound and is accepted", r.take(),
                 "\r\nOK\r\n"); }
    {   Rig r; r.send("AT+CIPSNTPCFG=1,-12\r\n"); r.drain();
        check_eq("SCFG-07", "-12 is the first refused below", r.take(), "\r\nERROR\r\n"); }
    {   Rig r; r.send("AT+CIPSNTPCFG=1,14\r\n"); r.drain();
        check_eq("SCFG-08", "+14 is the first refused above", r.take(), "\r\nERROR\r\n"); }
    {   Rig r; r.send("AT+CIPSNTPCFG=1,eight\r\n"); r.drain();
        check_eq("SCFG-09", "a non-numeric timezone is refused, never coerced", r.take(),
                 "\r\nERROR\r\n"); }
    {   Rig r; r.send("AT+CIPSNTPCFG=2,0\r\n"); r.drain();
        check_eq("SCFG-10", "an enable other than 0/1 is refused", r.take(), "\r\nERROR\r\n"); }
    {   Rig r;
        r.send("AT+CIPSNTPCFG=1,0,\"a.ntp.test\",\"b.ntp.test\"\r\nAT+CIPSNTPCFG?\r\n");
        r.drain();
        check("SCFG-11", "named servers replace the defaults and are reported back",
              r.take().find("\"a.ntp.test\",\"b.ntp.test\"") != std::string::npos); }
    {   Rig r; r.send("AT+CIPSNTPCFG=1,0,unquoted.test\r\n"); r.drain();
        check_eq("SCFG-12",
                 "an unquoted server is REFUSED rather than ignored - a guest that named one "
                 "and was not told must not end up querying a different server",
                 r.take(), "\r\nERROR\r\n"); }
    {   Rig r; r.send("AT+CIPSNTPCFG=1,0,\"a;rm -rf b\"\r\n"); r.drain();
        check_eq("SCFG-13", "a server that cannot be a hostname is refused", r.take(),
                 "\r\nERROR\r\n"); }
    {   Rig r; r.send("AT+CIPSNTPCFG=?\r\n"); r.drain();
        check_eq("SCFG-14", "the =? test form is refused", r.take(), "\r\nERROR\r\n"); }

    {   Rig r; r.send("AT+CIPSNTPTIME?\r\n"); r.settle();
        check_eq("STIME-01",
                 "with SNTP disabled the module reports the epoch and asks nobody - a guest "
                 "polling for a sane year keeps polling, which ERROR would not allow",
                 r.take(), "\r\n+CIPSNTPTIME:Thu Jan 01 00:00:00 1970\r\n\r\nOK\r\n");
        check("STIME-01b", "...and no query was made", r.snt.begins == 0); }
    {   Rig r; r.send("AT+CIPSNTPCFG=1,0\r\n"); r.drain(); r.take();
        r.send("AT+CIPSNTPTIME?\r\n"); r.drain();
        check_eq("STIME-02", "the query answers NOTHING from its own dispatch", r.take(), "");
        r.settle();
        check_eq("STIME-03", "...and the reply is the real time, asctime style",
                 r.take(), "\r\n+CIPSNTPTIME:Thu Aug 04 14:48:05 2016\r\n\r\nOK\r\n");
        check("STIME-03b", "...from the configured server",
              r.snt.last_server == "cn.ntp.org.cn"); }
    {   Rig r; r.send("AT+CIPSNTPCFG=1,8\r\n"); r.drain(); r.take();
        r.send("AT+CIPSNTPTIME?\r\n"); r.settle();
        check_eq("STIME-04", "the configured timezone is applied to the reply", r.take(),
                 "\r\n+CIPSNTPTIME:Thu Aug 04 22:48:05 2016\r\n\r\nOK\r\n"); }
    {   Rig a; a.snt.fail = true;
        a.send("AT+CIPSNTPCFG=1,0\r\n"); a.drain(); a.take();
        a.send("AT+CIPSNTPTIME?\r\n"); a.settle();
        Rig b; b.snt.refuse_begin = true;
        b.send("AT+CIPSNTPCFG=1,0,\"blocked.test\"\r\n"); b.drain(); b.take();
        b.send("AT+CIPSNTPTIME?\r\n"); b.settle();
        check_eq("STIME-05",
                 "a refused server is byte-identical to one that did not answer", b.take(),
                 a.take()); }
    {   Rig r; r.send("AT+CIPSNTPCFG=1,0\r\nAT+CWMODE=2\r\n"); r.drain(); r.take();
        r.send("AT+CIPSNTPTIME?\r\n"); r.settle();
        check("STIME-06", "with no station the module reports the epoch and asks nobody",
              r.take().find("Thu Jan 01 00:00:00 1970") != std::string::npos &&
                  r.snt.begins == 0); }
    {   Rig r; r.send("AT+CIPSNTPCFG=1,0\r\n"); r.drain(); r.take();
        r.send("AT+CIPSNTPTIME?\r\n");
        r.send("AT\r\n");
        r.drain();
        check_eq("STIME-07", "input typed during a query is DEFERRED", r.take(), "");
        r.settle();
        check_eq("STIME-08", "...and replayed in order after the reply", r.take(),
                 "\r\n+CIPSNTPTIME:Thu Aug 04 14:48:05 2016\r\n\r\nOK\r\n\r\nOK\r\n"); }
    {   Rig r; r.freeze_clock(); r.snt.park = true;
        r.send("AT+CIPSNTPCFG=1,0\r\n"); r.drain(); r.take();
        r.send("AT+CIPSNTPTIME?\r\n"); r.settle();
        check_eq("STIME-09", "a server that never answers holds the guest", r.take(), "");
        r.advance(11);
        r.settle();
        check("STIME-10", "...and the deadline ends it with the epoch, not a hang",
              r.take().find("Thu Jan 01 00:00:00 1970") != std::string::npos); }

    {   // THE SAME HOOK, FOR SNTP. PWORK-01 proves the wrapper services a
        // ping; mutation testing showed that said nothing about
        // `service_sntp()` — deleting that call left all 851 rows green. Each
        // service step added to the worker needs its own row, because the
        // worker is the ONLY place they are called for a real consumer.
        FakeTransport tr;
        FakeListener  lsn;
        FakeResolver  rsv;
        FakePinger    png;
        FakeSntp      snt;
        ThreadedEsp   esp{tr, &lsn, &rsv, &png, &snt};
        std::string   guest;
        esp.set_output([&guest](std::uint8_t b) { guest.push_back(static_cast<char>(b)); });

        for (unsigned char c : std::string("AT+CIPSNTPCFG=1,0\r\nAT+CIPSNTPTIME?\r\n"))
            esp.receive(c);
        esp.start();
        for (int i = 0; i < 4000 && guest.find("2016\r\n") == std::string::npos; ++i) {
            esp.tick(BYTE_TICKS, BYTE_TICKS);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        esp.stop();
        check("PWORK-02",
              "the THREADED wrapper services an SNTP query too - its own hook, its own row",
              guest.find("+CIPSNTPTIME:Thu Aug 04 14:48:05 2016") != std::string::npos); }

    std::printf("\n======================================================\n");
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n", g_total, g_pass, g_fail,
                g_skip);
    return g_fail == 0 ? 0 : 1;
}
