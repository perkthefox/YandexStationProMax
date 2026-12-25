#pragma once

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
    enum Word { Stop, Enough, Louder, Quieter, Pause, Next, Previous, Play, Wake, Count };
    using Callback = std::function<void(Word, uint64_t)>;
    ~FactorySpeech() { stop(); }
    void start(Callback callback);
    void stop();
    bool loading() const { return loading_.load(); }
    bool ready() const { return ready_.load(); }
    bool supports(bool alternate) const {
        return ready_ && (alternate ? alternate_ready_.load() : primary_ready_.load());
    }
    void feed(const int16_t* pcm, size_t count, uint64_t epoch, bool reference, bool alternate = false);
    bool echoed(Word word, uint64_t epoch) const;
    int peak(Word w) const { return peak_[w].load(); }
    bool talking() const { return talking_.load(); }
    uint64_t starts() const { return starts_.load(); }
    uint64_t ends() const { return ends_.load(); }
    uint64_t frames() const { return frames_.load(); }
    uint64_t hits() const { return hits_.load(); }
    uint64_t echoes() const { return echoes_.load(); }
    uint64_t drops() const { return drops_.load(); }
    int64_t lag_ms() const { return lag_.load(); }

private:
    struct Input {
        std::vector<int16_t> pcm;
        int64_t end_ms = 0;
        uint64_t epoch = 0;
        bool alternate = false, gap = false;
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
    std::atomic<bool> talking_{false};
    std::atomic<int64_t> lag_{0};
    std::atomic<uint64_t> starts_{0}, ends_{0}, frames_{0}, drops_{0}, hits_{0}, echoes_{0};
    uint64_t reference_epoch_ = 0;
    std::array<int64_t, Count> reference_until_{};
};

} // namespace openstation
