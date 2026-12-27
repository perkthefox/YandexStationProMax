#include "assistant/listening_deadline.hpp"
#include <cassert>
using namespace std::chrono_literals;
int main() {
    using openstation::finishing_live_input;
    using openstation::listening_deadline_expired;
    // 1 s follow-up; server end silence is longer than the idle window.
    assert(finishing_live_input(true,false,true,0,1100,800,900,2530,2000,1950,1));
    assert(!finishing_live_input(true,false,true,0,1100,800,900,2720,2000,2140,1));
    assert(finishing_live_input(false,false,false,0,1100,800,900,3720,2650,2800,1));
    assert(!finishing_live_input(false,false,false,0,1100,1100,900,1150,2650,1200,1));
    assert(!finishing_live_input(false,false,false,0,1100,800,1100,1150,2650,1200,1));
    assert(!finishing_live_input(true,true,true,0,1100,800,900,1120,1800,1020,1));
    assert(finishing_live_input(true,false,false,2,2980,800,900,3010,1200,3010,3));
    assert(!finishing_live_input(true,false,false,2,3250,800,900,3260,1200,3260,3));
    assert(!openstation::openai_listening_deadline_expired(1250ms,2200ms,1,true,true,true));
    assert(openstation::openai_listening_deadline_expired(1250ms,30s,1,true,true,true));
    assert(!openstation::listening_deadline_expired_with_speech_grace(2500ms,3300ms,1,true,true,2500,1500,true));
    assert(openstation::listening_deadline_expired_with_speech_grace(2500ms,18s,1,true,true,2500,1500,true));
    using openstation::openai_listening_deadline_expired;
    // A name alone gives five seconds to start speaking. A later turn
    // uses the configured duration, and manual activation keeps its floor.
    assert(!openai_listening_deadline_expired(4999ms,4999ms,4,false,false,false,true));
    assert(openai_listening_deadline_expired(5s,5s,4,false,false,false,true));
    assert(openai_listening_deadline_expired(0s,5s,20,false,false,false,true));
    assert(!openai_listening_deadline_expired(0s,6s,4,false,true,true,true));
    assert(!openai_listening_deadline_expired(5s,5s,4,false,false,false,false));
    assert(openai_listening_deadline_expired(4s,4s,4,true,false,false,true));
    assert(!openai_listening_deadline_expired(5s,5s,8,true,false,false,true));
    // Requested 3-second follow-up; an empty/echo turn must keep the original
    // elapsed anchor even when idle is refreshed by microphone noise.
    assert(!openai_listening_deadline_expired(2999ms,2999ms,3,true,false));
    assert(openai_listening_deadline_expired(0ms,3000ms,3,true,false));
    assert(openai_listening_deadline_expired(0ms,4500ms,3,true,false));
    assert(!openai_listening_deadline_expired(0ms,3500ms,3,true,true));
    assert(listening_deadline_expired(3s,3s,3,true));
    assert(!openai_listening_deadline_expired(4999ms, 4999ms, 5, true, false));
    assert(openai_listening_deadline_expired(5s, 5s, 5, true, false));
    // Noise spikes may refresh idle, but cannot refresh the absolute window.
    assert(openai_listening_deadline_expired(0s, 5s, 5, true, false));
    // A command started near the boundary is allowed to finish.
    assert(!openai_listening_deadline_expired(0s, 6s, 5, true, true));
    assert(openai_listening_deadline_expired(5s, 9s, 5, true, true));
    // Even continuous falsely classified noise cannot hold the session for minutes.
    assert(openai_listening_deadline_expired(0s, 30s, 5, true, true));
    assert(!openai_listening_deadline_expired(7s, 7s, 5, false, false));
    assert(!listening_deadline_expired(7s, 7s, 8, true));
    assert(listening_deadline_expired(8s, 8s, 8, true));
    assert(!listening_deadline_expired(0s, 9s, 8, true));
    assert(listening_deadline_expired(0s, 10s, 8, true));
    assert(!listening_deadline_expired(0s, 0s, 8, true));
    assert(!listening_deadline_expired(7s, 7s, 2, false));
    assert(listening_deadline_expired(8s, 8s, 2, false));
    assert(!listening_deadline_expired(3s, 3s, 4, true));
    assert(listening_deadline_expired(4s, 4s, 4, true));
    assert(!listening_deadline_expired(0s, 5s, 4, true));
    assert(listening_deadline_expired(0s, 6s, 4, true));
    // Gemini bounds unconfirmed room noise independently of a long follow-up
    // setting. An active speaker gets bounded grace, never an unlimited reset.
    assert(!listening_deadline_expired(0s, 9999ms, 30, true));
    assert(listening_deadline_expired(0s, 10s, 30, true));
    assert(!listening_deadline_expired(0s, 11999ms, 30, true, true));
    assert(listening_deadline_expired(0s, 12s, 30, true, true));
    assert(!listening_deadline_expired(0s, 7999ms, 4, true, true));
    assert(listening_deadline_expired(0s, 8s, 4, true, true));
    assert(!listening_deadline_expired(0s, 1999ms, 1, true));
    assert(listening_deadline_expired(0s, 2s, 1, true));
    assert(!listening_deadline_expired(0s, 3999ms, 1, true, true));
    assert(listening_deadline_expired(0s, 4s, 1, true, true));
    assert(!listening_deadline_expired(0s, 18s, 4, false, true));
    assert(listening_deadline_expired(0s, 24s, 4, false, true));

    // Local/capture window extends from 3.5s up to 5.5s during active speech.
    using openstation::speech_window_expired;
    using openstation::listening_deadline_expired_with_speech_grace;
    assert(!speech_window_expired(3400, -1, false, 3500, 5500, 1200));
    assert(speech_window_expired(3500, -1, false, 3500, 5500, 1200));
    assert(!speech_window_expired(4200, 500, false, 3500, 5500, 1200));
    assert(!speech_window_expired(5000, 2000, true, 3500, 5500, 1200));
    assert(speech_window_expired(5500, 100, true, 3500, 5500, 1200));

    // Follow-up idle window extends from 4s to 5.5s when voice was recently active.
    assert(listening_deadline_expired_with_speech_grace(4000ms, 4000ms, 4, true, false, -1));
    assert(!listening_deadline_expired_with_speech_grace(4500ms, 4500ms, 4, true, true, 400));
    assert(listening_deadline_expired_with_speech_grace(5500ms, 5500ms, 4, true, true, 400));
}
