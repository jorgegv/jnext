// SPDX-License-Identifier: GPL-3.0-or-later
// A program on the other side of the controller: it polls the status register
// and moves one byte at a time, as a CPU without interrupts does.
#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include "upd765/controller.h"

namespace host {

using upd765::Clock;
using upd765::Controller;
using upd765::kNever;
using Bytes = std::vector<std::uint8_t>;

struct Result {
    Bytes data;    // bytes read in the execution phase
    Bytes result;  // result phase bytes
    Clock end = 0;  // when the result phase began
    bool hung = false;
};

struct Host {
    Controller* fdc;
    Clock now = 0;
    // Called before each status poll; a test may act on the controller here.
    std::function<void(Host&)> hook;

    explicit Host(Controller& c) : fdc(&c) {}

    std::uint8_t status()
    {
        if (hook)
            hook(*this);
        return fdc->read_status(now);
    }
    // Let time pass: to the next internal instant while executing, else 1 us.
    void idle()
    {
        const Clock next = fdc->next_event();
        if (fdc->view().phase == Controller::View::Phase::Execution && next != kNever &&
            next > now)
            now = next;
        else
            now += 4;
    }
    void wait(Clock clocks)
    {
        now += clocks;
        fdc->run_until(now);
    }
    bool wait_rqm()
    {
        for (long i = 0; i < 2'000'000; ++i) {
            if (status() & 0x80)
                return true;
            idle();
        }
        return false;
    }
    void put(std::uint8_t v)
    {
        wait_rqm();
        fdc->write_data(v, now);
    }
    std::uint8_t get()
    {
        wait_rqm();
        return fdc->read_data(now);
    }
    void send(const Bytes& command)
    {
        for (const auto b : command)
            put(b);
    }
    // Serve the execution phase with `feed` (bytes for writes and scans, the
    // last one repeated), at most `limit` transfers, then read the result.
    Result finish(const Bytes& feed = {}, std::size_t limit = SIZE_MAX)
    {
        Result r;
        std::size_t fed = 0, moved = 0;
        for (long i = 0; i < 20'000'000; ++i) {
            const std::uint8_t s = status();
            const auto phase = fdc->view().phase;
            if (phase != Controller::View::Phase::Execution) {
                if (phase == Controller::View::Phase::Result) {
                    r.end = now;
                    while (fdc->view().phase == Controller::View::Phase::Result &&
                           r.result.size() < 8)
                        r.result.push_back(get());
                }
                return r;
            }
            if ((s & 0xA0) == 0xA0 && moved < limit) {
                ++moved;
                if (s & 0x40) {
                    r.data.push_back(fdc->read_data(now));
                } else {
                    const std::uint8_t v =
                        feed.empty() ? 0 : feed[fed < feed.size() ? fed : feed.size() - 1];
                    ++fed;
                    fdc->write_data(v, now);
                }
            }
            idle();
        }
        r.hung = true;
        return r;
    }
    Result run(const Bytes& command, const Bytes& feed = {}, std::size_t limit = SIZE_MAX)
    {
        send(command);
        return finish(feed, limit);
    }
    // SPECIFY with polled transfers (ND = 1), step rate 1 (30 ms at 4 MHz).
    void specify(std::uint8_t srt_hut = 0x1F, std::uint8_t hlt_nd = 0x03)
    {
        send({0x03, srt_hut, hlt_nd});
    }
    // SENSE INTERRUPT: its one or two result bytes.
    Bytes sense()
    {
        send({0x08});
        Bytes r;
        while (wait_rqm() && fdc->view().phase == Controller::View::Phase::Result)
            r.push_back(fdc->read_data(now));
        return r;
    }
};

}  // namespace host
