#pragma once
#include <cstdint>
#include <memory>
#include <utility>

namespace openstation::live_v3 {

// Single-owner slot. The caller serializes access with marker inspection.
// A prepared transport is never shared between activations or retried
// continuously after a setup failure.
template<class T>
class Standby {
public:
    // The local WebRTC connection can outlive an idle server session.
    // 18 s is the longest pause verified on this hardware. Later words
    // use a fresh connection, still under the same one-minute consent.
    static constexpr int64_t max_idle_ms = 18000;
    bool pending() const { return bool(client_); }
    bool wanted(int64_t ticket) const { return ticket > 0 && ticket != previous_; }
    void prepare(int64_t ticket, int64_t now, std::unique_ptr<T> client) {
        previous_ = ticket;
        born_ = now;
        client_ = std::move(client);
    }
    std::unique_ptr<T> claim(int64_t ticket, int64_t now) {
        if (!current(ticket,now)) return {};
        return std::move(client_);
    }
    std::unique_ptr<T> retire(int64_t ticket, int64_t now) {
        if (current(ticket,now)) return {};
        return std::move(client_);
    }
private:
    bool current(int64_t ticket,int64_t now) const {
        return ticket>0 && ticket==previous_ && now>=born_ && now-born_<max_idle_ms;
    }
    int64_t previous_ = 0, born_=0;
    std::unique_ptr<T> client_;
};
} // namespace openstation::live_v3
