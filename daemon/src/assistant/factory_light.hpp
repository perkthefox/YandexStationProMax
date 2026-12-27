#pragma once

#include "assistant/factory_speech.hpp"
#include <algorithm>
#include <array>
#include <cmath>

namespace openstation {

// Max command graph, first head: 18/19 (on/off), 20 (light), 21 (TV).
// Frames are 10 ms. Score ordered words, never the isolated noun or verb.
class FactoryLight {
    using Word = FactorySpeech::Word;
    static constexpr int smooth = 8, window = 60;
    struct Verbs { float on, off; };
    std::array<std::array<float, 4>, smooth> recent_{};
    std::array<Verbs, window> verbs_{};
    size_t cursor_ = 0;
    int speaking_ = 0, blocked_ = 0, age_ = 0;
    int lead_ = 0, quiet_ = 0;
    Word pending_ = Word::Count;
    float peak_ = 0;

public:
    void reset() { *this = {}; }

    struct Output {
        float on = 0, off = 0;
        Word word = Word::Count;
    };

    Output step(const float (&p)[22], bool speech, bool competing, float voice) {
        const auto frame = cursor_++;
        std::copy_n(p + 18, 4, recent_[frame % smooth].begin());
        std::array<float, 4> mean{};
        for (const auto& row : recent_)
            for (size_t j = 0; j < mean.size(); ++j) mean[j] += row[j] / smooth;
        const auto [on, off, light, tv] = mean;
        const auto pos = frame % window;
        verbs_[pos] = {on, off};
        // An extended uncertain prefix (e.g. another word before the verb)
        // is not an isolated quick command. Do not alter the shared VAD.
        if (speech) {
            if (!speaking_ && lead_ >= 50) speaking_ = 200;
            speaking_ = std::min(speaking_ + 1, 200);
            lead_ = quiet_ = 0;
        } else {
            if (speaking_) { verbs_ = {}; recent_ = {}; }
            speaking_ = 0;
            if (voice >= .1f) quiet_ = 0;
            else if (quiet_ < 20) ++quiet_;
            if (quiet_ == 20) lead_ = 0;
            else if (lead_ || voice >= .5f) lead_ = std::min(lead_ + 1, 50);
        }
        if (blocked_ > 0) --blocked_;
        if (competing || tv >= .10f) {
            blocked_ = window;
            pending_ = Word::Count;
        }

        Output result;
        if (light >= .01f) {
            // Exclude overlapping smoothing windows. A single mixed frame is
            // not two words. Keep both verbs to reject ambiguous polarity.
            float a = 0, b = 0;
            for (int i = smooth; i < window; ++i) {
                const auto& verb = verbs_[(pos + window - i) % window];
                a = std::max(a, verb.on);
                b = std::max(b, verb.off);
            }
            // Also calculated for the render reference, even without VAD.
            result.on = std::sqrt(a * light);
            result.off = std::sqrt(b * light);
            if (!blocked_ && speech && speaking_ <= 110 && light >= .70f) {
                // In this frontend the on-verb peak is much lower than off.
                // Keep the installed off threshold and a strong noun gate.
                Word choice = Word::Count;
                if (a > 3*b && result.on >= .36f) choice = Word::LightOn;
                if (b > 3*a && result.off >= .724f) choice = Word::LightOff;
                if (choice != Word::Count && (pending_ == Word::Count || light > peak_)) {
                    pending_ = choice;
                    age_ = 0;
                    peak_ = light;
                }
            }
        }
        // Allow a short tail, but don't apply an unfinished request such as
        // “выключи свет в спальне” to the station's own room.
        if (pending_ != Word::Count) {
            ++age_;
            if (age_ > 45) pending_ = Word::Count;
            else if (!speech && age_ >= smooth) {
                result.word = pending_;
                pending_ = Word::Count;
                blocked_ = window;
            }
        }
        return result;
    }
};

} // namespace openstation
