#include "assistant/live_turn_policy.hpp"

#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>

namespace {
using namespace openstation;
using Frame = std::array<int16_t, EchoTracker::kRefFrameSamples>;

Frame tone(double amplitude, double hz) {
    Frame out{};
    constexpr double tau = 6.283185307179586;
    for (size_t i = 0; i < out.size(); ++i)
        out[i] = static_cast<int16_t>(std::lround(amplitude * std::sin(tau * hz * i / 16000)));
    return out;
}

float rms(const Frame& frame) {
    double sum = 0;
    for (auto v : frame) sum += double(v) * v;
    return static_cast<float>(std::sqrt(sum / frame.size()));
}

void check_tail(bool silent_writes) {
    EchoTracker echo;
    BargeInGate gate;
    const Frame render = tone(6000, 300);
    const Frame silence{};
    constexpr float room = 15.0f;
    const float quiet_voice = rms(tone(138, 550)); // 98 RMS, below the loud-render veto
    assert(quiet_voice > 60 && quiet_voice < 105);
    assert(echo.fresh_reference_peak() == 0);

    // Two partial writes make one complete 20 ms reference period.
    echo.feed_reference(render.data(), 97);
    assert(echo.fresh_reference_peak() == 0);
    echo.feed_reference(render.data() + 97, render.size() - 97);
    for (int i = 0; i < EchoTracker::kTailFrames; ++i) {
        const bool residual = echo.observe(room, room, false, true);
        assert(residual && echo.fresh_reference_peak() > 4000);
        const auto result = gate.feed(room, room, true, true, true, true, residual, room, room);
        assert(result == BargeInGate::Result::Drop && !gate.frame_candidate);
        if (silent_writes) echo.feed_reference(silence.data(), silence.size());
    }

    // Android may still report a playing/tail state for 700 ms. Once the
    // reference expires, a new soft phrase should count from its first frame.
    for (int i = 1; i <= BargeInGate::kTriggerFrames; ++i) {
        const bool residual = echo.observe(quiet_voice, room, false, true);
        assert(!residual && echo.fresh_reference_peak() == 0);
        const auto result = gate.feed(quiet_voice, room, true, true, true, true,
                                      residual, quiet_voice, room);
        assert(gate.frame_candidate);
        assert(result == (i == BargeInGate::kTriggerFrames
                              ? BargeInGate::Result::TriggerBargeIn
                              : BargeInGate::Result::Drop));
    }

    // A quiet restart after a gap longer than the 300 ms reference window
    // must not bring the previous loud peak back for another 300 ms.
    const Frame soft = tone(210, 300);
    echo.feed_reference(soft.data(), soft.size());
    assert(std::abs(echo.fresh_reference_peak() - rms(soft)) < 0.1f);
    const bool soft_residual = echo.observe(room, room, false, true);
    assert(soft_residual && echo.fresh_reference_peak() < 150);
    echo.feed_reference(render.data(), render.size());
    const bool residual = echo.observe(room, room, false, true);
    assert(residual && echo.fresh_reference_peak() > 4000);
    echo.reset();
    assert(echo.fresh_reference_peak() == 0);
}

void check_short_pause() {
    EchoTracker echo;
    const Frame loud = tone(6000, 300);
    const Frame soft = tone(210, 300);
    for (int i = 0; i < EchoTracker::kLearnFrames; ++i) {
        echo.feed_reference(loud.data(), loud.size());
        echo.observe(150, 15, false, true);
    }
    const float gain = echo.gain;
    assert(gain > 0);
    for (int i = 0; i < 5; ++i) echo.observe(15, 15, false, true);
    echo.feed_reference(soft.data(), soft.size());
    assert(echo.fresh_reference_peak() > 4000); // brief intra-word pause
    for (size_t i = 0; i <= EchoTracker::kRefFrames; ++i) echo.observe(15, 15, false, true);
    echo.feed_reference(soft.data(), soft.size());
    assert(echo.fresh_reference_peak() < 150 && echo.gain == gain);
    assert(echo.learned == EchoTracker::kLearnFrames);
}
} // namespace

int main() {
    check_tail(false);
    check_tail(true);
    check_short_pause();
}
