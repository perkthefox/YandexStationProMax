#include "assistant/factory_vad.hpp"

#include <cassert>
#include <cstdint>
using openstation::FactoryVad;
using Phase = FactoryVad::Phase;

int main() {
    FactoryVad detector;
    assert(detector.phase() == Phase::Quiet);
    for (int i = 0; i < 50; ++i)
        assert(detector.observe(.30f, .70f) == Phase::Quiet);
    // A single confident frame defers only the end marker until contradicted.
    assert(detector.observe(.1f, .9f) == Phase::Starting);
    assert(detector.observe(.5f, .5f) == Phase::Starting);
    assert(detector.observe(.9f, .1f) == Phase::Quiet);

    // Reproduce a turn whose first commit is eligible at +1200 ms. The
    // delayed model sees the next command at 1090 ms and confirms at 1280.
    int old_end = -1, fixed_end = -1, last_voice = 0;
    for (int ms = 10; ms <= 3000; ms += 10) {
        const bool voice = ms >= 1090 && ms < 2440;
        auto phase = detector.observe(voice ? .01f : .99f, voice ? .99f : .01f);
        if (phase == Phase::Talking) last_voice = ms;
        if (ms == 1200) assert(phase == Phase::Starting);
        if (ms == 1280 || ms == 2620) assert(phase == Phase::Talking);
        if (ms < 1200 || ms - last_voice < 80) continue;
        if (old_end < 0 && phase != Phase::Talking) old_end = ms;
        if (fixed_end < 0 && phase == Phase::Quiet) fixed_end = ms;
    }
    assert(old_end == 1200 && fixed_end == 2700);

    // An epoch/gap clears partial evidence. No confirmed speech leaks.
    for (int i = 0; i < 19; ++i)
        assert(detector.observe(.01f, .99f) == Phase::Starting);
    detector = {};
    assert(detector.observe(.5f, .5f) == Phase::Quiet);

    // Match the previous confirmed-speech decisions at every frame,
    // including ambiguous starts and ends.
    bool old = false;
    unsigned run = 0;
    uint32_t seed = 41;
    for (int n = 0; n < 20000; ++n) {
        seed = 1664525u * seed + 1013904223u;
        float p = (seed >> 8) * (1.0f / 16777216.0f);
        if ((old ? p : 1 - p) >= .9f) run = 0;
        else if (run || (old ? 1 - p : p) >= .9f) {
            if (++run == 20) { old = !old; run = 0; }
        }
        const auto phase = detector.observe(1 - p, p);
        assert(old == (phase == Phase::Talking));
        assert((phase == Phase::Starting) == (!old && run != 0));
    }
}
