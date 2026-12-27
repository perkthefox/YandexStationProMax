#pragma once

#include <atomic>
#include <cstdint>

namespace openstation {

// Independent sources may overlap. Only the first start and the last stop
// change the effective output. Nothing here is saved to the user's config.
class AlarmOutput {
public:
    enum Source : unsigned { Local = 1, Android = 2 };

    bool update(Source source, bool on) {
        const unsigned bit = source;
        const unsigned old = on ? bits_.fetch_or(bit) : bits_.fetch_and(~bit);
        return on ? old == 0 : old == bit;
    }
    bool active() const { return bits_.load() != 0; }
    bool android_active() const { return (bits_.load() & Android) != 0; }

    // A real native alarm has its own level in the SDK. With media muted,
    // open just the speaker amplifiers at a low, capped gain for that ring.
    // Never raise the saved volume, the media stream or an unrelated sound.
    int speaker_gain(int media, int cap) const {
        return media == 0 && android_active() && native_minute.load() >= 0
            ? (cap < 10 ? cap : 10) : media;
    }
    std::atomic<int> native_minute{-1};

private:
    std::atomic<unsigned> bits_{0};
};

// Android briefly pauses and resumes the player when it loops the alarm
// sound. Hold only a recently observed alarm, including on query failure.
class AlarmStreamHold {
public:
    bool observe(bool playing, int64_t now_ms) {
        if (playing) until_ms_ = now_ms + 750;
        return now_ms < until_ms_;
    }
private:
    int64_t until_ms_ = 0;
};

} // namespace openstation
