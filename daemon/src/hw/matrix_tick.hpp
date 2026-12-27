#pragma once

#include <algorithm>
#include <cstdint>

namespace openstation {
// The Max IO service refreshes the 25x16 panel once per second via a shared
// mapping. A write through that mapping doesn't generate an inotify event.
// Learn its phase instead of increasing the frame rate of the renderer.
class MatrixTick {
public:
    using Tick = int64_t;
    static constexpr Tick period = 1000000; // microseconds
    static constexpr Tick window = 16000;

    void start(Tick now) {
        if (armed_) return;
        armed_ = true;
        acquire_until_ = now + period + 50000;
    }
    void reset() { *this = {}; }

    void observed(Tick now) {
        if (!armed_) return;
        // Don't pursue a continuously updating second animator. We only
        // service the once-a-second producer in the narrow sampling window.
        if (last_hit_ >= 0 && now - last_hit_ < period/2) return;
        last_hit_ = now;
        acquire_until_ = 0;
        next_tick_ = now + period;
    }

    // Return the next check or the regular frame deadline, whichever comes
    // first. No additional polling after an unsuccessful acquisition.
    Tick next(Tick now, Tick deadline) {
        if (!armed_ || deadline <= now) return deadline;
        if (now < acquire_until_) return std::min(deadline, now + 600);
        if (next_tick_ <= 0) return deadline;
        if (now > last_hit_ + 3*period + window) {
            next_tick_ = 0;
            return deadline;
        }
        while (now > next_tick_ + window) next_tick_ += period;
        if (now < next_tick_ - window) return std::min(deadline,next_tick_ - window);
        // The measured refresh jitter is normally below 1 ms. Increase
        // resolution only within 3 ms of the predicted tick.
        const bool near = now >= next_tick_ - 3000 && now <= next_tick_ + 3000;
        return std::min(deadline,now + (near ? 100 : 400));
    }
private:
    bool armed_ = false;
    Tick acquire_until_ = 0, last_hit_ = -1, next_tick_ = 0;
};
} // namespace openstation
