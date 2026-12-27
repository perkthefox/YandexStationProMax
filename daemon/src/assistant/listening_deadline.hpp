#pragma once
#include <algorithm>
#include <chrono>
#include "assistant/conversation_input.hpp"

namespace openstation {

// The follow-up timeout controls when speech can start, not how long a
// provider may wait for its end marker. Do not extend an already closed
// turn or reset the absolute noise deadline.
inline bool finishing_live_input(bool openai, bool speaking, bool pending, int run_frames,
                                 int64_t activity_ms, int64_t last_end_ms, int64_t model_ms,
                                 int64_t now_ms, int vad_ms, int64_t elapsed_ms, int wait_sec) {
    if (speaking || activity_ms <= 0 || activity_ms <= std::max(last_end_ms, model_ms) ||
        now_ms < activity_ms) return false;
    const auto age = now_ms - activity_ms;
    if (openai && !pending) {
        // Up to ten 20 ms frames are needed to qualify a late onset. Allow
        // just one bounded opportunity, even with repeated noise bursts.
        return run_frames > 0 && age < 100 && elapsed_ms < wait_sec * 1000LL + 240;
    }
    return age <= stream_end_pause_ms(vad_ms, !openai) + 110;
}

// Only the first question after a wake gets this interval. Conversations
// and push-to-talk keep their own configured windows.
inline int openai_listening_wait_sec(int follow_up_sec, bool had_interaction, bool wake) {
    if (had_interaction) return std::max(1, follow_up_sec);
    return wake ? 5 : std::max(8, follow_up_sec);
}

// Manual-turn input has no transcript until the utterance is committed. Keep
// the window anchored to the end of playback, not each energy spike. Speech
// already in progress may finish, but even continuous noise has a hard limit.
inline bool openai_listening_deadline_expired(std::chrono::steady_clock::duration idle,
                                             std::chrono::steady_clock::duration elapsed,
                                             int follow_up_sec, bool had_interaction,
                                             bool speech_pending, bool finishing = false,
                                             bool wake = false) {
    const int wait = openai_listening_wait_sec(follow_up_sec, had_interaction, wake);
    if (elapsed >= std::chrono::seconds(std::max(30, wait))) return true;
    return !finishing && (idle >= std::chrono::seconds(wait) ||
           (!speech_pending && elapsed >= std::chrono::seconds(wait)));
}

// Noise can keep the local energy detector active indefinitely. Bound the
// unconfirmed interval, while a recognized word starts a fresh interval.
inline bool listening_deadline_expired(std::chrono::steady_clock::duration idle,
                                       std::chrono::steady_clock::duration unconfirmed,
                                       int follow_up_sec, bool had_interaction,
                                       bool user_speaking = false) {
    if (had_interaction && follow_up_sec <= 0) return true;
    const int wait_sec = had_interaction ? std::max(1, follow_up_sec) : std::max(8, follow_up_sec);
    // Once a dialogue has started, keep speech grace bounded so room chatter never keeps the
    // station listening and ducking music for 18-30 s after a reply finishes.
    int unconfirmed_sec = had_interaction ? std::min(10, std::max(5, wait_sec + 2))
                                          : std::max(12, wait_sec * 2);
    if (had_interaction && wait_sec <= 1) {
        unconfirmed_sec = user_speaking ? 4 : 2;
    } else if (user_speaking) {
        unconfirmed_sec = had_interaction ? std::min(12, std::max(unconfirmed_sec, wait_sec + 4))
                                          : std::max(unconfirmed_sec, 20);
    }
    return idle >= std::chrono::seconds(wait_sec) ||
           unconfirmed >= std::chrono::seconds(unconfirmed_sec);
}

// Speech window policy (3.5s base, extending up to 5.5s when voice/prefix is active).
inline bool speech_window_expired(int64_t elapsed_ms,
                                  int64_t since_last_speech_ms,
                                  bool has_pending_speech,
                                  int64_t base_ms = 3500,
                                  int64_t max_ms = 5500,
                                  int64_t grace_ms = 1200) {
    if (elapsed_ms >= max_ms) return true;
    if (elapsed_ms < base_ms) return false;
    return !has_pending_speech && (since_last_speech_ms < 0 || since_last_speech_ms >= grace_ms);
}

// Extends idle deadline smoothly (+1500 ms, e.g. 4s -> 5.5s) while recent voice activity
// falls within grace_ms, without changing base deadline behavior when quiet.
inline bool listening_deadline_expired_with_speech_grace(
    std::chrono::steady_clock::duration idle,
    std::chrono::steady_clock::duration unconfirmed,
    int follow_up_sec,
    bool had_interaction,
    bool user_speaking,
    int64_t since_recent_voice_ms,
    int64_t extra_grace_ms = 1500,
    bool finishing = false) {
    if (finishing) idle = std::chrono::steady_clock::duration::zero();
    // Do not inflate a 1-second follow-up setting into ~3-4 seconds with a fixed 1.5s grace.
    const int64_t scaled_grace = (had_interaction && follow_up_sec <= 1) ? 0
        : (had_interaction && follow_up_sec == 2) ? std::min<int64_t>(extra_grace_ms, 500)
        : extra_grace_ms;
    if (follow_up_sec > 0 && scaled_grace > 0 && since_recent_voice_ms >= 0 && since_recent_voice_ms <= 1500) {
        const auto granted = std::chrono::milliseconds(std::clamp<int64_t>(scaled_grace, 0, 2000));
        idle = (idle > granted) ? (idle - granted) : std::chrono::steady_clock::duration::zero();
    }
    return listening_deadline_expired(idle, unconfirmed, follow_up_sec, had_interaction, user_speaking);
}
}
