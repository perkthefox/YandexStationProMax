#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

namespace openstation {

// The Station Max front panel is shared with the factory clock renderer. The
// ring and TV framebuffers never enter this policy. Only a live, independent
// clock frame can acquire ownership, not a package name or an open descriptor.
class NativeClockHandoff {
public:
    using Frame = std::array<uint8_t, 25 * 16 * 3>;

    static bool matches(const Frame& observed, const std::vector<uint8_t>& clock) {
        if (clock.size() != observed.size()) return false;
        size_t lit = 0;
        for (size_t pixel = 0; pixel < 25 * 16; ++pixel) {
            // Different colon animation phases are expected.
            if (pixel == 5 * 25 + 12 || pixel == 9 * 25 + 12) continue;
            const size_t j = pixel * 3;
            const uint8_t expected = clock[j] ? 255 : 0;
            if (observed[j] != expected || observed[j+1] != expected || observed[j+2] != expected)
                return false;
            if (expected) ++lit;
        }
        return lit > 0;
    }

    bool active() const { return active_; }

    template<class Read>
    bool defer(bool eligible, bool settled, double now, const std::vector<uint8_t>& clock,
               const std::vector<uint8_t>& last_written, Read read) {
        if (!eligible) {
            *this = {};
            return false;
        }
        if (now < next_read_) return active_;
        if (settled) {
            Frame frame{};
            if (!read(frame)) {
                // A framebuffer without readback keeps using local clock output.
                active_ = false;
                next_read_ = now + 5.0;
                return false;
            }
            if (matches(frame,clock) && (active_ || (last_written.size() == frame.size() &&
                !std::equal(frame.begin(),frame.end(),last_written.begin())))) {
                active_ = true;
                last_match_ = now;
            }
        }
        // Give the one-second factory tick a chance to roll the minute. If the
        // device stops updating or is showing a different time, resume locally.
        if (active_ && now - last_match_ >= 1.6) active_ = false;
        next_read_ = active_ ? now + 0.2 : now;
        return active_;
    }

private:
    bool active_ = false;
    double next_read_ = 0, last_match_ = 0;
};

// An unchanged local frame is safe to skip only if another renderer hasn't
// replaced it through the Max's shared framebuffer mapping. Probe on an
// existing render tick only. No polling thread and no periodic forced writes.
class LocalMatrixCache {
public:
    using Frame = NativeClockHandoff::Frame;

    template<class Read>
    bool needs_repair(int64_t now_ms, bool visualizer, const std::vector<uint8_t>& desired, Read read) {
        // Moving visualizers have a 20 ms period. Ignore bursts of early
        // wakeups. A static scene needs at most ten probes per second.
        const int interval_ms = visualizer ? 15 : 100;
        if (desired.size() != Frame{}.size() || now_ms < retry_after_ms_ ||
            (last_probe_ms_ >= 0 && now_ms - last_probe_ms_ < interval_ms)) return false;
        last_probe_ms_ = now_ms;
        Frame actual;
        if (!read(actual)) {
            // Some framebuffer drivers are write-only. Retain the normal
            // change-driven writer and let a later read recover the check.
            retry_after_ms_ = now_ms + 5000;
            return false;
        }
        return !std::equal(actual.begin(), actual.end(), desired.begin());
    }

private:
    int64_t last_probe_ms_ = -1;
    int64_t retry_after_ms_ = 0;
};

} // namespace openstation
