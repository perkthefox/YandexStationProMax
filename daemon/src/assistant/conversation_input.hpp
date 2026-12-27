#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace openstation {

// Only after the output FIFO has drained, on hardware echo-cancelled
// capture. Never interrupt a running reply with this audio. The session
// worker may consume it once, after TurnDone and the normal echo tail.
class FollowUpOnset {
    static constexpr size_t kCapacity = 800 * 16;
    // Soft onsets can precede three clearly voiced frames by over
    // 300 ms. Retain the onset only if speech is later confirmed.
    static constexpr size_t kLead = 420 * 16;
    static constexpr size_t kMinVoice = 60 * 16;
    // Completed, contiguous speech runs, using [begin,end) offsets in pcm_.
    // At most 13 confirmed runs fit; the active tail is tracked separately.
    struct Run {
        size_t begin, end;
        int64_t end_ms;
    };
    std::vector<Run> runs_;
    std::vector<int16_t> pcm_;
    size_t voiced_ = 0;
    int64_t last_ms_ = 0;
public:
    void clear() {
        pcm_.clear();
        runs_.clear();
        voiced_ = 0;
        last_ms_ = 0;
    }

    void observe(const int16_t* data, size_t count, float raw_rms, float noise,
                 int64_t now_ms, bool eligible, bool echo) {
        if (!eligible || echo || !data || !count || count > kCapacity ||
            raw_rms < 0 || !std::isfinite(raw_rms) || !std::isfinite(noise)) {
            clear();
            return;
        }
        if (now_ms < last_ms_ || now_ms - last_ms_ > 120) clear();
        const bool voice = raw_rms > std::max(48.f, noise * 2.2f + 8.f);
        if (!voice && voiced_ >= kMinVoice)
            runs_.push_back({pcm_.size() - voiced_, pcm_.size(), last_ms_});
        last_ms_ = now_ms;
        if (pcm_.empty()) pcm_.reserve(kCapacity);
        const size_t limit = !runs_.empty() || voiced_ >= kMinVoice ? kCapacity : kLead;
        if (pcm_.size() + count > limit) {
            const size_t drop = std::min(pcm_.size(), pcm_.size() + count - limit);
            pcm_.erase(pcm_.begin(), pcm_.begin() + drop);
            for (auto& run : runs_) {
                run.begin -= std::min(run.begin, drop);
                run.end -= std::min(run.end, drop);
            }
            runs_.erase(std::remove_if(runs_.begin(), runs_.end(), [](const Run& run) {
                return run.end - run.begin < kMinVoice;
            }), runs_.end());
        }
        pcm_.insert(pcm_.end(), data, data + count);
        voiced_ = voice ? std::min(pcm_.size(), voiced_ + count) : 0;
    }

    bool take(std::vector<int16_t>& out, int64_t now_ms, size_t required_ms = 60) {
        // The same run must meet both the PCM and time constraints. A new
        // short burst cannot refresh an older, partially evicted utterance.
        required_ms = std::max(required_ms, kMinVoice / 16);
        const bool ok = now_ms >= last_ms_ && now_ms - last_ms_ <= 150 &&
            required_ms <= kCapacity / 16 &&
            (voiced_ / 16 >= required_ms ||
             std::any_of(runs_.begin(), runs_.end(), [&](const Run& run) {
                 return (run.end - run.begin) / 16 >= required_ms &&
                        last_ms_ - run.end_ms <= static_cast<int64_t>(kCapacity / 16 - required_ms);
             }));
        if (ok) out.insert(out.end(), pcm_.begin(), pcm_.end());
        clear();
        return ok;
    }
};

// Let the local silence preference describe the actual pause. Give the
// server a margin for the client end marker to arrive over the network.
inline int gemini_pause_ms(int configured_ms) {
    return std::clamp(configured_ms, 600, 2650);
}
inline int stream_end_pause_ms(int configured_ms, bool gemini) {
    return gemini ? gemini_pause_ms(configured_ms)
                  : std::clamp(configured_ms, 1100, 2000) - 500;
}
inline int gemini_server_pause_ms(int configured_ms) {
    return gemini_pause_ms(configured_ms) + 350;
}

inline void keep_continuation_prefix(std::vector<int16_t>& pcm, bool allow, bool waiting_for_wake_asr = false) {
    const size_t lead = allow ? (waiting_for_wake_asr ? 480 : 220) * 16 : 0;
    if (pcm.size() > lead) pcm.erase(pcm.begin(), pcm.end() - lead);
}

inline bool awaiting_live_answer(int64_t closed_ms, int64_t model_ms, int64_t now_ms) {
    return closed_ms > 0 && model_ms < closed_ms && now_ms >= closed_ms &&
           now_ms - closed_ms <= 8000;
}
} // namespace openstation
