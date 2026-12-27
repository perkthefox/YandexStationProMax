#pragma once

#include <cstdint>

namespace openstation {

// The factory VAD is sampled every 10 ms. While it verifies a new onset,
// keep collecting the current turn. This state alone must never open the
// microphone, count as confirmed speech, or issue a wake/stop command.
class FactoryVad {
public:
    enum class Phase : uint8_t { Quiet, Starting, Talking };

    Phase observe(float quiet, float voice) {
        const float current = talking_ ? voice : quiet;
        const float opposite = talking_ ? quiet : voice;
        // The installed graph specifies 20 frames in both directions.
        // Preserve the original hysteresis through ambiguous frames.
        if (current >= .9f) {
            run_ = 0;
        } else if (run_ || opposite >= .9f) {
            if (++run_ >= 20) {
                talking_ = !talking_;
                run_ = 0;
            }
        }
        return phase();
    }

    Phase phase() const {
        return talking_ ? Phase::Talking : run_ ? Phase::Starting : Phase::Quiet;
    }

private:
    unsigned run_ = 0;
    bool talking_ = false;
};

} // namespace openstation
