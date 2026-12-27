#pragma once
#include "assistant/factory_speech.hpp"
#include <algorithm>

namespace openstation {
// The two local decoders share a pending intent. Only the original stream
// determines VAD. The renderer is always checked before either can act.
class FactoryDetection {
    using Word = FactorySpeech::Word;
    std::array<int64_t, FactorySpeech::Count> until_{};
    static bool stop(Word w) { return w==Word::Stop || w==Word::Enough; }
    static bool light(Word w) { return w==Word::LightOn || w==Word::LightOff; }
public:
    Word pending = Word::Count;
    int64_t due = 0;
    bool enhanced = false;
    uint64_t epoch = 0;
    void reset() { pending=Word::Count; }
    void offer(Word w, uint64_t generation, int64_t end_ms, bool clean) {
        // Play has no standalone action. It must not occupy the only slot
        // during the 50 ms echo look-ahead or swallow a following Stop.
        if (w==Word::Count || w==Word::Play || end_ms<until_[w]) return;
        if (pending==w) {
            if (!clean) enhanced=false;
            return;
        }
        // Never delay an existing control or the wake word for a light.
        if (light(pending)) {
            if (light(w)) { reset(); return; }
        } else if (pending!=Word::Count && (!stop(w) || stop(pending))) return;
        pending=w;
        enhanced=clean;
        epoch=generation;
        due=end_ms+50;
    }
    template<class Echo,class Route>
    void deliver(int64_t now, Echo echoed, Route route) {
        if (pending==Word::Count || now<due) return;
        const Word w=pending;
        reset();
        if (now-due>240 || echoed(w,epoch)) return;
        // The loudspeaker can contaminate the verb and invert polarity.
        if (light(w) && echoed(w==Word::LightOn ? Word::LightOff : Word::LightOn,epoch)) return;
        if (!route(w,epoch,enhanced)) return;
        // A veto or an unrelated sound while idle must not impose another
        // 650/1200 ms blackout on a valid user command.
        until_[w]=now+(w==Word::Wake ? 1200 : 650);
        if (stop(w)) until_[Word::Stop]=until_[Word::Enough]=until_[w];
    }
};
// In idle, a detected suffix may be part of a longer sentence. Require one
// confident, short utterance. The VAD already waits 20 frames to end speech.
// Only the primary microphone has a VAD. Media and replies use the direct path.
class StandaloneVolume {
    using Word = FactorySpeech::Word;
    Word candidate_ = Word::Count;
    unsigned frames_ = 0, peak_at_ = 0, strong_ = 0;
    float peak_ = 0;
    bool veto_ = false;
    unsigned quiet_frames_ = 0;
    // Already smoothed scores at 10 ms. Count one continuous, early pulse
    // inside confirmed speech, including frames below the command threshold.
    struct QuietShape {
        unsigned first = 0, last = 0, support = 0, core = 0, peak_at = 0;
        float peak = 0;
        void add(unsigned frame, float score) {
            if (score < .20f) return;
            if (score > peak) { peak = score; peak_at = frame; }
            if (!first) first = frame;
            last = frame;
            ++support;
            if (score >= .35f) ++core;
        }
        bool isolated(unsigned total, unsigned peak) const {
            return total >= 30 && total <= (support >= 30 ? 72u : 62u) && first <= 15 && support >= 20 &&
                   core >= 10 && last - first + 1 == support &&
                   peak <= 38 && total - peak <= 30 && total - last >= 4;
        }
    } shape_;
    // Keep a brief, isolated "тише" pulse even if VAD starts late. This
    // fallback can only lower the volume, never raise it or invoke a tool.
    struct Pulse {
        unsigned count = 0, gap = 0;
        float peak = 0;
        void add(float score) {
            gap = 0;
            ++count;
            peak = std::max(peak, score);
        }
    } pulse_;
    unsigned guarded_ = 0;
public:
    static bool volume(Word w) { return w == Word::Louder || w == Word::Quieter; }
    void reset() { *this = {}; }

    Word observe(Word word, float score, FactoryVad::Phase phase, float quiet_score = 0,
                 FactorySpeech::QuietWindow* summary = nullptr) {
        if (guarded_) --guarded_;
        if (word != Word::Count && word != Word::Quieter) {
            guarded_ = 65;
            pulse_ = {};
        }
        if (word != Word::Count && !volume(word)) {
            veto_ = true;
            if (phase == FactoryVad::Phase::Quiet) { reset(); guarded_ = 65; }
            return word;
        }
        if (phase == FactoryVad::Phase::Talking) {
            if (!frames_ && word == Word::Quieter && pulse_.gap <= 3 && pulse_.count >= 6 && pulse_.peak >= .93f) {
                strong_ = pulse_.count;
                peak_ = pulse_.peak;
                peak_at_ = 1;
            }
            pulse_ = {};
            if (++frames_ > 90) veto_ = true;
            if (!veto_) shape_.add(frames_, quiet_score);
            if (!veto_ && volume(word)) {
                if (candidate_ != Word::Count && candidate_ != word) veto_ = true;
                candidate_ = word;
                if (score >= .80f) ++strong_;
                if (word == Word::Quieter) ++quiet_frames_;
                if (score > peak_) { peak_ = score; peak_at_ = frames_; }
            }
        } else if ((frames_ || veto_) && phase == FactoryVad::Phase::Quiet) {
            const bool short_quiet = candidate_ == Word::Quieter && peak_ >= .80f && quiet_frames_ >= 14 && strong_ >= 4 &&
                                     frames_ <= 60 && peak_at_ <= 40 && frames_ - peak_at_ <= 35;
            const bool compact = candidate_ != Word::Quieter || peak_ >= .98f ||
                                 (frames_ <= 82 && peak_at_ <= 50 &&
                                  (frames_ <= 62 || (peak_ >= .95f && shape_.first <= 22)));
            const bool normal = compact && peak_ >= .90f && strong_ >= 4 &&
                                peak_at_ <= 55 && frames_ - peak_at_ <= 45;
            // The real Quieter class must have won at least once. Never
            // promote subthreshold probabilities alone or a different class.
            const bool sustained = candidate_ == Word::Quieter && !guarded_ &&
                                   peak_ >= .609f && shape_.isolated(frames_, peak_at_);
            const auto result = !veto_ && (normal || short_quiet || sustained) ? candidate_ : Word::Count;
            if (summary && shape_.peak >= .35f)
                *summary = {frames_, shape_.first, shape_.last, shape_.support, shape_.core,
                            static_cast<unsigned>(shape_.peak * 1000), shape_.peak_at, guarded_ != 0 || veto_};
            reset();
            guarded_ = 65;
            return result;
        } else if (!frames_ && !guarded_ && !veto_) {
            if (word == Word::Quieter && score >= .80f) {
                if (pulse_.gap > 2) pulse_ = {};
                pulse_.add(score);
            } else if (pulse_.count && ++pulse_.gap >= 30) {
                const bool isolated = phase == FactoryVad::Phase::Quiet &&
                    pulse_.count >= 8 && pulse_.count <= 32 && pulse_.peak >= .93f;
                pulse_ = {};
                if (isolated) { guarded_ = 65; return Word::Quieter; }
            }
        }
        return Word::Count;
    }
};

} // namespace openstation
