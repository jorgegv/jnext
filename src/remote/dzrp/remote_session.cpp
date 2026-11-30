#include "remote/dzrp/remote_session.h"

#include "core/log.h"

namespace jnext {
namespace remote {
namespace dzrp {

RemoteSession::RemoteSession(RemoteSettings settings, std::function<void()> wait_hook, RemoteSeams seams)
    : settings_(std::move(settings)), wait_hook_(std::move(wait_hook)), seams_(std::move(seams)) {}

RemoteSession::~RemoteSession() {
    if (state_ == State::Ready)
        Log::debugger()->info("remote target: disconnected from {}", address());
    // target_ (its client writes CMD_CLOSE) goes before client_, which a Connecting/Failed session holds.
    target_.reset();
    client_.reset();
}

bool RemoteSession::start() {
    if (started_) return state_ != State::Failed;
    started_ = true;
    TcpLinkOptions opt;
    opt.connect_timeout = settings_.connect_timeout;
    opt.resolver        = seams_.resolver;
    opt.ack_every_segment = settings_.ack_every_segment;
    std::unique_ptr<ClientLink> link =
        seams_.link ? seams_.link(settings_.spec, opt)
                    : std::make_unique<TcpLink>(settings_.spec.host, settings_.spec.port, opt);
    ClientConfig cc;
    cc.session_token    = seams_.session_token;
    cc.response_timeout = settings_.response_timeout;
    cc.clock            = seams_.clock;
    client_ = std::make_unique<DzrpClient>(std::move(link), cc);
    if (wait_hook_) client_->set_wait_hook(wait_hook_);
    Log::debugger()->info("remote target: connecting to {}", address());
    if (!client_->start()) {
        error_ = client_->error();
        state_ = State::Failed;
        Log::debugger()->error("remote target: connect to {} failed: {}", address(), error_);
        return false;
    }
    return true;
}

void RemoteSession::note_shown(bool paused, std::uint16_t pc) const {
    if (!target_) return;
    const std::string& name = target_->client().remote().name;
    if (paused)
        Log::debugger()->info("remote target: window on \"{}\" at {}, paused at ${:04X}", name, address(), pc);
    else
        Log::debugger()->info("remote target: window on \"{}\" at {}, running", name, address());
}

RemoteSession::State RemoteSession::tick() {
    switch (state_) {
    case State::Connecting: {
        if (!started_) break;
        const SessionState s = client_->step();
        if (s == SessionState::Ready) {
            target_ = std::make_unique<DzrpTarget>(std::move(client_));
            target_->set_split_reads(settings_.split_reads);
            state_  = State::Ready;
            const RemoteInfo& ri = target_->client().remote();
            Log::debugger()->info("remote target: connected to \"{}\" (DZRP {}.{}.{}, profile {}) at {}", ri.name,
                                  ri.version[0], ri.version[1], ri.version[2],
                                  profile_name(target_->client().profile()), address());
        } else if (s == SessionState::Failed || s == SessionState::Closed) {
            error_ = client_->error().empty() ? "the connection was closed" : client_->error();
            state_ = State::Failed;
            Log::debugger()->error("remote target: connect to {} failed: {}", address(), error_);
        }
        break;
    }
    case State::Ready:
        if (!target_->connected()) {
            error_ = target_->lost_reason();
            state_ = State::Lost;
            Log::debugger()->warn("remote target: connection to {} lost: {}", address(), error_);
        }
        break;
    default:
        break;
    }
    return state_;
}

}  // namespace dzrp
}  // namespace remote
}  // namespace jnext
