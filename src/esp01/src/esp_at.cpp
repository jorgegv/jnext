// AT command engine for the emulated ESP-01 (GH #25, branch 3 of 6).
// Rationale, evidence and the deliberate modelling simplifications are all in
// esp_at.h — read that first; this file only implements what it states.

#include "esp01/esp_at.h"

#include <cstdlib>

#include "esp01/esp_log.h"
#include "esp01/stream_digest.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>

namespace esp {

namespace {

// GH #319: the byte-stream digests of the nextsync-func diagnosis (see
// stream_digest.h). One per hop this file owns; each is fed from one place only,
// and only when the debug level is on.
//   sock-in     bytes the peer's socket handed the engine
//   ipd-framed  bytes taken out of the receive buffer into a +IPD frame
//   esp-out     bytes the engine releases toward the guest's UART
StreamDigest g_dg_sock_in, g_dg_ipd_framed, g_dg_esp_out;

void digest_exact(const StreamDigest& d, const char* name, long queued = -1) {
    if (!detail::log_wanted(LogLevel::Debug)) return;
    if (queued < 0) log_debug("digest-exact {} off={} fnv={}", name, d.offset(), d.hash_hex());
    else log_debug("digest-exact {} off={} fnv={} queued={}", name, d.offset(), d.hash_hex(), queued);
}

void digest_feed(StreamDigest& d, const char* name, std::uint8_t b) {
    if (!detail::log_wanted(LogLevel::Debug)) return;
    if (d.feed(b)) log_debug("digest {} off={} fnv={}", name, d.offset(), d.hash_hex());
}

/// Case-insensitive prefix test; `rest` receives what follows the prefix. An
/// EXACT match is the case where `rest` comes back empty, which is how the
/// dispatch table serves both kinds of entry with one comparison.
bool iprefix(const std::string& s, const char* lit, std::string& rest) {
    std::size_t i = 0;
    for (; lit[i] != '\0'; ++i) {
        if (i >= s.size()) return false;
        if (std::toupper(static_cast<unsigned char>(s[i])) !=
            std::toupper(static_cast<unsigned char>(lit[i])))
            return false;
    }
    rest.assign(s, i, std::string::npos);
    return true;
}

/// Case-insensitive whole-string compare. Command NAMES are folded; command
/// ARGUMENTS never are, so a hostname keeps its case.
bool ieq(const std::string& s, const char* lit) {
    std::string rest;
    return iprefix(s, lit, rest) && rest.empty();
}

/// Parse a run of decimal digits filling the WHOLE of `s`. Returns false on an
/// empty string, any non-digit, or a value above `limit` — so a malformed
/// argument becomes `ERROR` rather than a silently clamped number.
bool parse_uint(const std::string& s, std::uint32_t limit, std::uint32_t& out) {
    if (s.empty()) return false;
    std::uint64_t v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + static_cast<std::uint64_t>(c - '0');
        if (v > limit) return false;
    }
    out = static_cast<std::uint32_t>(v);
    return true;
}

/// Render bytes for a log line with C escapes, so CR/LF framing and the
/// trailing space of the `> ` prompt are visible rather than invisible.
std::string escape(const std::uint8_t* data, std::size_t len) {
    std::string out;
    out.reserve(len + 8);
    for (std::size_t i = 0; i < len; ++i) {
        const std::uint8_t c = data[i];
        switch (c) {
            case '\r': out += "\\r"; break;
            case '\n': out += "\\n"; break;
            case '\\': out += "\\\\"; break;
            default:
                if (c >= 0x20 && c < 0x7F) {
                    out += static_cast<char>(c);
                } else {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\x%02X", c);
                    out += buf;
                }
        }
    }
    return out;
}

std::string escape(const std::string& s) {
    return escape(reinterpret_cast<const std::uint8_t*>(s.data()), s.size());
}

/// Pull one `"…"`-quoted field off the front of `s`, consuming it (and any
/// single following comma). Returns false if `s` does not start with a quote
/// or the quote is unterminated.
bool take_quoted(std::string& s, std::string& out) {
    if (s.empty() || s.front() != '"') return false;
    const std::size_t end = s.find('"', 1);
    if (end == std::string::npos) return false;
    out.assign(s, 1, end - 1);
    s.erase(0, end + 1);
    if (!s.empty() && s.front() == ',') s.erase(0, 1);
    return true;
}

/// Pull one unquoted comma-delimited field off the front of `s`.
std::string take_field(std::string& s) {
    const std::size_t comma = s.find(',');
    std::string field;
    if (comma == std::string::npos) {
        field.swap(s);
    } else {
        field.assign(s, 0, comma);
        s.erase(0, comma + 1);
    }
    return field;
}

}  // namespace

// ─── Dispatch table ───────────────────────────────────────────────────
//
// Scanned in order, first match wins. PREFIX entries are listed longest-first
// where one name could shadow another, so that the more specific command is
// reached: `AT+CIPSENDEX=` before `AT+CIPSEND=`, `AT+UART_CUR=`/`_DEF=` before
// `AT+UART=`. (They happen to diverge before the shorter name ends, so order
// is belt-and-braces rather than load-bearing — but the next command added may
// not be so lucky.)
const AtEngine::CommandEntry AtEngine::kCommands[] = {
    {"AT",             false, &AtEngine::cmd_at},
    {"ATE0",           false, &AtEngine::cmd_echo_off},
    {"ATE1",           false, &AtEngine::cmd_echo_on},
    {"AT+RST",         false, &AtEngine::cmd_reset},
    {"AT+CIPCLOSE",    false, &AtEngine::cmd_cipclose},
    {"AT+GMR",         false, &AtEngine::cmd_gmr},
    {"AT+CWJAP?",      false, &AtEngine::cmd_cwjap},
    {"AT+CIPSTA?",     false, &AtEngine::cmd_cipsta},
    {"AT+CIFSR",       false, &AtEngine::cmd_cifsr},
    {"AT+CIPDNS_CUR?", false, &AtEngine::cmd_cipdns},
    {"AT+CIPSTART=",   true,  &AtEngine::cmd_cipstart},
    {"AT+CIPSENDEX=",  true,  &AtEngine::cmd_cipsendex},
    {"AT+CIPSEND=",    true,  &AtEngine::cmd_cipsend},
    // GH #650: the BARE `AT+CIPSEND` of passthrough mode. Exact, so
    // `dispatch_line` skips it when text follows and `AT+CIPSEND=`/`AT+CIPSENDEX=`
    // still reach their own rows.
    {"AT+CIPSEND",     false, &AtEngine::cmd_cipsend_passthrough},
    // The exact `AT+CIPCLOSE` entry above cannot shadow this one: an exact
    // entry with trailing text is skipped by `dispatch_line`, so
    // `AT+CIPCLOSE=1` walks past it and lands here (GH #211).
    {"AT+CIPCLOSE=",   true,  &AtEngine::cmd_cipclose_id},
    {"AT+CIPSERVER=",  true,  &AtEngine::cmd_cipserver},
    {"AT+CIPSTO?",     false, &AtEngine::cmd_cipsto_query},
    {"AT+CIPSTO=",     true,  &AtEngine::cmd_cipsto},
    {"AT+CIPMUX=",     true,  &AtEngine::cmd_cipmux},
    {"AT+UART_CUR=",   true,  &AtEngine::cmd_uart},
    {"AT+UART_DEF=",   true,  &AtEngine::cmd_uart},
    {"AT+UART=",       true,  &AtEngine::cmd_uart},

    // ─── GH #154 ────────────────────────────────────────────────────────
    // The Wi-Fi configuration category, and the query forms of commands that
    // shipped set-only. No new dispatch mechanism: the table already
    // distinguishes an exact entry from a prefix one, and a `?` form is just
    // another exact entry — which is what design-doc §3 choice C predicted
    // ("adding rows, not extending an if/else chain"). An earlier plan for
    // this work proposed a shared pre-parse rule for `?`; reading the table
    // showed the rows ARE the mechanism, so the rule was not built.
    //
    // NO `=?` TEST FORMS. ESP-AT v2.3.0.0 documents the test form of no
    // command at all, so their replies would be invented. `AT+CWMODE=?`
    // therefore reaches cmd_cwmode, fails to parse `?` as a mode, and answers
    // ERROR — refused by decision, not only by accident.
    {"AT+CWMODE?",     false, &AtEngine::cmd_cwmode_query},
    {"AT+CWMODE=",     true,  &AtEngine::cmd_cwmode},
    {"AT+CWJAP=",      true,  &AtEngine::cmd_cwjap_set},
    {"AT+CWLAP",       false, &AtEngine::cmd_cwlap},
    {"AT+CWQAP",       false, &AtEngine::cmd_cwqap},
    {"AT+CIPMUX?",     false, &AtEngine::cmd_cipmux_query},
    {"AT+CIPSERVER?",  false, &AtEngine::cmd_cipserver_query},
    {"AT+CIPMODE?",    false, &AtEngine::cmd_cipmode_query},
    {"AT+CIPMODE=",    true,  &AtEngine::cmd_cipmode},
    // `AT+CIPSTATUS` cannot be shadowed by the exact `AT+CIPSTA?` entry above:
    // that entry's 9th character is `?` where this line's is `T`.
    {"AT+CIPSTATUS",   false, &AtEngine::cmd_cipstatus},
    {"AT+CIPDOMAIN=",  true,  &AtEngine::cmd_cipdomain},
    {"AT+PING=",       true,  &AtEngine::cmd_ping},
    {"AT+CIPSNTPCFG?", false, &AtEngine::cmd_cipsntpcfg_query},
    {"AT+CIPSNTPCFG=", true,  &AtEngine::cmd_cipsntpcfg},
    {"AT+CIPSNTPTIME?", false, &AtEngine::cmd_cipsntptime_query},
    {"AT+UART_CUR?",   false, &AtEngine::cmd_uart_query_cur},
    {"AT+UART_DEF?",   false, &AtEngine::cmd_uart_query_def},
    {"AT+UART?",       false, &AtEngine::cmd_uart_query},
};
const std::size_t AtEngine::kCommandCount = sizeof(kCommands) / sizeof(kCommands[0]);

AtEngine::AtEngine(EspTransport& transport, EspListener* listener, EspResolver* resolver,
                   EspPinger* pinger, EspSntpClient* sntp)
    : listener_(listener), resolver_(resolver), pinger_(pinger), sntp_(sntp) {
    // Slot 0 borrows the host's transport — `owned=false`, so clearing the slot
    // can never free an object the host still holds. Slots 1..4 start empty and
    // are filled with OWNED transports by `accept_connections()`, which is what
    // makes them inert until then: every per-slot loop skips a null.
    conn_[SINGLE_CID].transport = TransportPtr(&transport, TransportOwnership{/*owned=*/false});
}

// ─── Guest TX -> engine ───────────────────────────────────────────────

void AtEngine::set_emulated_clock(EmulatedClock now, std::uint64_t ticks_per_second) {
    emu_clock_    = std::move(now);
    pt_gap_ticks_ = ticks_per_second * PASSTHROUGH_GAP_MS / 1000;
}

void AtEngine::receive(std::uint8_t byte) { receive_at(byte, emulated_now()); }

void AtEngine::receive_at(std::uint8_t byte, std::uint64_t stamp) {
    rx_stamp_ = stamp;
    // GH #319: the guest is starting a command. What the engine has released so
    // far, EXACTLY, and how many bytes it still holds for the guest: if the guest
    // timed out waiting for a reply, `queued` says whether the reply was all out.
    if (mode_ == Mode::Command && line_.empty() && (byte == 'A' || byte == 'a')) wire_.with_size([](std::size_t n) { digest_exact(g_dg_esp_out, "esp-out-at-cmd", static_cast<long>(n)); });
    if (conn_[SINGLE_CID].connecting || domain_pending_ || ping_pending_ || sntp_pending_) {
        // A connect is in flight and its OK/ERROR has not been decided yet.
        // Real firmware answers `busy p...`, which is on the never-emit list,
        // so instead the input waits: nothing is lost and nothing is answered
        // out of order.
        deferred_.push_back(byte);
        // `log_hex_byte` rather than a `{:#04x}` spec: the seam substitutes
        // `{}` and ignores specs on purpose (esp_log.h), and an ostream would
        // print a `uint8_t` as a character.
        log_trace("rx byte {} deferred (connect in flight)", log_hex_byte(byte));
        refresh_tick_gate();
        return;
    }
    feed(byte);
    refresh_tick_gate();
}

void AtEngine::feed(std::uint8_t byte) {
    // THE LF OF A CRLF TERMINATOR BELONGS TO THE TERMINATOR, IN EVERY MODE.
    // This is not cosmetic. NXtel sends `AT+CIPSEND=3\r\n` and then, as a
    // separate write, its payload (esp.asm:44-46). If the LF is still
    // in-flight when the command switches to payload mode it becomes payload
    // byte 1 — the guest's own line terminator is transmitted to the peer, the
    // real first byte is displaced, and every byte after it is off by one.
    const bool terminator_lf = expect_lf_;
    expect_lf_ = false;
    if (terminator_lf && byte == '\n') return;

    if (mode_ == Mode::Payload) {
        payload_.push_back(byte);
        if (payload_.size() >= payload_len_) finish_payload();
        return;
    }

    if (mode_ == Mode::Passthrough) {
        // A byte that arrives a full gap after the last one ends the packet
        // before it, which may be the `+++` escape: then this byte is already
        // a command byte and falls through to the line parser below.
        expire_packet(rx_stamp_);
        if (mode_ == Mode::Passthrough) {
            // No echo and no parsing: these are data (firmware: no echo).
            pt_packet_.push_back(byte);
            pt_last_ = rx_stamp_;
            if (pt_packet_.size() >= MAX_SEND_LEN) close_packet();
            return;
        }
    }

    if (byte == '\r') {
        expect_lf_ = true;
        // Echo the terminator whole, and BEFORE the reply — with the echo
        // state as it was when the line arrived, so `ATE1` does not retro-echo
        // its own line and `ATE0` does not lose its terminator.
        if (echo_) queue("\r\n");
        dispatch_line();
        line_.clear();
        line_overflow_ = false;
        return;
    }
    // A stray LF — one that does not follow a CR — can never be part of an AT
    // command, so it is dropped rather than terminating a second, empty line.
    // Together with the terminator rule above, that is what makes nextsync's
    // `\r\n` probe, and NXtel's trailing payload CR,LF, produce exactly ONE
    // `ERROR` and not two.
    if (byte == '\n') return;

    // Echo is command-mode only and byte-by-byte — real firmware never echoes
    // a CIPSEND payload either.
    if (echo_) queue_raw(&byte, 1);

    if (line_.size() < MAX_COMMAND_LEN) {
        line_.push_back(static_cast<char>(byte));
    } else {
        line_overflow_ = true;
    }
}

void AtEngine::dispatch_line() {
    if (line_overflow_) {
        // Refused WHOLE. Running the truncated prefix would be worse than
        // useless: 512 characters of an `AT+CIPSTART=` is still a valid
        // `AT+CIPSTART=`, so a truncate-and-run reading would open a
        // connection to a host the guest never named.
        log_debug("AT line over {} bytes - refusing the whole line", MAX_COMMAND_LEN);
        queue_error();
        return;
    }

    log_debug("AT <- \"{}\"", escape(line_));

    // The empty line. nextsync sends it as its very first byte pair and again
    // after every baud switch, and parses `ERROR` as proof the link is alive.
    if (line_.empty()) {
        queue_error();
        return;
    }

    std::string rest;
    for (std::size_t i = 0; i < kCommandCount; ++i) {
        const CommandEntry& e = kCommands[i];
        if (!iprefix(line_, e.name, rest)) continue;
        if (!e.prefix && !rest.empty()) continue;  // exact entry, extra text
        (this->*e.handler)(rest);
        return;
    }

    log_debug("unsupported command \"{}\" - answering ERROR", escape(line_));
    queue_error();
}

void AtEngine::finish_payload() {
    Connection& c = conn_[payload_cid_];
    log_debug("payload complete: {} byte(s) from the guest for cid {}", payload_.size(),
               payload_cid_);
    log_trace("payload bytes: {}", escape(payload_.data(), payload_.size()));

    // Offer the whole payload to the socket at once; whatever the kernel will
    // not take is buffered and retried from poll(). `SEND OK` is emitted as
    // soon as the bytes are ACCEPTED BY THE ENGINE — `SEND FAIL` is on the
    // never-emit list, so a later socket failure surfaces as `CLOSED`, which
    // is a state the NextZXOS driver does understand.
    if (c.protocol == Protocol::Udp) {
        // ONE `AT+CIPSEND` IS ONE DATAGRAM. Queued whole and kept whole: if a
        // second CIPSEND completes while the first is still unsent, they must
        // leave as two datagrams, not as one concatenation the peer would read
        // as a single malformed message.
        c.tx_datagrams.push_back(payload_);
    } else {
        for (std::uint8_t b : payload_) c.tx.push_back(b);
    }
    payload_.clear();
    payload_len_ = 0;
    mode_ = Mode::Command;

    flush_outbound(payload_cid_);
    queue("\r\nSEND OK\r\n");
}

// ─── Command handlers ─────────────────────────────────────────────────

void AtEngine::cmd_at(const std::string&) { queue_ok(); }

void AtEngine::cmd_echo_off(const std::string&) {
    echo_ = false;
    log_debug("echo off");
    queue_ok();
}

void AtEngine::cmd_echo_on(const std::string&) {
    echo_ = true;
    log_debug("echo on");
    queue_ok();
}

void AtEngine::cmd_reset(const std::string&) {
    // A module reboot. Any live connection dies with it, and deliberately
    // WITHOUT a `CLOSED`: the guest asked for the reset, and an unsolicited
    // CLOSED is exactly what ESPATreadme.TXT:92 warns leaves the driver in an
    // unknown state.
    for (std::size_t cid = 0; cid < MAX_CONNECTIONS; ++cid) {
        Connection& c = conn_[cid];
        if (!c.transport) continue;
        if (c.open || c.connecting) {
            log_info("AT+RST - dropping the connection to {}:{}", c.host, c.port);
            c.transport->close();
        }
        c.open          = false;
        c.connecting    = false;
        c.close_pending = false;
        c.multiplexed   = false;
        c.protocol      = Protocol::Tcp;  // power-on default
        c.local_port    = 0;
        c.clear_buffers();
        release_inbound(cid);
    }
    // The server does not survive the reboot either. Real firmware requires
    // `AT+CIPSERVER` to be re-issued after a restart, and design doc §13.4
    // makes it a security property rather than only a fidelity one: a listening
    // port that outlived the module that opened it is exactly how this leaks.
    if (listener_ && listener_->listening()) {
        log_info("AT+RST - closing the server on port {}", listener_->port());
        listener_->close();
    }
    mode_        = Mode::Command;
    payload_len_ = 0;
    payload_.clear();
    deferred_.clear();
    echo_ = false;  // power-on default — see simplification (2) in the header
    // Back to the power-on default, which is the value nextsync depends on
    // never having to ask for.
    cipmux_ = false;
    // And CIPMODE (GH #650): the NONOS firmware does not store it (only
    // `AT+SAVETRANSLINK` does, and jnext has no flash), so a restart ends
    // passthrough and an open packet with it.
    cipmode_ = false;
    pt_packet_.clear();
    // And so is the server idle timeout: `AT+CIPSTO` is absent from the v1.5.4
    // list of commands that write to flash, so a restart really does forget it
    // (GH #240, simplification 9c). Real hardware answering `+CIPSTO:180` on a
    // module that had been running for weeks is the evidence for that.
    server_timeout_ = DEFAULT_SERVER_TIMEOUT_S;

    // And so does the Wi-Fi configuration (GH #154), for the same reason: this
    // module has no flash, so nothing the guest set survives a restart. It also
    // keeps the fixed reply below HONEST — `WIFI CONNECTED` / `WIFI GOT IP` is
    // a lie if the module came back in SoftAP-only mode or still unjoined, and
    // a conditional reply would mean a guest could make `AT+RST` fall silent in
    // a state no evidenced client expects.
    cwmode_ = DEFAULT_CWMODE;
    joined_ = true;
    ssid_   = SSID;

    // `associated_` DELIBERATELY SURVIVES (GH #246). Everything reset above is
    // state the guest itself put there; the association is not — it is the
    // access point being reachable, which no command from this end restores.
    // Nor do the two URCs below change while it is false, and that too is a
    // decision: what a real module says on the wire at each edge of an outage
    // is unobserved (design doc §16.3), and a guest that waits for
    // `WIFI GOT IP` after a reset would hang for ever on an invented silence.

    // `ready` is on the never-emit list; the two WIFI URCs are what the
    // NextZXOS driver actually looks for after a reset.
    queue("\r\nOK\r\n\r\nWIFI CONNECTED\r\n\r\nWIFI GOT IP\r\n");
}

void AtEngine::cmd_cipstart(const std::string& args) {
    Connection& c = conn_[SINGLE_CID];

    // `|| c.connecting` is UNREACHABLE today and kept deliberately. Reaching
    // it needs a command dispatched while a connect is in flight, which
    // `receive()` prevents by deferring every byte, and which the replay loop
    // in `resolve_connect` prevents by stopping the moment `connecting` is set
    // again. Both guards are NON-LOCAL, so a reader of this function cannot
    // see them — and `open || connecting` is one coherent "the slot is busy"
    // predicate, which per-slot CIPSTART (issue #154) will need in full. The
    // contrast with the pacing reset deleted in `tick()` is deliberate: that
    // was a redundant STATE MUTATION, which can silently paper over a bug;
    // this is a redundant GUARD, which can only refuse something twice.
    if (c.open || c.connecting) {
        // Real firmware says `ALREADY CONNECTED`, which nothing parses.
        log_debug("AT+CIPSTART while a connection exists - answering ERROR");
        queue_error();
        return;
    }

    // NO STATION, NO CONNECTION (GH #154). This is what makes `AT+CWMODE=2`
    // and `AT+CWQAP` MODELLED rather than merely recorded: the mode reaches the
    // guest as a refusal here and as `STAIP,"0.0.0.0"` from `AT+CIFSR`, which
    // is what a real module does with no address. Real firmware says `no ip`;
    // that string is on the never-emit list (design doc §5.4) and `ERROR` is
    // the refusal every evidenced client already handles.
    //
    // IT KEYS OFF THE GUEST'S TWO GATES ONLY, NEVER THE HOST'S OUTAGE. A first
    // draft of this guard used `station_has_ip()`, which includes `associated_`,
    // and `ASSOC-13` caught it immediately: a host-scheduled outage must still
    // let new connections open, because GH #246 deliberately confined itself to
    // the address REPORT (design doc §16.3) and the user guide promises exactly
    // that in as many words. Widening it here would have invented outage
    // traffic behaviour that has never been measured — the one thing §16.3 says
    // not to do.
    if (!station_enabled_by_guest()) {
        log_debug("AT+CIPSTART with no station (mode {}, joined {}) - answering ERROR",
                  cwmode_, joined_);
        queue_error();
        return;
    }

    std::string rest = args;
    std::string proto;
    if (!take_quoted(rest, proto)) {
        log_debug("AT+CIPSTART has no quoted protocol - answering ERROR");
        queue_error();
        return;
    }
    Protocol protocol = Protocol::Tcp;
    if (ieq(proto, "TCP")) {
        protocol = Protocol::Tcp;
    } else if (ieq(proto, "UDP")) {
        protocol = Protocol::Udp;
    } else {
        // SSL/"UDPv6"/anything else: still no consumer, still refused.
        log_debug("AT+CIPSTART protocol \"{}\" unsupported - answering ERROR", escape(proto));
        queue_error();
        return;
    }

    std::string host;
    if (!take_quoted(rest, host) || host.empty()) {
        log_debug("AT+CIPSTART has no usable host - answering ERROR");
        queue_error();
        return;
    }

    std::uint32_t port = 0;
    if (!parse_uint(take_field(rest), 65535, port) || port == 0) {
        log_debug("AT+CIPSTART has no usable port - answering ERROR");
        queue_error();
        return;
    }

    // THE TRAILING ARGUMENTS ARE NOT THE SAME ARGUMENTS. For TCP the fourth
    // field is a KEEPALIVE that NXtel really does send
    // (`AT+CIPSTART="TCP","nx.nxtel.org",23280,7200`, esp.asm/NXterm.asm) and
    // that we accept and ignore. For UDP it is `<local port>`, optionally
    // followed by `<mode>` — a different meaning at the same position, which is
    // why this cannot be one shared "trailing number" parse.
    std::uint16_t local_port = 0;
    if (protocol == Protocol::Tcp) {
        if (!rest.empty()) {
            std::uint32_t keepalive = 0;
            if (!parse_uint(take_field(rest), 7200, keepalive) || !rest.empty()) {
                log_debug("AT+CIPSTART trailing arguments unparseable - answering ERROR");
                queue_error();
                return;
            }
        }
    } else if (!rest.empty()) {
        std::uint32_t lport = 0;
        if (!parse_uint(take_field(rest), 65535, lport)) {
            log_debug("AT+CIPSTART=\"UDP\" local port unparseable - answering ERROR");
            queue_error();
            return;
        }
        local_port = static_cast<std::uint16_t>(lport);
        if (!rest.empty()) {
            std::uint32_t mode = 0;
            if (!parse_uint(take_field(rest), 2, mode) || !rest.empty()) {
                log_debug("AT+CIPSTART=\"UDP\" mode unparseable - answering ERROR");
                queue_error();
                return;
            }
            if (mode != 0) {
                // Refused, not ignored — see simplification (4c). Modes 1 and 2
                // re-point the peer at whoever last sent us a datagram, which
                // this transport (a `connect()`ed socket, by design) cannot do
                // and which would need its own security decision about who is
                // allowed to become the peer.
                log_debug("AT+CIPSTART=\"UDP\" mode {} unsupported (peer is fixed) - "
                           "answering ERROR", mode);
                queue_error();
                return;
            }
        }
    }

    c.host       = host;
    c.port       = static_cast<std::uint16_t>(port);
    c.protocol   = protocol;
    c.local_port = local_port;

    if (!c.transport->begin_connect(c.host, c.port, protocol, local_port)) {
        log_warn("{} connection to {}:{} refused before it started",
                  protocol_text(protocol), c.host, c.port);
        queue_error();
        return;
    }
    // The reply is DEFERRED until poll() sees the transport settle. There is
    // no synchronous connect in the transport interface by design, and
    // answering OK before the socket is up would let the guest send into
    // nothing.
    c.connecting       = true;
    // Through `now()`, like every other wall-clock read here: one notion of
    // time, so a host (or a row) that supplies a clock supplies all of it.
    c.connect_deadline = now() + connect_timeout_;
    log_debug("AT+CIPSTART accepted: {} {}:{} (local port {}) on cid {} - reply deferred to "
              "poll() (deadline {} ms)",
               protocol_text(protocol), c.host, c.port, local_port, SINGLE_CID,
               connect_timeout_.count());
}

void AtEngine::cmd_cipsend(const std::string& args)   { begin_send(args, "AT+CIPSEND"); }
void AtEngine::cmd_cipsendex(const std::string& args) { begin_send(args, "AT+CIPSENDEX"); }

void AtEngine::begin_send(const std::string& args, const char* name) {
    // THE ARGUMENT LIST DEPENDS ON THE MODE, and it is read from the mode
    // rather than sniffed from the text: `AT+CIPSEND=<length>` under CIPMUX=0,
    // `AT+CIPSEND=<link ID>,<length>` under CIPMUX=1 (ESP-AT AT+CIPSEND).
    // Deciding by "does it contain a comma" would silently accept the wrong
    // form for the mode, and the failure would land as a payload length the
    // guest never meant.
    // GH #650: under `AT+CIPMODE=1` the data is sent with the bare `AT+CIPSEND`
    // and a length-counted send is refused (firmware: ERROR, with its own
    // `IPMODE=1` diagnostic line, which jnext does not emit).
    if (cipmode_) {
        log_debug("{} while AT+CIPMODE=1 - answering ERROR", name);
        queue_error();
        return;
    }
    std::string   rest = args;
    std::size_t   cid  = SINGLE_CID;
    if (cipmux_) {
        std::uint32_t id = 0;
        if (!parse_uint(take_field(rest), MAX_CONNECTIONS - 1, id)) {
            log_debug("{} link id \"{}\" out of range - answering ERROR", name, escape(args));
            queue_error();
            return;
        }
        cid = id;
    }

    if (!conn_[cid].open) {
        log_debug("{} on cid {} which is not open - answering ERROR", name, cid);
        queue_error();
        return;
    }

    std::uint32_t len = 0;
    if (!parse_uint(rest, MAX_SEND_LEN, len) || len == 0) {
        log_debug("{} length \"{}\" out of range - answering ERROR", name, escape(args));
        queue_error();
        return;
    }

    payload_cid_ = cid;
    payload_len_ = len;
    payload_.clear();
    payload_.reserve(len);
    mode_ = Mode::Payload;

    // THE prompt. Three parsers need these exact bytes and none of them has a
    // timeout; emitting anything else hangs the guest forever.
    queue("\r\nOK\r\n> ");
    log_debug("{}={} accepted - '>' prompt issued, awaiting {} payload byte(s)", name, len,
               len);
}

void AtEngine::cmd_cipsend_passthrough(const std::string&) {
    // Bare `AT+CIPSEND` is the entry to passthrough, and only that. The
    // preconditions are the firmware's (ESP-AT AT+CIPSEND, GH #650).
    if (!cipmode_ || cipmux_ || !conn_[SINGLE_CID].open) {
        log_debug("bare AT+CIPSEND needs AT+CIPMODE=1, CIPMUX=0 and an open link - "
                  "answering ERROR");
        queue_error();
        return;
    }
    mode_ = Mode::Passthrough;
    pt_packet_.clear();
    // NO trailing space after `>`, unlike the `AT+CIPSEND=<n>` prompt: the
    // byte after the prompt is passthrough DATA, and nbnget reads it as its
    // protocol version byte.
    queue("\r\nOK\r\n\r\n>");
    log_debug("AT+CIPSEND: entering passthrough on cid {}", SINGLE_CID);
}

void AtEngine::cmd_cipclose(const std::string&) {
    Connection& c = conn_[SINGLE_CID];
    if (!c.open && !c.connecting) {
        // nextsync loops AT+CIPCLOSE up to 10 times WHILE ERROR IS NOT SEEN,
        // so "nothing was open" must really answer ERROR or it spins.
        log_debug("AT+CIPCLOSE with nothing open - answering ERROR");
        queue_error();
        return;
    }
    log_info("{} connection to {}:{} closed by the guest (AT+CIPCLOSE)",
             protocol_text(c.protocol), c.host, c.port);
    close_connection(SINGLE_CID);
}

void AtEngine::cmd_cipclose_id(const std::string& args) {
    // THE ARGUMENT LIST IS READ FROM THE MODE, never sniffed from the text —
    // the rule `begin_send` already follows, and real firmware's too: the
    // parameter belongs to `CIPMUX=1` and a single-connection session has
    // nothing to name. The bare spelling is untouched by this and keeps
    // working in both modes, which is what nextsync — the one client that
    // loops `AT+CIPCLOSE` — depends on.
    if (!cipmux_) {
        log_debug("AT+CIPCLOSE=<id> needs AT+CIPMUX=1 first - answering ERROR");
        queue_error();
        return;
    }

    // Parsed against the WHOLE argument, so `AT+CIPCLOSE=`, `AT+CIPCLOSE=x`
    // and `AT+CIPCLOSE=1,1` are all `ERROR`: exactly one link id, or nothing.
    //
    // ID 5 IS REFUSED AS A DECISION, not as a side effect of the slot count
    // (GH #211). Real firmware reads 5 as "close every connection"; accepting
    // it here would promise a choice about connections the guest did not name —
    // which order the `CLOSED`s arrive in, and whether the outbound slot 0 is
    // among them — and that is the same promise `AT+CIPSERVER=0,<close_all>` is
    // refused for. The consumer asks for a per-connection close, so a
    // per-connection close is what exists.
    std::uint32_t id = 0;
    if (!parse_uint(args, MAX_CONNECTIONS - 1, id)) {
        log_debug("AT+CIPCLOSE link id \"{}\" out of range - answering ERROR", escape(args));
        queue_error();
        return;
    }

    const std::size_t cid = id;
    Connection&       c   = conn_[cid];
    if (!c.open && !c.connecting) {
        // Same answer the bare spelling gives for "nothing was open", and for
        // the same reason: a guest told `OK` here would believe it had freed a
        // slot that was never taken. A connection the PEER has already dropped
        // is in this state too — its `<id>,CLOSED` is already owed and will
        // arrive on its own.
        log_debug("AT+CIPCLOSE={} but that cid has no connection - answering ERROR", cid);
        queue_error();
        return;
    }
    log_info("{} connection to {}:{} closed by the guest (AT+CIPCLOSE={})",
             protocol_text(c.protocol), c.host, c.port, cid);
    close_connection(cid);
}

void AtEngine::close_connection(std::size_t cid) {
    Connection& c = conn_[cid];
    c.transport->close();
    c.open          = false;
    c.connecting    = false;
    c.close_pending = false;
    // Anything received but not yet framed dies with the connection. The guest
    // asked for the close, so this is not data lost behind its back — and it is
    // what the bare spelling has always done.
    c.clear_buffers();
    // A connection genuinely closed, so CLOSED is honest here — and NXtel's
    // 5-byte `OSED\r` window is what it looks for.
    //
    // THE FRAMING FOLLOWS THE CONNECTION, exactly as it does on the peer-close
    // path (`frame_ipd`). Before GH #210 this line was unconditionally
    // unmultiplexed and could not be anything else, because no connection could
    // be multiplexed; the new `CIPMUX=1` then outbound `AT+CIPSTART` path made
    // that reachable, and a session told `+IPD,0,<len>:` all along must not be
    // handed a bare `CLOSED` by the one path that forgot to ask. Neither
    // evidenced client can reach the multiplexed arm — both leave CIPMUX at 0 —
    // so this costs them nothing and closes a divergence rather than creating
    // one.
    // (No `c.multiplexed = false` here: `resolve_connect` sets it from `cipmux_`
    // every time a connection opens, so clearing it would be a redundant STATE
    // MUTATION — the class of thing that can paper over a bug rather than a
    // redundant guard, which can only refuse twice.)
    if (c.multiplexed)
        queue("\r\n" + std::to_string(cid) + ",CLOSED\r\n\r\nOK\r\n");
    else
        queue("\r\nCLOSED\r\n\r\nOK\r\n");
    // TOLD, THEREFORE FINISHED WITH — the same order `frame_ipd` uses on the
    // peer-close path, so a peer that reconnects at once cannot be handed the
    // id of a connection the guest has not yet heard the end of. A no-op on
    // slot 0, whose transport is borrowed and permanent.
    release_inbound(cid);
}

void AtEngine::cmd_cipmux(const std::string& args) {
    if (args != "0" && args != "1") {
        log_debug("AT+CIPMUX={} is not a mode (0 or 1) - answering ERROR", escape(args));
        queue_error();
        return;
    }
    const bool want = (args == "1");

    // A NO-OP IS ALWAYS ACCEPTED, and that is what keeps `AT+CIPMUX=0` — the
    // line NXtel sends at init and the one v1.0 always answered OK — behaving
    // exactly as it always did (simplification 8c). Only a real CHANGE is
    // subject to the guards below.
    if (want == cipmux_) {
        queue_ok();
        return;
    }

    // GH #650: passthrough is single-connection only, so a CHANGE to multiplexed
    // while `AT+CIPMODE=1` is refused (firmware: "IPMODE must be 0").
    if (want && cipmode_) {
        log_debug("AT+CIPMUX=1 while AT+CIPMODE=1 - answering ERROR");
        queue_error();
        return;
    }

    // Real firmware: "This mode can only be changed after all connections are
    // disconnected" (ESP-AT AT+CIPMUX). The hazard is concrete rather than
    // bureaucratic — the peer of a live connection was promised one `+IPD`
    // framing and has no way to renegotiate, and nextsync's reader would not
    // even fail cleanly on the other one (see `format_ipd_header`).
    for (std::size_t cid = 0; cid < MAX_CONNECTIONS; ++cid) {
        if (!conn_[cid].open && !conn_[cid].connecting) continue;
        log_debug("AT+CIPMUX={} while cid {} is live - answering ERROR", args, cid);
        queue_error();
        return;
    }
    // Real firmware, same command: to go back to single-connection mode "you
    // should delete the server first". A server is a promise of `<id>,CONNECT`
    // and `+IPD,<id>,…` to whoever connects next, so leaving it up under
    // CIPMUX=0 would mean framing the next client cannot have asked for.
    if (!want && listener_ && listener_->listening()) {
        log_debug("AT+CIPMUX=0 while the server is listening on port {} - answering ERROR",
                  listener_->port());
        queue_error();
        return;
    }

    cipmux_ = want;
    log_debug("AT+CIPMUX={} accepted - {} connection mode", args,
              cipmux_ ? "multiple" : "single");
    queue_ok();
}

void AtEngine::cmd_cipserver(const std::string& args) {
    // `<mode>` 0 = delete, 1 = create (ESP-AT AT+CIPSERVER). Only those two
    // exist, and the second takes a port.
    std::string   rest = args;
    std::uint32_t mode = 0;
    if (!parse_uint(take_field(rest), 1, mode)) {
        log_debug("AT+CIPSERVER mode \"{}\" is not 0 or 1 - answering ERROR", escape(args));
        queue_error();
        return;
    }

    if (mode == 0) {
        if (!rest.empty()) {
            // ESP-AT's `<close_all>` argument. Refused rather than ignored, for
            // the `AT+CIPMUX=1` reason: accepting it would promise a choice
            // about existing connections that this engine does not make.
            log_debug("AT+CIPSERVER=0 takes no further argument - answering ERROR");
            queue_error();
            return;
        }
        if (!listener_ || !listener_->listening()) {
            // ERROR, where real firmware says OK — simplification (8b). The one
            // evidenced sender of this line turns the server off at init and
            // has always received `ERROR` here (v1.0 had no such command at
            // all), so this is the spelling that changes nothing for it.
            log_debug("AT+CIPSERVER=0 with no server running - answering ERROR");
            queue_error();
            return;
        }
        const std::uint16_t was = listener_->port();
        listener_->close();
        // Established connections are deliberately left alone: the guest asked
        // to stop ACCEPTING, and dropping a live debug session because its
        // listener was retired would be a surprise nothing asked for.
        log_info("AT+CIPSERVER=0 - stopped listening on port {}", was);
        queue_ok();
        return;
    }

    // "A TCP/SSL server can only be created when multiple connections are
    // activated (AT+CIPMUX=1)" — ESP-AT, AT+CIPSERVER. Checked before the port
    // so that a guest which forgot the prerequisite is not also told its port
    // is wrong.
    if (!cipmux_) {
        log_debug("AT+CIPSERVER=1 needs AT+CIPMUX=1 first - answering ERROR");
        queue_error();
        return;
    }

    std::uint32_t port = 0;
    if (!parse_uint(take_field(rest), 65535, port) || port == 0 || !rest.empty()) {
        // Port 0 is refused although the platform layer accepts it: it means
        // "let the OS choose", and a guest that named no port has no way to be
        // told which one it got.
        log_debug("AT+CIPSERVER=1 has no usable port - answering ERROR");
        queue_error();
        return;
    }

    if (listener_ && listener_->listening()) {
        log_debug("AT+CIPSERVER=1 while already listening on port {} - answering ERROR",
                  listener_->port());
        queue_error();
        return;
    }
    if (!listener_) {
        // No server capability was built. Indistinguishable from a failed bind
        // on purpose — see the constructor's note.
        log_warn("AT+CIPSERVER=1,{} but this ESP has no listener - answering ERROR", port);
        queue_error();
        return;
    }

    if (!listener_->open(static_cast<std::uint16_t>(port))) {
        // NO FALL BACK OF ANY KIND, which is the whole of design doc §13.4's
        // consequence: not to another port, and above all not to a wider bind
        // address. The listener has already logged what went wrong.
        log_warn("AT+CIPSERVER=1,{} failed to bind ({}) - answering ERROR", port,
                 listener_->last_error());
        queue_error();
        return;
    }
    log_info("AT+CIPSERVER=1,{} - listening", listener_->port());
    queue_ok();
}

void AtEngine::cmd_cipsto(const std::string& args) {
    // A REAL MODULE REFUSES THE SETTING FORM WITH NO SERVER RUNNING (GH #249),
    // measured on the same Ai-Thinker ESP-01 that established the 180 s
    // default: freshly powered on, every one of 1800/900/240/180/60 answered
    // ERROR — 180 among them, so it is not a range problem — and the same
    // session answered OK once `AT+CIPMUX=1` + `AT+CIPSERVER=1,11000` had
    // brought a server up. The query form works in both states and is not
    // gated here.
    //
    // WHAT THE MEASUREMENT DOES NOT ISOLATE is whether `AT+CIPMUX=1` alone
    // would have sufficed: the two commands were issued together, so the
    // tested precondition is "a server is running". Gating on the listener is
    // therefore the narrower claim of the two available — it refuses
    // everything hardware was seen to refuse, and what it answers in the
    // CIPMUX-only state is a decision, not a reading: no probe visited it.
    // See simplification (9e).
    //
    // Ordered before the range parse, which is unobservable from the wire:
    // both arms answer ERROR and leave `server_timeout_` alone, so no claim is
    // being made about which one a real module checks first.
    if (!listener_ || !listener_->listening()) {
        log_debug("AT+CIPSTO=\"{}\" with no server running - answering ERROR",
                  escape(args));
        queue_error();
        return;
    }

    // "<time> TCP server timeout, range 0~7200 seconds" (ESP8266 AT
    // Instruction Set v1.5.4 §5.17). Parsed against the WHOLE argument, so
    // `AT+CIPSTO=`, `AT+CIPSTO=-1`, `AT+CIPSTO=10,20` and `AT+CIPSTO=7201` are
    // all ERROR: exactly one in-range number, or nothing. `parse_uint` refuses
    // a leading '-' as a non-digit, which is how a negative gets here.
    std::uint32_t seconds = 0;
    if (!parse_uint(args, MAX_SERVER_TIMEOUT_S, seconds)) {
        log_debug("AT+CIPSTO=\"{}\" is not 0..{} - answering ERROR", escape(args),
                  MAX_SERVER_TIMEOUT_S);
        queue_error();
        return;
    }
    server_timeout_ = seconds;
    // Applied LIVE rather than to the next connection: `enforce_server_timeout`
    // re-reads this on every pass, so a guest that raises the value while a
    // client is already connected extends THAT client.
    if (seconds == 0) {
        log_info("AT+CIPSTO=0 - inbound connections will never be timed out");
    } else {
        log_debug("AT+CIPSTO={} - an inbound client silent for that long is dropped", seconds);
    }
    queue_ok();
}

void AtEngine::cmd_cipsto_query(const std::string&) {
    // `+CIPSTO:<time>` then OK, matching what a real Ai-Thinker ESP-01 on
    // AT 1.2.0.0 / SDK 1.5.4.1 answers (measured 2026-08-08: `+CIPSTO:180`).
    queue("\r\n+CIPSTO:" + std::to_string(server_timeout_) + "\r\n\r\nOK\r\n");
}

void AtEngine::cmd_uart(const std::string& args) {
    std::string rest = args;
    std::uint32_t baud = 0;
    if (!parse_uint(take_field(rest), 5000000, baud) || baud == 0) {
        log_debug("AT+UART baud \"{}\" unparseable - answering ERROR", escape(args));
        queue_error();
        return;
    }
    requested_baud_ = baud;
    // Nothing to do beyond acknowledging: guest-bound pacing is read from the
    // channel's LIVE prescaler on every tick, so the guest reprogramming its
    // own side is all that is needed for the rate to follow. nextsync does not
    // even wait for this OK — it switches immediately and re-probes with the
    // empty line.
    log_debug("AT+UART baud set to {} - pacing follows the live prescaler", baud);
    queue_ok();
}

// ── Static diagnostics ────────────────────────────────────────────────
//
// Canned, constant replies whose only job is to keep NXtel's Network Settings
// screen from hanging (c31.asm:147-196). NXtel does not parse whole lines — it
// runs `strstr` for a short anchor and prints up to a terminator — so each
// reply below is shaped around the anchor it must contain. Every value is
// synthetic per the owner's SSID decision.

void AtEngine::cmd_gmr(const std::string&) {
    // Anchors: "T version:" (inside "AT version:") and "DK version:" (inside
    // "SDK version:"), each printed up to the following '(' ON THE SAME LINE.
    // The parenthesised text is therefore invisible to NXtel, which is where
    // the honest "this is not real firmware" marker goes.
    queue("\r\nAT version:1.7.4.0(jnext emulated ESP-01)\r\n"
          "SDK version:3.0.4(jnext emulated ESP-01)\r\n"
          "compile time:Jan  1 2026 00:00:00\r\n"
          "Bin version(Wroom 02):1.7.4\r\n\r\nOK\r\n");
}

void AtEngine::cmd_cwjap(const std::string&) {
    // Anchors: `CWJAP:"` for the SSID, then the first `","` for the AP MAC;
    // both printed up to the next '"'. NXtel's diagnostics screen matches those
    // fragments rather than whole lines, so the shape is load-bearing.
    //
    // `No AP` IS REACHABLE ONLY BY THE GUEST'S OWN HAND (GH #154). It answers
    // only when `joined_` is false, which nothing but `AT+CWQAP` and
    // `AT+CWMODE=2` clear — deliberately NOT when the HOST's scheduled outage
    // clears `associated_`. That keeps GH #246 exactly where §16.3 put it ("the
    // address report is the only thing that changes"), so every ASSOC row and
    // every pre-#154 session sees byte-identical output here. A guest that never
    // sends those two commands cannot tell this code from the code it replaced.
    if (!joined_ || cwmode_ == CWMODE_SOFTAP_ONLY) {
        queue("\r\nNo AP\r\n\r\nOK\r\n");
        return;
    }
    queue(std::string("\r\n+CWJAP:\"") + ssid_ + "\",\"" + AP_BSSID + "\"," +
          std::to_string(AP_CHANNEL) + "," + std::to_string(AP_RSSI) + "\r\n\r\nOK\r\n");
}

void AtEngine::cmd_cipsta(const std::string&) {
    // Anchors: `gateway:"` and `netmask:"`.
    queue(std::string("\r\n+CIPSTA:ip:\"") + sta_ip_ + "\"\r\n"
          "+CIPSTA:gateway:\"" + GATEWAY_IP + "\"\r\n"
          "+CIPSTA:netmask:\"" + NETMASK + "\"\r\n\r\nOK\r\n");
}

void AtEngine::cmd_cifsr(const std::string&) {
    // Anchors: `TAIP,"` and `TAMAC,"`.
    //
    // THE ONE REPLY THE ASSOCIATION STATE CHANGES (GH #246). Off its network
    // the module has no station address, and the all-zeros one is what it
    // reports — the line is still there, so a guest that polls this sees the
    // address go away rather than seeing its parse fail. The MAC is the
    // radio's own and is unaffected by whether it is joined to anything.
    queue(std::string("\r\n+CIFSR:STAIP,\"") + (station_has_ip() ? sta_ip_ : UNASSOCIATED_IP) +
          "\"\r\n"
          "+CIFSR:STAMAC,\"" + STA_MAC + "\"\r\n\r\nOK\r\n");
}

// ─── GH #154 — Wi-Fi configuration, and the query forms ───────────────
//
// WHY THIS GROUP EXISTS AT ALL, since none of it moves a byte of guest data:
// the ZX Spectrum Next's own shipped WiFi documentation
// (`tbblue/docs/extra-hw/wifi/WIFIand UARTReadME1st.txt:232-280`) walks a user
// through `AT+CWMODE?` → `AT+CWMODE=1` → `AT+CWLAP` → `AT+CWJAP="net","pass"`,
// and before this change jnext answered ERROR to the first line and to five of
// the first six. Everything that moved bytes worked; the entire radio
// configuration half did not exist. That is a user-visible defect against a
// shipped artifact, which is why these four rank above every other unbuilt
// command in the AT set.

void AtEngine::cmd_cwmode(const std::string& args) {
    std::uint32_t mode = 0;
    // 1 = station, 2 = SoftAP, 3 = both. `AT+CWMODE=?` lands here too and
    // fails this parse, which is the intended refusal of the test form.
    if (!parse_uint(args, 3, mode) || mode == 0) {
        log_debug("AT+CWMODE=\"{}\" is not a mode - answering ERROR", escape(args));
        queue_error();
        return;
    }
    cwmode_ = static_cast<int>(mode);
    // MODE 2 IS MODELLED, NOT REFUSED. SoftAP-only means there is no station,
    // and "no station" is a state this module already represents — so the mode
    // reaches the guest through `AT+CIFSR` reporting no address and
    // `AT+CIPSTART` failing, exactly as it would on hardware. Refusing the mode
    // instead would have been the easy choice and a worse one: it would make
    // jnext answer ERROR to a value the Next's own OTA instructions use
    // (`AT+CWMODE=3`, readme:553) and teach nothing about the mode.
    log_debug("AT+CWMODE={} - station {}", cwmode_,
              cwmode_ == CWMODE_SOFTAP_ONLY ? "disabled (SoftAP only)" : "enabled");
    queue_ok();
}

void AtEngine::cmd_cwmode_query(const std::string&) {
    queue("\r\n+CWMODE:" + std::to_string(cwmode_) + "\r\n\r\nOK\r\n");
}

void AtEngine::cmd_cwjap_set(const std::string& args) {
    std::string rest = args;
    std::string ssid;
    if (!take_quoted(rest, ssid) || ssid.empty()) {
        log_debug("AT+CWJAP=\"{}\" has no SSID - answering ERROR", escape(args));
        queue_error();
        return;
    }
    // BOTH ARGUMENTS ARE REQUIRED, because real firmware requires them:
    // `AT+CWJAP=<"ssid">,<"pwd">`. Accepting a one-argument join would be
    // leniency in the ONE direction an emulator must never be lenient — a
    // program that worked here would answer ERROR on a real ESP-01, and the
    // author would have no way to find out until the hardware told them. A
    // third argument (the optional `<"bssid">`) is legitimate and ignored.
    //
    // The password itself is accepted and DISCARDED. There is nothing to
    // authenticate against, and storing a credential the guest typed would be a
    // liability with no purpose — it can never be checked and must never be
    // reported back.
    std::string password;
    if (!take_quoted(rest, password)) {
        log_debug("AT+CWJAP=\"{}\" has no password - answering ERROR", escape(args));
        queue_error();
        return;
    }
    if (!join_accepted(ssid)) {   // always true today; see the doc comment
        log_debug("AT+CWJAP join to \"{}\" refused by policy", escape(ssid));
        queue_error();
        return;
    }
    ssid_   = ssid;
    joined_ = true;
    log_info("ESP joined \"{}\" (synthetic AP)", escape(ssid));
    // URCs BEFORE the OK, unlike `AT+RST` which acknowledges first. The
    // difference is real: `AT+RST`'s OK acks a reset that has not happened yet,
    // whereas this OK reports a join that HAS. Both orders are the firmware's.
    queue("\r\nWIFI CONNECTED\r\n\r\nWIFI GOT IP\r\n\r\nOK\r\n");
}

void AtEngine::cmd_cwlap(const std::string&) {
    // ONE ENTRY, AND IT IS THE MODULE'S OWN SYNTHETIC AP. Never a scan of the
    // host's radio: §8.3 forbids host network information reaching the guest,
    // and a real scan would put the user's neighbours' SSIDs inside the
    // emulated machine. One honest synthetic entry beats three invented ones.
    //
    // The channel, RSSI and BSSID are the SAME constants `AT+CWJAP?` answers,
    // so a guest that scans and then asks what it is joined to is not told two
    // different stories about one access point.
    queue(std::string("\r\n+CWLAP:(") + std::to_string(AP_ECN) + ",\"" + SSID + "\"," +
          std::to_string(AP_RSSI) + ",\"" + AP_BSSID + "\"," + std::to_string(AP_CHANNEL) +
          ")\r\n\r\nOK\r\n");
}

void AtEngine::cmd_cwqap(const std::string&) {
    joined_ = false;
    log_info("ESP left its access point (AT+CWQAP)");
    // `WIFI DISCONNECT` IS ON THE NEVER-EMIT LIST, AND THIS IS THE EXCEPTION.
    // That list (design doc §5.4) exists because `ESPATreadme.TXT:92` records
    // that an UNEXPECTED disconnect URC leaves the NextZXOS driver in an
    // unknown state. One the guest just asked for by sending `AT+CWQAP` is not
    // unexpected — the same reasoning that lets `AT+RST` drop every connection
    // without a `CLOSED`. Nothing else in the module emits it, and no path
    // reaches here except this command.
    queue("\r\nWIFI DISCONNECT\r\n\r\nOK\r\n");
}

void AtEngine::cmd_cipmux_query(const std::string&) {
    queue(std::string("\r\n+CIPMUX:") + (cipmux_ ? "1" : "0") + "\r\n\r\nOK\r\n");
}

void AtEngine::cmd_cipserver_query(const std::string&) {
    const bool up = listener_ && listener_->listening();
    // The port is reported only while a server is up, which is what the
    // documented `+CIPSERVER:<mode>[,<port>…]` optionality means. It is the
    // guest's own chosen port, so reporting it discloses nothing.
    queue(std::string("\r\n+CIPSERVER:") + (up ? "1," + std::to_string(listener_->port()) : "0") +
          "\r\n\r\nOK\r\n");
}

void AtEngine::cmd_cipmode(const std::string& args) {
    // Both modes are accepted (GH #650), with a link open or not, which is what
    // nbnget does (it sends `AT+CIPSTART`, then `AT+CIPMODE=1`). Consumers:
    // nbnget, wget, TerminexII. Mode 1 is single-connection only: it is
    // refused while `AT+CIPMUX=1` (firmware: "CIPMUX and CIPSERVER must be 0"),
    // and the reverse is checked in `cmd_cipmux`. Anything but 0 or 1 stays ERROR.
    std::uint32_t mode = 0;
    if (!parse_uint(args, 1, mode)) {
        log_debug("AT+CIPMODE=\"{}\" unparseable - answering ERROR", escape(args));
        queue_error();
        return;
    }
    if (mode == 1 && cipmux_) {
        log_debug("AT+CIPMODE=1 while CIPMUX=1 - answering ERROR");
        queue_error();
        return;
    }
    cipmode_ = (mode == 1);
    log_debug("AT+CIPMODE={}", mode);
    queue_ok();
}

void AtEngine::cmd_cipmode_query(const std::string&) {
    queue(std::string("\r\n+CIPMODE:") + (cipmode_ ? "1" : "0") + "\r\n\r\nOK\r\n");
}

// ─── AT+CIPDOMAIN (GH #154) ───────────────────────────────────────────
//
// DNS WITHOUT A CONNECTION. It is the SECOND command in this surface whose
// answer does not come from its own dispatch, and the first was `AT+CIPSTART`,
// so everything that one needed this one needs too: the reply is emitted from
// `poll()`, guest input is DEFERRED meanwhile so nothing is answered out of
// order, and a deadline bounds a resolver that never answers. Design-doc
// simplification (6) said "no other command can outlive its own dispatch, so
// none needs a deadline" — that sentence was true when it was written and this
// command is the exception it anticipated.
//
// THE REPLY BYTES ARE 1.x, NOT 2.x, and the difference is real: the NONOS AT
// instruction set §5.2.2 gives `+CIPDOMAIN:<IP address>` UNQUOTED, where
// ESP-AT v2.3.0.0 quotes it. jnext advertises AT 1.7.4.0 and ships
// `AT+CIPDNS_CUR?`, which does not exist in 2.x at all, so the unquoted form is
// the one that matches what this module claims to be.

void AtEngine::cmd_cipdomain(const std::string& args) {
    if (!resolver_) {
        // No resolver was supplied, so the module genuinely cannot do this —
        // the same shape as `AT+CIPSERVER` without a listener.
        log_debug("AT+CIPDOMAIN with no resolver wired - answering ERROR");
        queue_error();
        return;
    }
    if (domain_pending_) {
        // Unreachable while `receive()` defers every byte during a lookup, and
        // kept for the reason the matching guard in `cmd_cipstart` is kept: the
        // thing that makes it unreachable is NON-LOCAL, so a reader of this
        // function cannot see it, and a second lookup would silently discard
        // the first one's answer.
        log_debug("AT+CIPDOMAIN while a lookup is in flight - answering ERROR");
        queue_error();
        return;
    }

    // NO STATION, NO NAME SERVER. A real ESP8266 with no AP association has
    // nothing to send a DNS query to, so a lookup needs a station at least as
    // much as `AT+CIPSTART` does — and `AT+CIPSTART` has refused in this state
    // since GH #154's first increment (`station_enabled_by_guest`, CWM-07).
    // The first version of THIS command did not, and nothing caught it: every
    // other `DOM` row, all of `RSLV-*` and `RGATE-*`, and the functional row
    // all pass with the gap present, because not one of them turns the station
    // off before looking a name up. DOM-23/24 are the rows that do.
    //
    // THE PREDICATE IS THE GUEST'S TWO GATES ONLY, never `station_has_ip()`.
    // Including `associated_` would make a HOST-scheduled outage refuse
    // lookups, and GH #246 deliberately confined an outage to the address
    // REPORT — the user guide promises new connections still open during one,
    // ASSOC-13 and CWQ-08 pin it for connects, and DOM-25 now pins it here.
    if (!station_enabled_by_guest()) {
        log_debug("AT+CIPDOMAIN with no station (mode {}, joined {}) - answering ERROR",
                  cwmode_, joined_);
        queue_error();
        return;
    }

    std::string rest = args;
    std::string host;
    if (!take_quoted(rest, host) || host.empty()) {
        log_debug("AT+CIPDOMAIN=\"{}\" has no quoted name - answering ERROR", escape(args));
        queue_error();
        return;
    }
    // The documented bound, enforced BEFORE the name reaches the resolver.
    // `<domain name>: the domain name, length should be less than 64 bytes`
    // (NONOS AT instruction set §5.2.2). A guest-supplied string that leaves
    // the module is exactly where a length check belongs.
    if (host.size() >= MAX_DOMAIN_NAME) {
        log_debug("AT+CIPDOMAIN name is {} bytes, limit is {} - answering ERROR", host.size(),
                  MAX_DOMAIN_NAME - 1);
        queue_error();
        return;
    }
    if (!resolver_->begin(host)) {
        log_debug("AT+CIPDOMAIN resolver refused '{}' - answering ERROR", escape(host));
        queue_error();
        return;
    }

    domain_pending_  = true;
    domain_deadline_ = now() + connect_timeout_;
    // Nothing is queued here on purpose: the answer is not knowable yet, and
    // the guest is held at `receive()` until it is.
    log_debug("AT+CIPDOMAIN looking up '{}'", escape(host));
    refresh_tick_gate();
}

void AtEngine::service_domain_lookup() {
    if (!domain_pending_ || !resolver_) return;
    resolver_->poll();

    switch (resolver_->state()) {
        case ResolveState::Resolving:
            if (now() >= domain_deadline_) {
                // The same bound `AT+CIPSTART` has, for the same reason: a
                // guest busy-waiting on this reply with no timeout of its own
                // would otherwise wait for the OS resolver to give up (~127 s
                // on Linux), and NXtel-class clients do that under `di`.
                log_warn("AT+CIPDOMAIN lookup timed out after {} ms", connect_timeout_.count());
                resolver_->reset();
                finish_domain(false);
            }
            return;
        case ResolveState::Done:
            finish_domain(true);
            return;
        case ResolveState::Failed:
            log_debug("AT+CIPDOMAIN lookup failed: {}", resolver_->last_error());
            finish_domain(false);
            return;
        case ResolveState::Idle:
            // Only reachable if a host reset the resolver underneath us. Answer
            // rather than hang: an unanswered guest is the worse failure.
            finish_domain(false);
            return;
    }
}

void AtEngine::finish_domain(bool ok) {
    if (ok) {
        queue("\r\n+CIPDOMAIN:" + to_string(resolver_->address()) + "\r\n\r\nOK\r\n");
    } else {
        // `DNS Fail` then `ERROR`, the documented failure response (§5.2.2).
        // It is NOT on the never-emit list and it is SOLICITED — the guest
        // asked a question and this is the answer to it, not an unexpected URC.
        //
        // A POLICY REFUSAL ANSWERS IDENTICALLY, and that is a security
        // decision rather than laziness. If a refused address produced a
        // different reply, `AT+CIPDOMAIN` would become an oracle for "does this
        // name point at something the policy hides?" — which is precisely the
        // question `AddressPolicy` exists to refuse. The host operator still
        // learns which it was, from the `warn` line the resolver logs.
        queue("\r\nDNS Fail\r\n\r\nERROR\r\n");
    }
    domain_pending_ = false;
    resolver_->reset();
    // Let through whatever the guest typed while it waited.
    replay_deferred();
    refresh_tick_gate();
}

// ─── AT+PING (GH #154, owner decision on Q6) ──────────────────────────
//
// THE REPLY BYTES ARE 1.x, AND THEY ARE NOT WHAT 2.x USES. The NONOS AT
// instruction set §5.2.21 gives success as `+<time>` — a bare plus and the
// number — and failure as `+timeout`. ESP-AT v2.3.0.0 uses `+PING:<time>` and
// `+PING:TIMEOUT` instead. Q1 settled this module as 1.x, so the bare form is
// the right one; the `+PING:` spelling would be a 2.x reply on a module that
// advertises AT 1.7.4.0 and ships `AT+CIPDNS_CUR?`.
//
// It is the THIRD deferred command (after AT+CIPSTART and AT+CIPDOMAIN), so it
// carries the same three consequences: the reply comes from poll(), guest
// input is deferred meanwhile, and a deadline bounds it.

void AtEngine::cmd_ping(const std::string& args) {
    if (!pinger_) {
        log_debug("AT+PING with no pinger wired - answering ERROR");
        queue_error();
        return;
    }
    if (ping_pending_) {
        // Unreachable while `receive()` defers, kept for the reason the
        // matching guards in cmd_cipstart and cmd_cipdomain are kept: what
        // makes it unreachable is NON-LOCAL.
        log_debug("AT+PING while one is in flight - answering ERROR");
        queue_error();
        return;
    }
    // NO STATION, NO ECHO — the gate whose absence was the last review's
    // blocker on AT+CIPDOMAIN. A module with no AP association cannot send an
    // ICMP echo any more than it can open a socket, and `AT+CIPSTART` has
    // refused in this state since the first increment. The GUEST's two flags
    // only, never `station_has_ip()`: a HOST-scheduled outage must not refuse,
    // because GH #246 confined an outage to the address report.
    if (!station_enabled_by_guest()) {
        log_debug("AT+PING with no station (mode {}, joined {}) - answering ERROR", cwmode_,
                  joined_);
        queue_error();
        return;
    }

    std::string rest = args;
    std::string host;
    if (!take_quoted(rest, host) || host.empty()) {
        log_debug("AT+PING=\"{}\" has no quoted host - answering ERROR", escape(args));
        queue_error();
        return;
    }
    if (host.size() >= MAX_DOMAIN_NAME) {
        log_debug("AT+PING host is {} bytes, limit is {} - answering ERROR", host.size(),
                  MAX_DOMAIN_NAME - 1);
        queue_error();
        return;
    }
    if (!pinger_->begin(host)) {
        // Covers a hostile or implausible host: `plausible_ping_host` refuses a
        // leading `-` and anything outside the hostname alphabet, so a guest
        // cannot turn this into an option or a shell fragment.
        log_debug("AT+PING refused the host \"{}\" - answering ERROR", escape(host));
        queue_error();
        return;
    }

    ping_pending_  = true;
    ping_deadline_ = now() + connect_timeout_;
    log_debug("AT+PING pinging '{}'", escape(host));
    refresh_tick_gate();
}

void AtEngine::service_ping() {
    if (!ping_pending_ || !pinger_) return;
    pinger_->poll();
    switch (pinger_->state()) {
        case PingState::Pinging:
            if (now() >= ping_deadline_) {
                // The child has its own deadline, so this one only fires if the
                // tool itself wedged. Answering beats hanging a guest that
                // busy-waits with no timeout of its own.
                log_warn("AT+PING timed out after {} ms", connect_timeout_.count());
                pinger_->reset();
                finish_ping(false);
            }
            return;
        case PingState::Done:   finish_ping(true);  return;
        case PingState::Failed:
            log_debug("AT+PING failed: {}", pinger_->last_error());
            finish_ping(false);
            return;
        case PingState::Idle:   finish_ping(false); return;
    }
}

void AtEngine::finish_ping(bool ok) {
    if (ok) {
        // `+<time>` — bare plus, no label. See the note above.
        queue("\r\n+" + std::to_string(pinger_->rtt_ms()) + "\r\n\r\nOK\r\n");
    } else {
        // `+timeout` + `ERROR` (§5.2.21). Every failure answers this: an
        // unreachable host, a host the allowlist refused, and a machine with no
        // usable `ping` at all — the Flatpak runtime ships none, verified by
        // running it. A refusal that looked different from a timeout would be
        // an allowlist oracle, exactly as it would for AT+CIPDOMAIN.
        queue("\r\n+timeout\r\n\r\nERROR\r\n");
    }
    ping_pending_ = false;
    pinger_->reset();
    replay_deferred();
    refresh_tick_gate();
}

// ─── SNTP (GH #154, owner decision on Q7) ─────────────────────────────
//
// `AT+CIPSNTPCFG` / `AT+CIPSNTPTIME?` per the 1.x manual §5.2.28-29. The owner
// asked for a REAL query — "configuring the server and querying the real NTP
// server" — so `AT+CIPSNTPTIME?` sends an actual SNTP request rather than
// answering from a clock jnext already has.
//
// THAT DIVERGES FROM `--rtc`, DELIBERATELY. `--rtc` pins the emulated RTC so
// boot screenshots are deterministic; SNTP answers wall-clock regardless,
// because that is what a time server returns. The two clocks disagree on
// purpose. It is documented in design doc §21 and in the user guide, and no
// regression row screenshots an SNTP-derived date — which is the practical
// consequence and the reason to say it out loud rather than leave it to be
// found in a flaky screenshot.

void AtEngine::cmd_cipsntpcfg(const std::string& args) {
    std::string   rest = args;
    std::uint32_t enable = 0;
    if (!parse_uint(take_field(rest), 1, enable)) {
        log_debug("AT+CIPSNTPCFG enable \"{}\" unparseable - answering ERROR", escape(args));
        queue_error();
        return;
    }

    // `<timezone>` is optional in the grammar but REQUIRED when enabling —
    // "if SNTP is enabled, the <timezone> has to be set" (§5.2.28).
    int timezone = sntp_timezone_;
    if (!rest.empty() && rest.front() != '"') {
        const std::string tz_text = take_field(rest);
        // Signed, so `parse_uint` cannot do it: the range is [-11,13].
        char*             end = nullptr;
        const long        v   = std::strtol(tz_text.c_str(), &end, 10);
        if (tz_text.empty() || end == tz_text.c_str() || *end != '\0' || v < -11 || v > 13) {
            log_debug("AT+CIPSNTPCFG timezone \"{}\" out of range [-11,13] - answering ERROR",
                      escape(tz_text));
            queue_error();
            return;
        }
        timezone = static_cast<int>(v);
    } else if (enable) {
        log_debug("AT+CIPSNTPCFG=1 with no timezone - answering ERROR");
        queue_error();
        return;
    }

    // Up to three optional quoted servers. A malformed one is an ERROR rather
    // than a silently ignored argument: a guest that named a server and was not
    // told it was rejected would query a different one than it asked for.
    std::string servers[3];
    int         given = 0;
    while (!rest.empty() && given < 3) {
        std::string one;
        if (!take_quoted(rest, one) || one.empty() || !plausible_ping_host(one)) {
            log_debug("AT+CIPSNTPCFG server \"{}\" is not a usable host - answering ERROR",
                      escape(rest));
            queue_error();
            return;
        }
        servers[given++] = one;
    }
    if (!rest.empty()) {
        log_debug("AT+CIPSNTPCFG has trailing arguments - answering ERROR");
        queue_error();
        return;
    }

    sntp_enable_   = enable != 0;
    sntp_timezone_ = timezone;
    for (int i = 0; i < given; ++i) sntp_servers_[i] = servers[i];
    log_debug("AT+CIPSNTPCFG enable={} timezone={} server='{}'", sntp_enable_, sntp_timezone_,
              sntp_servers_[0]);
    queue_ok();
}

void AtEngine::cmd_cipsntpcfg_query(const std::string&) {
    // `+CIPSNTPCFG:<enable>,<timezone>,<server1>[,<server2>,<server3>]`
    std::string out = "\r\n+CIPSNTPCFG:" + std::string(sntp_enable_ ? "1" : "0") + "," +
                      std::to_string(sntp_timezone_);
    for (const std::string& sv : sntp_servers_) {
        if (!sv.empty()) out += ",\"" + sv + "\"";
    }
    queue(out + "\r\n\r\nOK\r\n");
}

void AtEngine::cmd_cipsntptime_query(const std::string&) {
    if (sntp_pending_) {
        log_debug("AT+CIPSNTPTIME? while a query is in flight - answering ERROR");
        queue_error();
        return;
    }
    // DISABLED, OR NO CLIENT WIRED: answer the epoch rather than ERROR. The
    // manual does not say what an unsynchronised module returns, so this is
    // INFERRED rather than cited — but it is how the command is used, a guest
    // polls it until the year looks sane, and a module that has never synced
    // genuinely has no time. `ERROR` would be a defensible alternative; the
    // epoch keeps a polling loop working, which `ERROR` would not.
    if (!sntp_enable_ || !sntp_ || !station_enabled_by_guest()) {
        queue("\r\n+CIPSNTPTIME:" + format_sntp_time(0, sntp_timezone_) + "\r\n\r\nOK\r\n");
        return;
    }
    if (!sntp_->begin(sntp_servers_[0])) {
        queue("\r\n+CIPSNTPTIME:" + format_sntp_time(0, sntp_timezone_) + "\r\n\r\nOK\r\n");
        return;
    }
    sntp_pending_  = true;
    sntp_deadline_ = now() + connect_timeout_;
    log_debug("AT+CIPSNTPTIME? querying '{}'", sntp_servers_[0]);
    refresh_tick_gate();
}

void AtEngine::service_sntp() {
    if (!sntp_pending_ || !sntp_) return;
    sntp_->poll();
    switch (sntp_->state()) {
        case SntpState::Querying:
            if (now() >= sntp_deadline_) {
                log_warn("AT+CIPSNTPTIME? timed out after {} ms", connect_timeout_.count());
                sntp_->reset();
                finish_sntp(false);
            }
            return;
        case SntpState::Done:   finish_sntp(true);  return;
        case SntpState::Failed:
            log_debug("AT+CIPSNTPTIME? failed: {}", sntp_->last_error());
            finish_sntp(false);
            return;
        case SntpState::Idle:   finish_sntp(false); return;
    }
}

void AtEngine::finish_sntp(bool ok) {
    // A FAILED QUERY ANSWERS THE EPOCH, NOT AN ERROR — the same reasoning as
    // the disabled case above, and the same consequence: a guest polling for a
    // sane year keeps polling. It also means a server refused by the allowlist
    // or the address policy is indistinguishable from one that did not answer,
    // which is the anti-oracle shape the rest of this surface already has.
    const std::int64_t when = ok ? sntp_->unix_time() : 0;
    queue("\r\n+CIPSNTPTIME:" + format_sntp_time(when, sntp_timezone_) + "\r\n\r\nOK\r\n");
    sntp_pending_ = false;
    sntp_->reset();
    replay_deferred();
    refresh_tick_gate();
}

void AtEngine::cmd_cipstatus(const std::string&) {
    // `STATUS:<stat>` then one `+CIPSTATUS:` line per live link.
    //
    // WHY THIS IS HERE AT ALL: it is the missing half of a pair. GH #211 added
    // `AT+CIPCLOSE=<id>` precisely so a wedged peer could be named and dropped,
    // and its own failure story is four wedged peers exhausting the four
    // inbound slots "with nothing the guest can say about it". A command to
    // close link <id> with no command to ask which <id>s exist is incomplete.
    //
    // Design-doc §14.6 declined it partly because adding it "would mean
    // inventing a status format nothing parses". That reason was wrong: the
    // format below is the documented one, not an invention.
    std::size_t live = 0;
    for (std::size_t cid = 0; cid < MAX_CONNECTIONS; ++cid)
        if (conn_[cid].open) ++live;

    // 2 = got IP, 3 = connected, 5 = not connected to an AP. 4 ("disconnected")
    // is deliberately never emitted: it means "a connection existed and has
    // gone", which this module does not track once a slot is released, and
    // guessing between 2 and 4 would be a claim rather than a reading.
    const int stat = !station_has_ip() ? 5 : (live > 0 ? 3 : 2);
    std::string out = "\r\nSTATUS:" + std::to_string(stat) + "\r\n";

    for (std::size_t cid = 0; cid < MAX_CONNECTIONS; ++cid) {
        const Connection& c = conn_[cid];
        if (!c.open) continue;
        // The PEER'S RESOLVED ADDRESS, which is what the documented
        // `<"remote IP">` field means — not the name the guest typed. It is not
        // a host disclosure either: it is the host the guest itself named, or
        // the peer that dialled in.
        //
        // No "if it looks unset, substitute the hostname" fallback. An earlier
        // draft had one; mutation testing showed no path reaches it (every open
        // slot has a transport, and a transport with an open connection has an
        // address), and a fallback that turns a known-unknown into an EMPTY
        // string for an inbound link — which carries no hostname at all — would
        // be worse than reporting the address the transport actually has.
        const std::string remote = to_string(c.transport->peer_address());
        // <local port>: 0 for an outbound link. A real module reports its own
        // ephemeral port; jnext's would be a HOST socket's port, and putting a
        // host detail inside the guest buys nothing the guest does not know.
        // An inbound link reports the listener's port, which the guest chose.
        const unsigned lport =
            (cid == SINGLE_CID || !listener_) ? 0u : static_cast<unsigned>(listener_->port());
        // <tetype>: 0 = this module is the client, 1 = it is the server. Slot 0
        // is the only slot an `AT+CIPSTART` can use and no listener ever
        // accepts into it (design doc §13.7a), so the split is exactly by id.
        const int tetype = (cid == SINGLE_CID) ? 0 : 1;
        out += "+CIPSTATUS:" + std::to_string(cid) + ",\"" + protocol_text(c.protocol) + "\",\"" +
               remote + "\"," + std::to_string(c.port) + "," + std::to_string(lport) + "," +
               std::to_string(tetype) + "\r\n";
    }
    out += "\r\nOK\r\n";
    queue(out);
}

void AtEngine::queue_uart_query(const char* prefix) {
    // The baud the guest last asked for, or the power-on default if it never
    // did. jnext's actual pacing comes from the channel's LIVE prescaler rather
    // than from this number (design doc §6.1), so this reports what the MODULE
    // was told — which is what the command asks.
    const std::uint32_t baud = requested_baud_ ? requested_baud_ : DEFAULT_UART_BAUD;
    queue(std::string("\r\n") + prefix + ":" + std::to_string(baud) + "," +
          std::to_string(uart_databits_) + "," + std::to_string(uart_stopbits_) + "," +
          std::to_string(uart_parity_) + "," + std::to_string(uart_flow_) + "\r\n\r\nOK\r\n");
}

// Three spellings, three replies. The prefix has to echo the command that was
// asked, so the name cannot be recovered inside one shared handler — the
// dispatch table hands a handler its ARGUMENTS, never its own name.
void AtEngine::cmd_uart_query_cur(const std::string&) { queue_uart_query("+UART_CUR"); }
void AtEngine::cmd_uart_query_def(const std::string&) { queue_uart_query("+UART_DEF"); }
void AtEngine::cmd_uart_query(const std::string&)     { queue_uart_query("+UART"); }

void AtEngine::cmd_cipdns(const std::string&) {
    // Anchor: `+CIPDNS_CUR:` (and LF + the same for the second server), each
    // printed up to a CR.
    queue(std::string("\r\n+CIPDNS_CUR:") + DNS1 + "\r\n+CIPDNS_CUR:" + DNS2 + "\r\n\r\nOK\r\n");
}

// ─── Engine -> guest ──────────────────────────────────────────────────

void AtEngine::queue(const char* text) {
    queue_raw(reinterpret_cast<const std::uint8_t*>(text), std::char_traits<char>::length(text));
}

void AtEngine::queue(const std::string& text) {
    queue_raw(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
}

void AtEngine::queue_raw(const std::uint8_t* data, std::size_t len) {
    if (len == 0) return;
    log_debug("AT -> \"{}\"", escape(data, len));
    wire_.push(data, len);
    refresh_tick_gate();
}

std::size_t AtEngine::format_ipd_header(char* out, std::size_t cap, std::size_t cid,
                                        bool multiplexed, std::size_t len) {
    const int n = multiplexed
                      ? std::snprintf(out, cap, "\r\n+IPD,%u,%u:",
                                      static_cast<unsigned>(cid), static_cast<unsigned>(len))
                      : std::snprintf(out, cap, "\r\n+IPD,%u:",
                                      static_cast<unsigned>(len));
    return static_cast<std::size_t>(n);
}

void AtEngine::GuestWire::push(const std::uint8_t* data, std::size_t len) {
    if (len == 0) return;
    std::lock_guard<std::mutex> lock(m_);
    q_.insert(q_.end(), data, data + len);
    ++commits_;
}

bool AtEngine::GuestWire::empty() const {
    std::lock_guard<std::mutex> lock(m_);
    return q_.empty();
}

std::size_t AtEngine::GuestWire::size() const {
    std::lock_guard<std::mutex> lock(m_);
    return q_.size();
}

std::uint64_t AtEngine::GuestWire::commits() const {
    std::lock_guard<std::mutex> lock(m_);
    return commits_;
}

bool AtEngine::GuestWire::release(std::uint32_t elapsed, std::uint32_t ticks_per_byte,
                                  const ByteSink& sink) {
    std::uint8_t chunk[64];
    bool         drained = false;
    bool         first   = true;
    std::size_t  released = 0;
    for (;;) {
        std::size_t n = 0;
        bool        emptied = false;
        {
            std::lock_guard<std::mutex> lock(m_);
            if (first) {
                // Idle: return WITHOUT banking. Ticks are added only here, and
                // only while there is something to send, which is what stops a
                // long quiet period from accumulating credit and then releasing
                // a burst at unbounded speed the instant data appears — the FIFO
                // overrun this pacing exists to prevent.
                if (q_.empty()) return false;
                accum_ += elapsed;
                first = false;
            }
            while (n < sizeof(chunk) && !q_.empty() && accum_ >= ticks_per_byte) {
                accum_ -= ticks_per_byte;
                digest_feed(g_dg_esp_out, "esp-out", q_.front());
                chunk[n++] = q_.front();
                q_.pop_front();
            }
            if (q_.empty()) {
                // THE reset that matters: without it the sub-byte remainder
                // survives into the next burst and the first byte of the next
                // reply can leave up to a whole byte-time early.
                accum_ = 0;
                digest_exact(g_dg_esp_out, "esp-out-drained", 0);
                emptied = true;
            }
        }
        // OUTSIDE the wire lock: the sink is the host's code (it writes the RX
        // FIFO), and the producer must never wait for it.
        if (sink) for (std::size_t i = 0; i < n; ++i) sink(chunk[i]);
        released += n;
        if (emptied) { drained = true; break; }
        if (n < sizeof(chunk)) break;   // out of credit
    }
    if (released != 0) {
        log_trace("paced {} byte(s) to the guest at {} ticks/byte", released, ticks_per_byte);
    }
    return drained;
}

// ─── Wall-clock half ──────────────────────────────────────────────────

void AtEngine::poll() {
    // Splitting this loop in two changes NOTHING for v1.0: only `SINGLE_CID`
    // is ever given a transport, so "poll every slot, then service every slot"
    // and the old "poll and service each slot in turn" execute the identical
    // sequence of calls. When CIPMUX (issue #154) populates more slots they
    // will differ in interleaving only — every slot is still polled before it
    // is serviced, which is the ordering that matters.
    advance_transports();
    service_transports();
    // AFTER the transports, deliberately. A `+IPD` that arrived on this same
    // pass belongs to a connection the guest opened earlier, and framing it
    // first keeps the stream in the order the guest's own commands created.
    service_domain_lookup();
    service_ping();
    service_sntp();
}

void AtEngine::advance_transports() {
    for (std::size_t cid = 0; cid < MAX_CONNECTIONS; ++cid) {
        Connection& c = conn_[cid];
        if (!c.transport) continue;  // a slot no connection has been put in
        // Nothing here reads or writes engine state, which is what lets a
        // threaded host run it outside its own lock — see the header.
        c.transport->poll();
    }
    // The listener belongs on this side of the split for the same reason and by
    // the same rule: its `poll()` is the accept SYSCALL and touches no engine
    // state, while `accept()` — which puts a connection in a slot — is engine
    // work and runs below, under the lock.
    if (listener_) listener_->poll();
}

void AtEngine::service_transports() {
    // FIRST, so a connection accepted this pass is drained and framed in this
    // pass too. It also fixes the order of the two things the guest hears about
    // a new peer: `<id>,CONNECT` is queued here, which makes the wire non-quiet,
    // so the peer's first `+IPD` can only be framed after it.
    accept_connections();

    for (std::size_t cid = 0; cid < MAX_CONNECTIONS; ++cid) {
        Connection& c = conn_[cid];
        if (!c.transport) continue;
        resolve_connect(cid);
        flush_outbound(cid);
        drain_socket(cid);
        note_peer_close(cid);
    }
    // AFTER `drain_socket`, so a client that spoke on this very pass has
    // re-armed its timer before it is judged, and BEFORE `frame_ipd`, so the
    // `[<id>,]CLOSED` a timeout owes is emitted on the same pass a peer close
    // would have been (GH #240).
    enforce_server_timeout();
    frame_ipd();
    refresh_tick_gate();
}

void AtEngine::accept_connections() {
    if (!listener_) return;

    while (std::unique_ptr<EspTransport> adopted = listener_->accept()) {
        std::size_t cid = MAX_CONNECTIONS;
        // Starting at FIRST_INBOUND_CID is REDUNDANT with the null test below
        // and is kept deliberately: slot 0 always holds the borrowed transport,
        // so a scan from 0 would skip it anyway and no mutation of this bound
        // can be made to fail. It is written out because the reason slot 0 is
        // never a candidate (simplification 8a) is a decision, not a
        // coincidence of another invariant — and a future change that ever
        // leaves slot 0 transport-less must not silently start handing it out.
        for (std::size_t i = FIRST_INBOUND_CID; i < MAX_CONNECTIONS; ++i) {
            if (!conn_[i].transport) {
                cid = i;
                break;
            }
        }
        if (cid == MAX_CONNECTIONS) {
            // Every inbound slot is taken. Closing at once is the honest
            // answer: the peer learns immediately that it has nowhere to go,
            // which is better than a connection that is open on its side and
            // invisible on ours. Real firmware refuses past its own ceiling
            // too; ours is one lower because slot 0 is reserved
            // (simplification 8a).
            log_warn("inbound connection dropped - all {} inbound slots are in use",
                     MAX_CONNECTIONS - FIRST_INBOUND_CID);
            adopted->close();
            continue;
        }

        Connection& c = conn_[cid];
        c.transport   = TransportPtr(adopted.release(), TransportOwnership{/*owned=*/true});
        c.open        = true;
        c.connecting  = false;
        c.close_pending = false;
        c.protocol    = Protocol::Tcp;  // no listener speaks anything else
        c.local_port  = 0;
        c.clear_buffers();
        // An inbound connection exists only because the guest asked for a
        // server, and a server needs CIPMUX=1, so this is always true here. It
        // is read rather than assumed because it is the value that decides the
        // wire format for the life of the connection.
        c.multiplexed = cipmux_;
        c.host        = to_string(c.transport->peer_address());
        c.port        = 0;  // the peer's ephemeral port is of no use to the guest
        // `AT+CIPSTO` starts counting HERE, not at the client's first byte: the
        // measured hardware case is a client that connects, completes one
        // exchange and then says nothing, and one that says nothing at all must
        // not be immortal for want of a starting point (GH #240).
        c.last_client_data = now();

        log_info("inbound connection from {} accepted as cid {}", c.host, cid);
        // `[<conn_id>,]CONNECT` — "A network connection of which ID is
        // <conn_id> is established" (ESP-AT, AT Messages table). The bracketed
        // id is present exactly when the session is multiplexed, which an
        // inbound connection always is.
        queue("\r\n" + std::to_string(cid) + ",CONNECT\r\n");
    }
}

void AtEngine::release_inbound(std::size_t cid) {
    if (cid < FIRST_INBOUND_CID) return;  // slot 0's transport is borrowed
    // Frees the accepted transport (and with it the socket) via the deleter,
    // and returns the slot to the pool: a null `transport` is exactly what
    // `accept_connections` looks for.
    conn_[cid].transport.reset();
}

void AtEngine::resolve_connect(std::size_t cid) {
    Connection& c = conn_[cid];
    if (!c.connecting) return;

    switch (c.transport->state()) {
        case TransportState::Resolving:
        case TransportState::Connecting:
            if (now() < c.connect_deadline) {
                return;  // still in flight; keep deferring guest input
            }
            // DEADLINE BLOWN. Without this the answer comes only when the OS
            // abandons the handshake — ~127 s on Linux for a host that
            // silently black-holes SYN — and NXtel's post-`Connect` wait
            // (esp.asm:39-40) has no timeout and runs under `di`, so the guest
            // does not slow down, it FREEZES. Answering ERROR is AT-protocol
            // behaviour and belongs here, not in the transport: the transport
            // has no idea a guest is blocked on a reply.
            log_warn("connection to {}:{} timed out after {} ms - answering ERROR", c.host,
                      c.port, connect_timeout_.count());
            c.connecting = false;
            c.open       = false;
            c.transport->close();  // slot returns to Idle/Closed and is reusable
            queue_error();
            break;
        case TransportState::Connected:
            c.connecting = false;
            c.open       = true;
            // The framing this connection will use for the rest of its life,
            // fixed here because this is the moment the peer exists. An
            // outbound connection made by a CIPMUX=0 session therefore keeps
            // the unmultiplexed `+IPD` whatever happens later — which is the
            // property nextsync's reader depends on.
            c.multiplexed = cipmux_;
            log_info("{} connection to {}:{} opened ({})", protocol_text(c.protocol), c.host,
                      c.port, to_string(c.transport->peer_address()));
            if (c.protocol == Protocol::Udp) {
                // Real firmware answers `CONNECT` then `OK` for BOTH protocols.
                // TCP's bare `OK` is pre-existing v1.0 behaviour that this
                // change deliberately does not touch — see simplification (4b)
                // for why, and for what would have to be gathered to change it.
                // For UDP it is required: newt's `net_connect_udp` reads ONE
                // line and returns false unless it starts with `CONNECT`.
                //
                // NO LEADING CRLF BEFORE `CONNECT`, unlike every other reply
                // here, and the exception is the firmware's rather than ours.
                // `CONNECT` is a STATUS line printed before the result code,
                // not a result code; the CRLF that renders as the blank line
                // between them belongs to the `\r\nOK\r\n` that follows. That
                // is what makes the familiar transcript
                //     AT+CIPSTART=…
                //     CONNECT
                //
                //     OK
                // come out with the blank line AFTER `CONNECT` and not before.
                // Getting this wrong is not cosmetic: newt reads exactly ONE
                // line and compares it, so a leading CRLF hands it an empty
                // line, `net_connect_udp` returns false and the tool gives up
                // without sending anything. Found by running the real dot
                // command against a real NTP server, not by reading the code.
                queue("CONNECT\r\n\r\nOK\r\n");
            } else {
                queue_ok();
            }
            break;
        default:
            // Failed, Closed or a transport that never left Idle. `FAIL` is
            // not emitted (see header simplification 4) and no CLOSED either,
            // because no connection was ever established.
            c.connecting = false;
            c.open       = false;
            log_warn("connection to {}:{} failed: {}", c.host, c.port,
                      c.transport->last_error().empty() ? "refused" : c.transport->last_error());
            c.transport->close();
            queue_error();
            break;
    }

    replay_deferred();
}

void AtEngine::replay_deferred() {
    // Replay anything the guest typed while an answer was outstanding, in
    // order. The loop re-checks BOTH gates on every byte because a deferred
    // line may itself be another AT+CIPSTART or another AT+CIPDOMAIN — and if
    // it is, everything after it must go back to waiting rather than being
    // dispatched against a half-finished transaction.
    while (!deferred_.empty() && !conn_[SINGLE_CID].connecting && !domain_pending_ &&
           !ping_pending_ && !sntp_pending_) {
        const std::uint8_t b = deferred_.front();
        deferred_.pop_front();
        feed(b);
    }
}

void AtEngine::flush_outbound(std::size_t cid) {
    Connection& c = conn_[cid];
    if (!c.open) return;

    if (c.protocol == Protocol::Udp) {
        // ALL-OR-NOTHING, one datagram per send, oldest first. A short return
        // cannot happen on a datagram socket (`EspTransport::send`), so the
        // only two outcomes are "gone" and "the buffer was full, try next
        // poll" — and re-offering a remainder would put a truncated second
        // datagram on the wire, which is why there is no partial-pop branch
        // here at all.
        while (!c.tx_datagrams.empty()) {
            const std::vector<std::uint8_t>& dg = c.tx_datagrams.front();
            const std::size_t sent = c.transport->send(dg.data(), dg.size());
            if (sent == 0) {
                log_trace("peer send buffer full on cid {}, {} datagram(s) still queued", cid,
                          c.tx_datagrams.size());
                return;
            }
            log_debug("sent a {}-byte datagram to the peer on cid {}, {} still queued",
                      dg.size(), cid, c.tx_datagrams.size() - 1);
            c.tx_datagrams.pop_front();
        }
        return;
    }

    if (c.tx.empty()) return;

    // Copy to a contiguous staging buffer: the transport takes a pointer and
    // a length, and a deque is not contiguous.
    std::vector<std::uint8_t> staged(c.tx.begin(), c.tx.end());
    const std::size_t sent = c.transport->send(staged.data(), staged.size());
    for (std::size_t i = 0; i < sent; ++i) c.tx.pop_front();

    if (sent != 0) {
        log_debug("flushed {}/{} byte(s) to the peer on cid {}, {} still queued", sent,
                   staged.size(), cid, c.tx.size());
    } else if (!c.tx.empty()) {
        log_trace("peer send buffer full on cid {}, {} byte(s) still queued", cid, c.tx.size());
    }
}

void AtEngine::drain_socket(std::size_t cid) {
    Connection& c = conn_[cid];
    if (!c.open) return;

    if (c.protocol == Protocol::Udp) {
        // One `recv` is at most one datagram, and the buffer must be able to
        // hold the whole of it — see MAX_DATAGRAM. A datagram is stored as a
        // unit so that `frame_ipd` can emit exactly one `+IPD` for it.
        std::uint8_t buf[MAX_DATAGRAM];
        std::size_t  count = 0;
        for (int i = 0; i < RECV_MAX_ITER; ++i) {
            const std::size_t n = c.transport->recv(buf, sizeof(buf));
            if (n == 0) break;
            c.rx_datagrams.emplace_back(buf, buf + n);
            ++count;
            if (c.transport->state() != TransportState::Connected) break;
        }
        if (count != 0) {
            // The client spoke, so `AT+CIPSTO`'s silence window restarts — see
            // the note on the byte path below.
            c.last_client_data = now();
            log_debug("buffered {} datagram(s) from the peer on cid {} ({} awaiting +IPD "
                      "framing)", count, cid, c.rx_datagrams.size());
        }
        return;
    }

    std::uint8_t buf[RECV_CHUNK];
    std::size_t  total = 0;
    for (int i = 0; i < RECV_MAX_ITER; ++i) {
        const std::size_t n = c.transport->recv(buf, sizeof(buf));
        if (n == 0) break;
        for (std::size_t j = 0; j < n; ++j) {
            digest_feed(g_dg_sock_in, "sock-in", buf[j]);
            c.rx.push_back(buf[j]);
        }
        total += n;
        if (c.transport->state() != TransportState::Connected) break;
    }
    if (total != 0) digest_exact(g_dg_sock_in, "sock-in");
    if (total != 0) {
        // THE ONE PLACE `AT+CIPSTO`'s TIMER IS RE-ARMED (GH #240). Bytes from
        // the CLIENT, and nothing else: `flush_outbound` deliberately does not
        // touch this, because whether server-initiated traffic restarts the
        // timer is exactly what v1.5.4 does not say and what simplification
        // (9a) refuses to invent. What the requirement DOES say is that a
        // client which has sent nothing is the one that gets dropped, so this
        // is the direction that counts.
        c.last_client_data = now();
        log_debug("buffered {} byte(s) from the peer on cid {} ({} awaiting +IPD framing)",
                   total, cid, c.rx.size());
    }
}

void AtEngine::note_peer_close(std::size_t cid) {
    Connection& c = conn_[cid];
    if (!c.open) return;
    if (c.transport->state() == TransportState::Connected) return;

    // UDP HAS NO ORDERLY CLOSE, so this path is reached for a datagram
    // connection only on a genuine socket ERROR — most often an ICMP port
    // unreachable, which Linux reports as ECONNREFUSED on the next call
    // against a `connect()`ed UDP socket. That really is "the peer is not
    // there", so it is reported exactly as a TCP failure is rather than being
    // swallowed: a guest waiting for an answer that can never come is worse
    // off than one told the connection is gone.
    log_info("{} connection to {}:{} closed by the peer", protocol_text(c.protocol), c.host,
             c.port);
    c.open = false;
    c.tx.clear();
    c.tx_datagrams.clear();
    // The CLOSED notification waits until everything already received has been
    // framed and drained — telling the guest the connection is gone while its
    // last bytes are still queued would lose them.
    c.close_pending = true;
}

void AtEngine::enforce_server_timeout() {
    // "If AT+CIPSTO=0, it will never timeout" (v1.5.4 §5.17). Tested first so
    // that the disabled case costs one compare and no clock read.
    if (server_timeout_ == 0) return;

    const std::chrono::seconds                  window(server_timeout_);
    const std::chrono::steady_clock::time_point t = now();

    // INBOUND SLOTS ONLY. This is the TCP *server* timeout, and slot 0 is the
    // guest's own outbound connection, which no server ever accepted into
    // (simplification 8a/9b). A silent outbound peer stays connected, exactly
    // as it did before this existed.
    for (std::size_t cid = FIRST_INBOUND_CID; cid < MAX_CONNECTIONS; ++cid) {
        Connection& c = conn_[cid];
        if (!c.transport || !c.open) continue;
        if (t - c.last_client_data < window) continue;

        log_info("inbound connection {} on cid {} idle for {} s - closing it (AT+CIPSTO)",
                 c.host, cid, server_timeout_);
        // MODELLED AS A PEER CLOSE, deliberately. The module hangs up, but the
        // guest did not ask it to, so this is a URC and not a command reply —
        // no `OK` follows it — and `close_pending` gives it the same deferral a
        // peer close gets: whatever the client already sent is framed first.
        // That the guest sees `[<id>,]CLOSED` at all is INFERRED for this
        // firmware (simplification 9d), not observed.
        c.transport->close();
        c.open = false;
        c.tx.clear();
        c.tx_datagrams.clear();
        c.close_pending = true;
    }
}

// ─── Emulated-time half ───────────────────────────────────────────────

bool AtEngine::command_line_in_flight() const {
    if (line_.empty()) return false;
    // Every entry in `kCommands` begins "AT" (`AT`, `ATE0`, `AT+…`), so the
    // partial line is a command in the making only while it is still consistent
    // with that. A single 'A' counts: the guest may be one byte into `AT`.
    static const char kStart[] = "AT";
    for (std::size_t i = 0; i < 2 && i < line_.size(); ++i) {
        if (std::toupper(static_cast<unsigned char>(line_[i])) != kStart[i]) return false;
    }
    return true;
}

bool AtEngine::wire_is_quiet() const {
    return wire_.empty() && mode_ == Mode::Command && !conn_[SINGLE_CID].connecting &&
           !command_line_in_flight();
}

void AtEngine::frame_passthrough() {
    if (!wire_.empty()) return;
    Connection& c = conn_[SINGLE_CID];
    // RAW, no `+IPD` header (firmware). One datagram or one capped chunk per
    // quiet moment, like the framed path, so the wire stays one message deep.
    if (!c.rx_datagrams.empty()) {
        const std::vector<std::uint8_t> dg = std::move(c.rx_datagrams.front());
        c.rx_datagrams.pop_front();
        wire_.push(dg.data(), dg.size());
        refresh_tick_gate();
        return;
    }
    if (c.rx.empty()) return;   // a pending CLOSED waits for `+++` (GH #650, D3)
    const std::size_t        n = std::min(c.rx.size(), MAX_IPD_CHUNK);
    std::vector<std::uint8_t> raw(c.rx.begin(), c.rx.begin() + static_cast<std::ptrdiff_t>(n));
    c.rx.erase(c.rx.begin(), c.rx.begin() + static_cast<std::ptrdiff_t>(n));
    wire_.push(raw.data(), raw.size());
    refresh_tick_gate();
}

void AtEngine::frame_ipd() {
    if (mode_ == Mode::Passthrough) {
        frame_passthrough();
        return;
    }
    if (!wire_is_quiet()) return;

    for (std::size_t cid = 0; cid < MAX_CONNECTIONS; ++cid) {
        Connection& c = conn_[cid];

        if (!c.rx_datagrams.empty()) {
            // ONE DATAGRAM, ONE `+IPD`. No chunking and no coalescing: a
            // datagram's length IS its framing, so splitting one across two
            // `+IPD`s or merging two into one would hand the guest a message
            // boundary that never existed on the wire. The datagram cannot
            // exceed MAX_IPD_CHUNK because that is the size of the buffer it
            // was read into.
            std::vector<std::uint8_t> dg = std::move(c.rx_datagrams.front());
            c.rx_datagrams.pop_front();
            log_debug("+IPD framing a {}-byte datagram on cid {}, {} datagram(s) left "
                      "buffered", dg.size(), cid, c.rx_datagrams.size());
            std::vector<std::uint8_t> msg(32);
            msg.resize(format_ipd_header(reinterpret_cast<char*>(msg.data()), msg.size(), cid,
                                         c.multiplexed, dg.size()));
            msg.insert(msg.end(), dg.begin(), dg.end());
            wire_.push(msg.data(), msg.size());   // ONE commit: header + payload
            refresh_tick_gate();
            return;
        }

        if (c.rx.empty()) continue;

        const std::size_t n = std::min(c.rx.size(), MAX_IPD_CHUNK);

        // The chunk is whatever has accumulated, capped at MAX_IPD_CHUNK — and
        // because a chunk is only cut when the guest-bound queue has fully
        // drained, a busy peer produces few large chunks rather than many
        // small ones, which is what keeps nextsync inside its
        // 5-chunks-per-packet budget.
        log_debug("+IPD framing {} byte(s) on cid {}, {} left buffered", n, cid, c.rx.size() - n);
        std::vector<std::uint8_t> msg(32);
        msg.resize(format_ipd_header(reinterpret_cast<char*>(msg.data()), msg.size(), cid,
                                     c.multiplexed, n));
        msg.reserve(msg.size() + n);
        for (std::size_t i = 0; i < n; ++i) {
            digest_feed(g_dg_ipd_framed, "ipd-framed", c.rx.front());
            msg.push_back(c.rx.front());
            c.rx.pop_front();
        }
        wire_.push(msg.data(), msg.size());   // ONE commit: header + payload
        digest_exact(g_dg_ipd_framed, "ipd-framed");
        refresh_tick_gate();
        return;  // one chunk per quiet moment — the next follows when this drains
    }

    for (std::size_t cid = 0; cid < MAX_CONNECTIONS; ++cid) {
        Connection& c = conn_[cid];
        if (!c.close_pending) continue;
        c.close_pending = false;
        // `[<conn_id>,]CLOSED` — "A network connection of which ID is
        // <conn_id> ends" (ESP-AT, AT Messages table). The unprefixed form is
        // what NXtel's 5-byte `OSED\r` window looks for, so a CIPMUX=0 session
        // keeps seeing exactly the bytes v1.0 emitted.
        if (c.multiplexed)
            queue("\r\n" + std::to_string(cid) + ",CLOSED\r\n");
        else
            queue("\r\nCLOSED\r\n");
        // Told, therefore finished with: the slot goes back to the pool only
        // now, so a peer that reconnects immediately cannot be given the id of
        // a connection the guest has not yet heard about the end of.
        release_inbound(cid);
        return;
    }
}

void AtEngine::tick(std::uint32_t elapsed_ticks, std::uint32_t ticks_per_byte) {
    // The engine's own emulated clock, used when the host installed none.
    own_ticks_ += elapsed_ticks;
    // Cut a new +IPD the moment the wire falls quiet, so the pacer never
    // stalls with data buffered behind it; release; and if that emptied the
    // wire, cut the next one at once. Built from the two halves a threaded host
    // calls separately (GH #327).
    service_wire();
    if (release_to_guest(elapsed_ticks, ticks_per_byte)) service_wire();
}

bool AtEngine::release_to_guest(std::uint32_t elapsed_ticks, std::uint32_t ticks_per_byte) {
    if (ticks_per_byte == 0) ticks_per_byte = 1;  // a zero rate would stall the pacer
    return wire_.release(elapsed_ticks, ticks_per_byte, out_sink_);
}

void AtEngine::service_wire() { service_wire(emulated_now()); }

void AtEngine::service_wire(std::uint64_t now) {
    expire_packet(now);
    if (wire_.empty()) frame_ipd();
    refresh_tick_gate();
}

void AtEngine::expire_packet(std::uint64_t now) {
    if (pt_packet_.empty()) return;
    // A clock reading BELOW the last byte's (a hard reset zeroes the master
    // clock, a snapshot or rewind moves it) counts as a full gap: the packet
    // closes, and no unsigned wrap decides it.
    if (now < pt_last_ || now - pt_last_ >= pt_gap_ticks_) close_packet();
}

void AtEngine::close_packet() {
    // Never calls the transport: under `ThreadedEsp` the tick path runs on the
    // emulation thread, which does no socket work. The packet is queued on the
    // connection and the next service pass flushes it.
    std::vector<std::uint8_t> p;
    p.swap(pt_packet_);
    if (p.size() == 3 && p[0] == '+' && p[1] == '+' && p[2] == '+') {
        // The escape: exactly `+++` as one packet. Nothing is sent, nothing is
        // printed, the link stays open and CIPMODE stays 1.
        log_debug("+++ - leaving passthrough");
        mode_ = Mode::Command;
        return;
    }
    Connection& c = conn_[SINGLE_CID];
    if (!c.open) {
        log_debug("passthrough packet of {} byte(s) dropped: the link is closed", p.size());
        return;
    }
    log_debug("passthrough packet of {} byte(s) for the peer", p.size());
    if (c.protocol == Protocol::Udp) {
        c.tx_datagrams.push_back(std::move(p));   // one packet, one datagram
    } else {
        for (std::uint8_t b : p) c.tx.push_back(b);
    }
}

bool AtEngine::server_listening() const {
    return listener_ != nullptr && listener_->listening();
}

std::uint16_t AtEngine::server_port() const {
    return listener_ != nullptr ? listener_->port() : 0;
}

std::size_t AtEngine::inbound_connections() const {
    std::size_t n = 0;
    for (std::size_t cid = FIRST_INBOUND_CID; cid < MAX_CONNECTIONS; ++cid) {
        if (conn_[cid].open) ++n;
    }
    return n;
}

std::size_t AtEngine::pending_from_peer() const {
    const Connection& c = conn_[SINGLE_CID];
    std::size_t       n = c.rx.size();
    for (const std::vector<std::uint8_t>& dg : c.rx_datagrams) n += dg.size();
    return n;
}

std::size_t AtEngine::payload_outstanding() const {
    if (mode_ != Mode::Payload) return 0;
    return payload_len_ - payload_.size();
}

void AtEngine::refresh_tick_gate() {
    // Raised while there is anything to release OR anything waiting to be
    // framed; lowered otherwise, which is what keeps the per-instruction call
    // site free. The per-slot scan is 5 iterations of a deque-empty test and
    // only ever runs from inside the gated path or from `receive`.
    // An open passthrough packet needs the tick that closes it, and only that
    // long: the gate is NOT held for the whole of passthrough (an idle terminal
    // session would pay a tick per instruction for nothing).
    bool work = !wire_.empty() || !pt_packet_.empty();
    for (std::size_t cid = 0; !work && cid < MAX_CONNECTIONS; ++cid) {
        // In passthrough the owed CLOSED is held until `+++` (D3), so it is no
        // work and must not keep the gate up for the rest of the session.
        const bool owed_close = conn_[cid].close_pending &&
                                !(mode_ == Mode::Passthrough && cid == SINGLE_CID);
        work = conn_[cid].has_peer_data() || owed_close;
    }
    tick_wanted_ = work;
}

}  // namespace esp
