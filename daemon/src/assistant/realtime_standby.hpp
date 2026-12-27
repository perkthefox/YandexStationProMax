#pragma once
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>

namespace openstation::realtime_standby {

// Keep foreground headroom in a 60-minute session. The server may set
// an earlier deadline or terminate an idle connection at any time.
inline constexpr int64_t max_age_ms = 42LL * 60 * 1000;
inline constexpr int64_t ping_interval_ms = 20000;
inline constexpr int64_t pong_timeout_ms = 10000;
inline constexpr int64_t expiry_margin_sec = 120;

inline bool retry_close(uint16_t code, std::string reason) {
    if (code != 0 && code != 1000 && code != 1001 && code != 1006 && code != 1011) return false;
    for (char& c : reason) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (auto denied : {"limit","quota","auth","policy","denied","forbidden","invalid","billing"})
        if (reason.find(denied) != std::string::npos) return false;
    return true;
}

struct Health {
    int64_t ready_ms = 0;
    int64_t expires_at = 0;
    int64_t confirmed_ms = 0;
    int64_t pending_ms = 0;

    bool expired(int64_t now, int64_t wall) const {
        return now < ready_ms || now - ready_ms >= max_age_ms ||
               (expires_at && expires_at <= wall + expiry_margin_sec);
    }
    bool alive(int64_t now) const {
        return now >= confirmed_ms && now - confirmed_ms < ping_interval_ms + pong_timeout_ms &&
               (!pending_ms || (now >= pending_ms && now - pending_ms < pong_timeout_ms));
    }
    bool ping_due(int64_t now) const {
        return !pending_ms && now - confirmed_ms >= ping_interval_ms;
    }
    std::string ping(int64_t now) {
        pending_ms = now;
        return std::to_string(now);
    }
    bool pong(const std::string& payload, int64_t now) {
        if (!pending_ms || payload != std::to_string(pending_ms) || !alive(now)) return false;
        pending_ms = 0;
        confirmed_ms = now;
        return true;
    }
};

struct Backoff {
    unsigned failures = 0;
    int64_t retry_ms = 0;
    void failed(int64_t now, bool server_close = false) {
        constexpr int minutes[] = {2,5,15,30,60};
        failures = std::min(5u, std::max(failures+1, server_close ? 3u : 1u));
        retry_ms = now + minutes[failures-1]*60000LL;
    }
    bool allowed(int64_t now) const { return now >= retry_ms; }
};
} // namespace openstation::realtime_standby
