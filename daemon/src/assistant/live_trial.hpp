#pragma once

#include "assistant/wake_recovery_policy.hpp"
#include <algorithm>
#include <cstdint>
#include <string>

namespace openstation::live_v3 {

// A queued sample outside this conservative quiet range may be an
// untranscribed correction. Never use a quiet block to prove speech.
inline bool quiet_frame(const int16_t* pcm, size_t count) {
    if (!pcm || !count || count > 320) return false;
    int64_t power = 0;
    for (size_t i=0; i<count; ++i) {
        const int v = pcm[i];
        if (v>260 || v< -260) return false;
        power += v*v;
    }
    return power <= int64_t(count)*48*48;
}

// Sending a saved prefix over RTP costs its full duration. Retain the
// complete detected signal, 200 ms of margin, at least the last 700 ms
// and every sample after the wake. Uncertain or noisy data is kept.
inline size_t quiet_prefix(const int16_t* pcm, size_t count) {
    constexpr size_t block=320, margin=10*block, keep=35*block;
    if (!pcm || count<=keep) return 0;
    size_t i=0;
    for (; i+block<=count && i<16000+margin; i+=block) {
        if (!quiet_frame(pcm+i,block)) break;
    }
    const size_t safe=i>margin ? i-margin : 0;
    return std::min({safe,(count-keep)/block*block,40*block});
}

// One explicitly requested trial or primary voice turn.
class Trial {
public:
    static constexpr int64_t setup_ms = 4800;
    static constexpr int64_t wake_ms = 5000;
    static constexpr int64_t grace_ms = 480;
    static constexpr int64_t limit_ms = 75000;
    static constexpr size_t frame_samples = 320;
    explicit Trial(int64_t start) : start_(start) {}

    bool untouched() const { return !claimed_; }
    bool has_input() const { return sent_ms_ > 0; }
    void claim() { claimed_ = true; }
    bool ready() const { return ready_; }
    bool question() const { return question_; }
    bool replying() const { return answering_; }
    bool awaiting_tool() const { return delegated_; }
    void preroll(size_t samples) { preroll_ms_ = static_cast<int64_t>((samples+15)/16); }
    // Both checks matter: the wall clock can run ahead of RTP during
    // startup, while the asynchronous VAD can lag the actual PCM.
    bool heard_through(int64_t activity, const int16_t* tail, size_t count) const {
        if (!sent_ms_ || sent_ms_ < preroll_ms_ + std::max<int64_t>(0,activity-start_)) return false;
        if (count && !tail) return false;
        for (size_t i=0; i<count; i+=frame_samples)
            if (!quiet_frame(tail+i, std::min(frame_samples,count-i))) return false;
        return true;
    }
    bool ready_at(int64_t now) {
        if (ready_ || now < start_ || setup_expired(now)) return false;
        ready_ = true;
        next_pcm_ = now;
        ready_ms_ = now;
        return true;
    }
    bool setup_expired(int64_t now) const { return !ready_ && now - start_ >= setup_ms; }
    bool due(int64_t now) const { return ready_ && !answering_ && now >= next_pcm_; }
    void before_write(int64_t now) {
        claim();
        sent_ms_ += 20;
        // Keep real time after a scheduling delay. Never burst a 100 ms
        // capture batch into the small WebRTC input FIFO.
        next_pcm_ = std::max(next_pcm_ + 20, now + 15);
    }
    int poll_wait(int64_t now) const {
        return !ready_ || answering_ ? 15 : static_cast<int>(std::clamp<int64_t>(next_pcm_ - now,1,15));
    }
    void transcript(const std::string& text, const std::string& names) {
        if (question_ || !claimed_ || text.empty()) return;
        if (text.find_first_of("0123456789") != std::string::npos) { question_ = true; return; }
        SentencePieceTokenizer tokenizer;
        const auto spoken = tokenizer.normalize_spoken_phrase(text);
        if (spoken.empty() || wake_address_only(text,names)) return;
        // A data-channel delta may split the wake name in the middle.
        for (const char* n : {"алиса","алис","яндекс"}) {
            if (std::string(n).rfind(spoken,0)==0) return;
        }
        question_ = true;
    }
    bool answer(int64_t now) {
        if (!question_) return false;
        answering_ = true;
        if (!delegated_) awaiting_result_ = false;
        last_output_ = now;
        return true;
    }
    void delegate(int64_t now) {
        claim();
        if (!answer(now)) return;
        delegated_ = true;
        delivery_deadline_ = now+18000;
        ended_ = false;
    }
    void tool_complete(int64_t now) {
        if (!delegated_) return;
        delegated_ = false;
        ended_ = false;
        last_output_ = now;
        // A preamble is not the final answer. Wait for more output, with
        // a finite deadline even when the provider never sends an answer.
        awaiting_result_ = true;
        delivery_deadline_ = now+12000;
    }
    void turn_end(int64_t now) {
        if (!answering_ || delegated_ || awaiting_result_) return;
        ended_ = true;
        last_output_ = now;
    }
    // Onset at the edge of five seconds can become confirmed speech
    // slightly later. Continuous background energy earns no extra turns.
    bool seal_capture(int64_t now, int64_t last_voice, bool onset) const {
        if (now-start_ >= 30000) return true;
        if (now-start_ < wake_ms) return false;
        if (onset && now-start_ < wake_ms+grace_ms) return false;
        return now-last_voice >= 350;
    }
    bool wait_over(int64_t now, int64_t last_voice, bool onset) const {
        if (now-start_ >= limit_ms) return true;
        if (delegated_ || awaiting_result_) return now >= delivery_deadline_;
        if (!ready_ || answering_) return false;
        if (question_) return now-last_voice >= 14000 && now-ready_ms_ >= 14000;
        if (!seal_capture(now,last_voice,onset)) return false;
        // Capturing for five seconds and delivering buffered audio are
        // separate clocks. Only bytes captured in time may drain afterwards.
        const auto through=preroll_ms_+std::max<int64_t>(0,last_voice-start_);
        const bool delivered=sent_ms_ >= through+700;
        return delivered || now-ready_ms_ >= through+1800;
    }
    // turn.done travels separately from RTP. Drain the final audio and
    // leave room for the first packet of a short reply.
    bool drained(int64_t now, bool played, bool fifo) const {
        if (!answering_ || delegated_ || awaiting_result_ || !played || fifo) return false;
        return now - last_output_ >= (ended_ ? 620 : 2300);
    }
private:
    int64_t start_, next_pcm_ = 0, last_output_ = 0;
    int64_t ready_ms_=0, preroll_ms_=0, sent_ms_=0, delivery_deadline_=0;
    bool awaiting_result_=false;
    bool claimed_ = false, ready_ = false, question_ = false;
    bool answering_ = false, delegated_ = false, ended_ = false;
};

// Keep the last accepted input boundary independent of playback and of
// the decision to stop sending RTP. A later onset permanently vetoes a write.
class ActionBoundary {
public:
    // The final or the local cutoff may precede the tool request. Retain
    // the earliest boundary, not the last detected syllable at dispatch.
    void watch(int64_t activity) {
        if (watching_) return;
        watching_ = true;
        activity_ = activity;
    }
    void seal(const Trial& turn, int64_t activity, bool onset, const int16_t* tail, size_t count) {
        if (sealed_) return;
        watch(activity);
        observe(activity,onset);
        sealed_ = true;
        if (!turn.heard_through(activity,tail,count)) blocked_ = true;
    }
    void observe(int64_t activity, bool onset) {
        if (watching_ && (onset || activity > activity_)) blocked_ = true;
    }
    bool blocked() const { return blocked_; }
    bool settled(int64_t now) const { return sealed_ && !blocked_ && now-activity_ >= 350; }
    int64_t activity() const { return activity_; }
private:
    int64_t activity_ = 0;
    bool watching_ = false, sealed_ = false, blocked_ = false;
};

} // namespace openstation::live_v3
