#pragma once

#include "assistant/factory_vad.hpp"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace openstation {

// This local worker has no access to the network or account credentials.
// Inputs are 16 kHz local VQE PCM and a separate digital speaker reference.
class FactorySpeech {
public:
    enum Word { Stop, Enough, Louder, Quieter, Pause, Next, Previous, Play, Wake, LightOn, LightOff, Count };
    using Callback = std::function<bool(Word, uint64_t)>;
    ~FactorySpeech() { stop(); }
    void start(Callback callback);
    void stop();
    bool loading() const { return loading_.load(); }
    bool ready() const { return ready_.load(); }
    bool supports(bool alternate) const {
        return ready_ && (alternate ? alternate_ready_.load() : primary_ready_.load());
    }
    void feed(const int16_t* pcm, size_t count, uint64_t epoch, bool reference, bool alternate = false,
              const int16_t* enhanced = nullptr, bool standalone_volume = false);
    bool echoed(Word word, uint64_t epoch) const;
    int peak(Word w) const { return peak_[w].load(); }
    bool talking() const { return vad_phase_.load() == FactoryVad::Phase::Talking; }
    FactoryVad::Phase phase() const { return vad_phase_.load(); }
    // A single snapshot avoids a false quiet interval at Starting -> Talking.
    bool speech_or_onset() const { return vad_phase_.load() != FactoryVad::Phase::Quiet; }
    uint64_t starts() const { return starts_.load(); }
    uint64_t ends() const { return ends_.load(); }
    uint64_t frames() const { return frames_.load(); }
    uint64_t hits() const { return hits_.load(); }
    uint64_t echoes() const { return echoes_.load(); }
    uint64_t drops() const { return drops_.load(); }
    uint64_t mic_drops() const { return mic_drops_.load(); }
    uint64_t mic_lost_ms() const { return mic_lost_.load()/16; }
    uint64_t clean_frames() const { return clean_frames_.load(); }
    uint64_t clean_hits() const { return clean_hits_.load(); }
    uint64_t clean_shed() const { return clean_shed_.load(); }
    uint64_t rejected() const { return rejected_.load(); }
    uint64_t accepted() const { return accepted_.load(); }
    // Process-lifetime counters only. No PCM, transcripts or event history.
    struct QuietWindow {
        unsigned duration = 0, first = 0, last = 0, support = 0, core = 0, peak = 0, peak_at = 0;
        bool guarded = false;
    };
    QuietWindow quiet_window() const {
        std::lock_guard<std::mutex> lock(mu_);
        return last_quiet_;
    }
    struct VolumeStats {
        std::atomic<uint64_t> weak{0}, quiet{0}, starting{0}, talking{0};
        std::atomic<uint64_t> isolated{0}, echo{0}, rejected{0}, applied{0};
        void reset() { weak = quiet = starting = talking = isolated = echo = rejected = applied = 0; }
    };
    const VolumeStats& volume_stats(Word word) const { return volume_[word == Louder]; }
    int64_t queued_ms() const {
        std::lock_guard<std::mutex> guard(mu_);
        return mic_.pcm.size()/16;
    }
    int64_t lag_ms() const { return lag_.load(); }

private:
    struct Input {
        std::vector<int16_t> pcm, enhanced;
        bool clean_gap = true;
        int64_t end_ms = 0;
        uint64_t epoch = 0;
        bool alternate = false, gap = false, standalone_volume = false;
    };
    void run(Callback callback);

    std::thread worker_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    Input mic_, render_;
    bool quitting_ = false;
    std::atomic<bool> loading_{false};
    std::atomic<bool> ready_{false}, primary_ready_{false}, alternate_ready_{false};
    std::atomic<int> peak_[Count]{};
    VolumeStats volume_[2];
    QuietWindow last_quiet_;
    std::atomic<FactoryVad::Phase> vad_phase_{FactoryVad::Phase::Quiet};
    std::atomic<int64_t> lag_{0};
    std::atomic<uint64_t> starts_{0}, ends_{0}, frames_{0}, drops_{0}, hits_{0}, echoes_{0};
    std::atomic<uint64_t> mic_drops_{0}, mic_lost_{0}, clean_frames_{0}, clean_hits_{0};
    std::atomic<uint64_t> clean_shed_{0}, rejected_{0}, accepted_{0};
    uint64_t reference_epoch_ = 0;
    std::array<int64_t, Count> reference_until_{};
};

} // namespace openstation
