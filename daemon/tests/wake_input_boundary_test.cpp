#include "assistant/wake_input_boundary.hpp"
#include "assistant/conversation_input.hpp"
#include "assistant/listening_deadline.hpp"

#include <cassert>
#include <chrono>
#include <vector>
using namespace openstation;
using namespace std::chrono_literals;

int main() {
    WakeInputBoundary initial;
    assert(!initial.hold(1200, 100, 0, false));  // bare name
    assert(!initial.hold(1200, 100, 360, false));  // old feedback
    assert(!initial.hold(1200, 100, 1240, false)); // discontinuity
    assert(initial.hold(1200, 100, 1120, false));  // raw onset, detector pending
    assert(initial.hold(1340, 100, 1120, true));
    assert(initial.hold(1679, 100, 1650, true));
    assert(!initial.hold(1680, 100, 1660, true));
    assert(!initial.hold(1690, 100, 1670, true));
    assert(initial.hold(1960, 1800, 1930, false)); // a new confirmed phrase can be extended

    for (int onset : {959, 979, 1059, 1180}) {
        // Recreate the post-chime gate where a word is audible before the
        // asynchronous 20-frame VAD confirms it. Never send just the verb.
        int finish = 0, last = 0;
        WakeInputBoundary b;
        for (int t = 0; t <= 4000; t += 10) {
            const bool candidate = t >= onset + 120 && t < onset + 320;
            const bool speaking = t >= onset + 320 && t < 3700;
            if (speaking) last = t;
            if (t < 1200 || speaking || t - last < 80) continue;
            const int energy = t >= onset && t <= 3500 ? t : 0;
            if (!b.hold(t, last, energy, candidate)) { finish = t; break; }
        }
        assert(finish == 3770);
    }
    const auto now = 15000;
    assert(!WakeInputBoundary::finish_onset(now,5000,5,0,false));
    assert(WakeInputBoundary::finish_onset(now,5000,5,14940,false));
    assert(WakeInputBoundary::finish_onset(now,5060,5,0,true));
    assert(!WakeInputBoundary::finish_onset(now,5480,5,14999,true));
    assert(!openai_listening_deadline_expired(5s,5s,4,false,false,true,true));
    assert(openai_listening_deadline_expired(5s,5s,4,false,false,false,true));

    std::vector<std::int16_t> pcm(16 * 1024, 0);
    pcm.back() = 42;
    keep_continuation_prefix(pcm,true,true);
    assert(pcm.size()==16*480 && pcm.back()==42);
    keep_continuation_prefix(pcm,true);
    assert(pcm.size()==16*220 && pcm.back()==42);
    keep_continuation_prefix(pcm,false,true);
    assert(pcm.empty());
}
