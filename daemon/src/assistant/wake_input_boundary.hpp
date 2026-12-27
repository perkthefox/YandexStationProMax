#pragma once

#include <cstdint>

namespace openstation {

// The factory VAD is asynchronous. Acoustic activity can precede a tentative
// model onset by ~220 ms and confirmation by ~420 ms. Use it only to postpone
// a boundary; it never proves speech and never arms a response by itself.
class WakeInputBoundary {
public:
    static constexpr int64_t kEnergyMs = 240;
    static constexpr int64_t kConfirmMs = 480;

    static bool possible(int64_t now, int64_t energy, int64_t after, bool candidate) {
        return candidate || (energy > after && energy > 0 && energy <= now && now - energy < kEnergyMs);
    }

    // One finite opportunity per confirmed speech end. Continuous background
    // energy must not keep restarting the clock. Call only when otherwise due.
    bool hold(int64_t now, int64_t speech, int64_t energy, bool candidate) {
        if (speech != last_speech_) {
            last_speech_ = speech;
            first_hold_ = -1;
        }
        if (!possible(now, energy, speech, candidate)) return false;
        if (first_hold_ < 0) first_hold_ = now;
        return now >= first_hold_ && now - first_hold_ < kConfirmMs;
    }

    static bool finish_onset(int64_t now, int64_t elapsed, int wait_sec, int64_t energy, bool candidate) {
        if (elapsed < 0 || wait_sec <= 0) return false;
        const int64_t window = wait_sec * 1000LL;
        if (elapsed < window || elapsed >= window + kConfirmMs) return false;
        // Only a possible onset near the deadline earns grace. Silence has
        // exactly the configured wait, including a bare name with no command.
        return possible(now, energy, now - kEnergyMs, candidate);
    }

private:
    int64_t first_hold_ = -1;
    int64_t last_speech_ = -1;
};

} // namespace openstation
