#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace openstation {
// Short, soft acknowledgement. A smooth 30 ms rise makes the attack
// audible even after amplifier wake-up, without a click or glassy transient.
inline const std::vector<int16_t>& wake_feedback_pcm() {
    static const std::vector<int16_t> pcm = [] {
        constexpr double tau = 6.283185307179586;
        constexpr int rate = 48000, frames = rate * 265 / 1000;
        std::vector<int16_t> data(frames * 2);
        for (int i = 0; i < frames; ++i) {
            const double t = double(i) / rate;
            const double rise = std::min(t / .030, 1.);
            const double fade = std::min(double(frames - 1 - i) / (.110 * rate), 1.);
            const double envelope = .25 * (1. - std::cos(tau * .5 * rise)) * (1. - std::cos(tau * .5 * fade));
            const double phase = tau * (466. * t - 2.35 * (1. - std::exp(-t / .055)));
            const double tone = std::sin(phase) + .11 * std::sin(phase * 2) * std::exp(-t / .07);
            const int16_t v = static_cast<int16_t>(4850. * envelope * std::exp(-t / .115) * tone);
            data[i*2] = data[i*2+1] = v;
        }
        return data;
    }();
    return pcm;
}
} // namespace openstation
