#pragma once

// ---------------------------------------------------------------------------
// RemoteSession: ONE connection to a remote jnext's DZRP server, from `start()` to the
// lost link (GH #517, epic #486; R2.5). Qt-free, so its rows run on every OS and the
// remote-target probe can reuse it instead of a second connect sequence.
//
// It builds the TCP link and the `DzrpClient`, steps the client ONE non-blocking step per
// `tick()` (connect and CMD_INIT are bounded by the two timeouts, never by a wait), and at the
// Ready edge hands the client to a `DzrpTarget`. After that `tick()` only watches for a lost
// link. Destroying a Ready session destroys the target, which ends the session (CMD_CLOSE).
//
// The owner pumps the remote `Debugger` over `target()` (and destroys that facade BEFORE the
// session): see DzrpTarget's header.
// ---------------------------------------------------------------------------

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "esp01/esp_socket.h"
#include "remote/client_link.h"
#include "remote/dzrp/dzrp_client.h"
#include "remote/dzrp/dzrp_target.h"
#include "remote/tcp_link.h"

namespace jnext {
namespace remote {
namespace dzrp {

struct RemoteSettings {
    LinkSpec                  spec;
    std::chrono::milliseconds connect_timeout{5000};
    std::chrono::milliseconds response_timeout{2000};
    /// The immediate-ACK knob of the client's TCP link (TcpLinkOptions::ack_every_segment).
    bool                      ack_every_segment = true;
};

/// Test seams; every empty member is the product path.
struct RemoteSeams {
    std::function<std::unique_ptr<ClientLink>(const LinkSpec&, const TcpLinkOptions&)> link;
    std::string                                                  session_token;   // ClientConfig::session_token
    esp::ResolveFn                                               resolver;        // TcpLinkOptions::resolver
    std::function<std::chrono::steady_clock::time_point()>       clock;
};

class RemoteSession {
public:
    enum class State : std::uint8_t { Connecting, Ready, Failed, Lost };

    /// `wait_hook` is installed on the client: it serves this process's own servers while a request
    /// waits (the LOCAL facade's pump, D17).
    RemoteSession(RemoteSettings settings, std::function<void()> wait_hook, RemoteSeams seams = {});
    ~RemoteSession();
    RemoteSession(const RemoteSession&)            = delete;
    RemoteSession& operator=(const RemoteSession&) = delete;

    /// Open the link. False: refused at once (`error()`), the state is Failed.
    bool  start();
    /// One step: Connecting steps the client; the Ready edge builds the target; Ready is Lost once the
    /// target is not connected.
    State tick();
    State state() const { return state_; }
    /// Non-null from Ready on, Lost included.
    DzrpTarget*        target() { return target_.get(); }
    const std::string& error() const { return error_; }
    /// `tcp:HOST:PORT`.
    std::string        address() const { return format_link_uri(settings_.spec); }
    /// The window now shows this remote (the owner's switch succeeded): ONE info line naming it and where it
    /// stands, `paused at $XXXX` (the PC the window's first refresh reads) or `running`. Ready sessions only.
    void note_shown(bool paused, std::uint16_t pc) const;
    /// The same when the target's registers are not known (no program loaded on a stub): no PC is claimed.
    void note_shown_registers_unknown(bool paused, const std::string& reason) const;
    const RemoteSettings& settings() const { return settings_; }

private:
    void log_connect_failure() const;
    RemoteSettings              settings_;
    std::function<void()>       wait_hook_;
    RemoteSeams                 seams_;
    std::unique_ptr<DzrpClient> client_;
    std::unique_ptr<DzrpTarget> target_;
    State                       state_ = State::Connecting;
    std::string                 error_;
    bool                        started_ = false;
};

}  // namespace dzrp
}  // namespace remote
}  // namespace jnext
