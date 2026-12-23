#include "core/pi_monitor.h"

#include "core/log.h"
#include "third_party/nlohmann-json/nlohmann/json.hpp"

#include <chrono>
#include <thread>

namespace {

constexpr int kCapsId = 0;

bool hex_word(const std::string& t, uint32_t& v) {
    if (t.size() < 3 || t.size() > 10 || t[0] != '0' || (t[1] != 'x' && t[1] != 'X')) return false;
    uint64_t acc = 0;
    for (std::size_t i = 2; i < t.size(); ++i) {
        const char c = t[i];
        unsigned d;
        if (c >= '0' && c <= '9') d = static_cast<unsigned>(c - '0');
        else if (c >= 'a' && c <= 'f') d = static_cast<unsigned>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') d = static_cast<unsigned>(c - 'A' + 10);
        else return false;
        acc = acc * 16 + d;
    }
    v = static_cast<uint32_t>(acc);
    return true;
}

}  // namespace

PiMonitor::PiMonitor(std::unique_ptr<Transport> transport) : transport_(std::move(transport)) {}

PiMonitor::~PiMonitor() = default;

bool PiMonitor::parse_xp(const std::string& text, PiLine& line) {
    const std::size_t colon = text.find(':');
    if (colon == std::string::npos || colon == 0 || colon > 16) return false;
    for (std::size_t i = 0; i < colon; ++i)
        if (!((text[i] >= '0' && text[i] <= '9') || (text[i] >= 'a' && text[i] <= 'f') ||
              (text[i] >= 'A' && text[i] <= 'F')))
            return false;
    uint32_t w[3];
    std::size_t n = 0;
    std::size_t i = colon + 1;
    while (i < text.size()) {
        if (text[i] == ' ' || text[i] == '\t' || text[i] == '\r' || text[i] == '\n') { ++i; continue; }
        std::size_t j = i;
        while (j < text.size() && text[j] != ' ' && text[j] != '\t' && text[j] != '\r' && text[j] != '\n') ++j;
        if (n == 3 || !hex_word(text.substr(i, j - i), w[n])) return false;
        ++n;
        i = j;
    }
    if (n != 3) return false;
    const uint32_t ibrd = w[0] & 0xFFFFu;
    const uint32_t fbrd = w[1] & 0x3Fu;
    line = PiLine{64u * ibrd + fbrd, static_cast<uint8_t>(w[2] & 0xFFu)};
    return true;
}

void PiMonitor::flush() {
    while (!tx_.empty()) {
        const std::size_t n =
            transport_->write(reinterpret_cast<const uint8_t*>(tx_.data()), tx_.size());
        if (n == 0) break;
        tx_.erase(0, n);
    }
}

void PiMonitor::send(const std::string& json) {
    tx_ += json;
    tx_ += '\n';
    flush();
}

void PiMonitor::handle_line(const std::string& raw) {
    std::string line = raw;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty() || line[0] != '{') return;
    const nlohmann::json j = nlohmann::json::parse(line, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return;
    const auto id = j.find("id");
    if (id == j.end() || !id->is_number_integer() || id->get<long long>() != outstanding_) return;

    const bool caps = outstanding_ == kCapsId;
    const bool use  = !timed_out_;
    outstanding_ = -1;
    timed_out_   = false;
    const auto ret = j.find("return");
    if (ret == j.end()) return;                    // {"error": ...}: no reading, no longer waited for
    if (caps) {
        ready_ = ret->is_object();
        return;
    }
    PiLine l{0, 0};
    if (use && ret->is_string() && parse_xp(ret->get<std::string>(), l)) {
        reading_ = l;
        have_    = true;
    }
}

void PiMonitor::pump() {
    uint8_t buf[1024];
    std::size_t total = 0;
    while (total < kMaxRead) {
        const std::size_t got = transport_->read(buf, sizeof(buf));
        if (got == 0) break;
        total += got;
        for (std::size_t i = 0; i < got; ++i) {
            const char c = static_cast<char>(buf[i]);
            if (c == '\n') {
                if (!discarding_) handle_line(rx_);
                rx_.clear();
                discarding_ = false;
            } else if (!discarding_) {
                if (rx_.size() >= kMaxLine) {
                    rx_.clear();
                    discarding_ = true;
                } else {
                    rx_ += c;
                }
            }
        }
    }
}

bool PiMonitor::pl011(PiLine& out) {
    pump();
    flush();
    bool waiting = false;
    std::chrono::steady_clock::time_point deadline;
    if (outstanding_ < 0) {
        if (!ready_) {
            outstanding_ = kCapsId;
            send("{\"execute\":\"qmp_capabilities\",\"id\":0}");
        } else {
            outstanding_ = next_id_++;
            send("{\"execute\":\"human-monitor-command\",\"arguments\":{\"command-line\":"
                 "\"xp /3wx 0x20201024\"},\"id\":" + std::to_string(outstanding_) + "}");
        }
        timed_out_ = false;
        waiting    = true;
        deadline   = std::chrono::steady_clock::now() + std::chrono::milliseconds(reply_wait_ms_);
    }
    while (waiting && outstanding_ >= 0) {
        if (std::chrono::steady_clock::now() >= deadline) {
            timed_out_ = true;
            if (!warned_) {
                warned_ = true;
                Log::uart()->info(
                    "Raspberry Pi serial link: QEMU's monitor did not answer within {} ms; the Pi's "
                    "speed is read when it does (until then the last one is used)",
                    reply_wait_ms_);
            }
            break;
        }
        std::this_thread::yield();
        pump();
        flush();
    }
    if (have_) {
        have_ = false;
        out   = reading_;
        return true;
    }
    return false;
}

void PiMonitor::quit() {
    send("{\"execute\":\"qmp_capabilities\"}");
    send("{\"execute\":\"quit\"}");
    // Best effort: a transport that is full for a moment gets a short bounded wait.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
    while (!tx_.empty() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::yield();
        flush();
    }
}
