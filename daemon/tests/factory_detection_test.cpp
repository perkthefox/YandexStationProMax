#include "assistant/factory_detection.hpp"
#include "assistant/factory_light.hpp"
#include <cassert>
using namespace openstation;
static void test_light() {
    using Word = FactorySpeech::Word;
    FactoryLight detector;
    std::vector<Word> seen;
    auto frames = [&](int n, int label, float score, bool speech=true, bool other=false, float voice=0) {
        float p[22]{};
        p[label] = score;
        while (n--) {
            auto f = detector.step(p, speech, other, voice);
            if (f.word != Word::Count) seen.push_back(f.word);
        }
    };
    auto pause = [&]() { frames(70, 0, 1, false); };
    auto verb = [&](int code) { frames(8, code, .90f); frames(16, 0, 1.f); };
    auto light = [&]() { frames(8, 20, .92f); };
    for (int code : {18, 19}) {
        detector.reset();
        verb(code);
        light();
        assert(seen.empty()); // wait for the utterance to finish
        pause();
        assert(seen.size() == 1 && seen[0] == (code == 18 ? Word::LightOn : Word::LightOff));
        seen.clear();
    }
    verb(18); pause(); light(); pause();
    light(); verb(19); pause();
    verb(19); frames(8,21,.99f); light(); pause();
    verb(18); frames(8,20,.62f); pause();
    verb(18); verb(19); light(); pause();
    verb(19); frames(70,0,1.f); light(); pause();
    verb(18); light(); frames(50,0,1.f); pause(); // trailing room or other speech
    verb(18); detector.reset(); light(); pause();
    verb(18); frames(1,0,1.f,true,true); light(); pause();
    frames(56,0,1.f,false,false,.6f); verb(19); light(); pause(); // prolonged weak prefix
    assert(seen.empty());

    // Render/auxiliary streams have no confirmed speech. They compute echo
    // scores for the same pair but cannot issue an action.
    detector.reset();
    frames(8, 18, .99f, false);
    frames(16, 0, 1, false);
    frames(7, 20, .9f, false);
    float p[22]{};
    p[20] = .9f;
    const auto rendered = detector.step(p, false, false, 0);
    assert(rendered.on > .8f && rendered.off == 0 && rendered.word == Word::Count);
    pause();
    assert(seen.empty());

    FactoryDetection gate;
    Word echo = Word::LightOn;
    auto deliver = [&](int64_t time) {
        gate.deliver(time, [&](Word word, uint64_t) { return word == echo; },
                     [&](Word w, uint64_t, bool) { seen.push_back(w); return true; });
    };
    gate.offer(Word::LightOn,1,100,false); deliver(150);
    gate.offer(Word::LightOff,1,200,false); deliver(250);
    assert(seen.empty()); // veto either polarity in the speaker reference
    echo = Word::Count;
    gate.offer(Word::LightOn,1,300,false);
    gate.offer(Word::Wake,1,310,true); deliver(365);
    gate.offer(Word::LightOff,1,400,false);
    gate.offer(Word::Stop,1,410,true); deliver(460);
    gate.offer(Word::Quieter,1,500,false);
    gate.offer(Word::LightOn,1,510,false); deliver(560);
    assert((seen == std::vector<Word>{Word::Wake,Word::Stop,Word::Quieter}));
    gate.offer(Word::LightOn,1,700,false); deliver(750);
    gate.offer(Word::LightOn,1,780,false); deliver(840);
    assert(seen.size() == 4 && seen.back() == Word::LightOn);
}

static void test_standalone_volume() {
    using Word = FactorySpeech::Word;
    using Phase = FactoryVad::Phase;
    StandaloneVolume gate;
    auto frames = [&](unsigned n, Word w=Word::Count, float score=0) {
        while (n--) assert(gate.observe(w, score, Phase::Talking) == Word::Count);
    };
    auto end = [&]() { return gate.observe(Word::Count, 0, Phase::Quiet); };
    for (Word w : {Word::Louder, Word::Quieter}) {
        assert(gate.observe(w, .99f, Phase::Starting) == Word::Count);
        assert(end() == Word::Count); // VAD did not confirm the onset
        frames(25);
        frames(9,w,.95f);
        frames(25); // includes the 20-frame VAD tail
        assert(end() == w);
        assert(end() == Word::Count);
        frames(9,w,.82f); assert(end() == Word::Count);
        frames(2,w,.99f); assert(end() == Word::Count);
        frames(58); frames(8,w,.96f); assert(end() == Word::Count);
        frames(8,w,.96f); frames(51); assert(end() == Word::Count);
        frames(8,w,.96f); gate.reset(); assert(end() == Word::Count);
    }
    frames(8,Word::Louder,.95f);
    frames(8,Word::Quieter,.95f);
    assert(end() == Word::Count);
    for (Word other : {Word::Wake, Word::Stop, Word::LightOn, Word::Next}) {
        frames(8,Word::Louder,.95f);
        assert(gate.observe(other, 0, Phase::Talking) == other);
        assert(end() == Word::Count);
    }
}

static void test_soft_quieter() {
    using Word = FactorySpeech::Word;
    using Phase = FactoryVad::Phase;
    StandaloneVolume gate;
    auto frames = [&](Phase phase, int n, Word w=Word::Count, float confidence=0) {
        while (n--) assert(gate.observe(w,confidence,phase) == Word::Count);
    };
    auto end = [&]() { return gate.observe(Word::Count,0,Phase::Quiet); };

    // The strongest frames fell in the 200 ms VAD onset window.
    frames(Phase::Starting,8,Word::Quieter,.96f);
    frames(Phase::Talking,2,Word::Quieter,.82f);
    frames(Phase::Talking,20);
    assert(end() == Word::Quieter);
    // A soft plateau is evidence only for a short isolated utterance.
    gate.reset();
    frames(Phase::Talking,12);
    frames(Phase::Talking,15,Word::Quieter,.84f);
    frames(Phase::Talking,18);
    assert(end() == Word::Quieter);
    gate.reset();
    frames(Phase::Talking,45);
    frames(Phase::Talking,15,Word::Quieter,.84f);
    frames(Phase::Talking,20);
    assert(end() == Word::Count);
    gate.reset();
    frames(Phase::Talking,15,Word::Louder,.84f);
    assert(end() == Word::Count);

    // High-confidence isolated pulse with no VAD, never before the guard ends.
    gate.reset();
    frames(Phase::Quiet,10,Word::Quieter,.96f);
    frames(Phase::Quiet,29);
    assert(end() == Word::Quieter);
    frames(Phase::Quiet,11,Word::Quieter,.97f);
    frames(Phase::Quiet,40);
    gate.reset();
    frames(Phase::Quiet,12,Word::Louder,.99f);
    frames(Phase::Quiet,35);
    gate.reset();
    frames(Phase::Quiet,7,Word::Quieter,.99f);
    frames(Phase::Quiet,35);
    frames(Phase::Quiet,15,Word::Quieter,.88f);
    frames(Phase::Quiet,35);
    frames(Phase::Quiet,12,Word::Quieter,.99f);
    assert(gate.observe(Word::Wake,0,Phase::Quiet) == Word::Wake);
    frames(Phase::Quiet,40);
    gate.reset();
    frames(Phase::Quiet,12,Word::Quieter,.99f);
    gate.reset();
    frames(Phase::Quiet,35);
}

static void test_sustained_quieter() {
    using Word = FactorySpeech::Word;
    using Phase = FactoryVad::Phase;
    // Keep the installed .609 class boundary. A prefix, suffix, gap or
    // competing command must not be rescued by many weak frames.
    auto sample = [](int prefix, int count, int tail, float peak,
                     bool split=false, Word other=Word::Count) {
        StandaloneVolume gate;
        for (int i=0; i<prefix+count+tail; ++i) {
            const bool mid = i == prefix + count/2;
            float q = i >= prefix && i < prefix + count ? .42f : 0;
            if (mid) q = peak;
            if (split && i == prefix + 5) q = 0;
            const auto word = q >= .609f ? Word::Quieter :
                              i == prefix + 2 ? other : Word::Count;
            const auto result = gate.observe(word, word == Word::Quieter ? q : 0, Phase::Talking, q);
            assert(result == (word == other ? other : Word::Count));
        }
        return gate.observe(Word::Count,0,Phase::Quiet);
    };
    assert(sample(8,23,11,.613f) == Word::Quieter);
    assert(sample(10,36,13,.616f) == Word::Quieter);
    assert(sample(10,36,13,.608f) == Word::Count);
    assert(sample(8,15,11,.615f) == Word::Count);
    assert(sample(8,23,11,.614f,true) == Word::Count);
    assert(sample(8,23,11,.614f,false,Word::Wake) == Word::Count);
    assert(sample(18,26,16,.702f) == Word::Count);
    assert(sample(8,23,39,.613f) == Word::Count);
    StandaloneVolume no_vad;
    for (int i=0; i<80; ++i) {
        const auto w = i == 16 ? Word::Quieter : Word::Count;
        const auto q = i == 16 ? .614f : i < 32 ? .42f : 0.f;
        assert(no_vad.observe(w, q, Phase::Quiet, q) == Word::Count);
    }
}

int main() {
    test_sustained_quieter();
    test_soft_quieter();
    test_standalone_volume();
    test_light();
    using Word=FactorySpeech::Word;
    FactoryDetection gate;
    int seen=0;
    bool echo=false,allowed=true,clean=false;
    Word word=Word::Count;
    auto pump=[&](int64_t t) {
        gate.deliver(t,[&](Word,uint64_t){return echo;},
            [&](Word w,uint64_t generation,bool assisted) {
                assert(generation==3);
                word=w;clean=assisted;++seen;
                return allowed;
            });
    };
    gate.offer(Word::Stop,3,100,true);
    gate.offer(Word::Stop,3,120,false);
    pump(149);
    assert(!seen);
    pump(150);
    assert(seen==1 && word==Word::Stop && !clean);
    gate.offer(Word::Enough,3,155,true);
    pump(205);
    assert(seen==1);
    gate.offer(Word::Play,3,900,false);
    gate.offer(Word::Next,3,900,false);
    gate.offer(Word::Enough,3,930,true);
    pump(980);
    assert(seen==2 && clean && word==Word::Enough);
    echo=true;
    gate.offer(Word::Wake,3,1400,true);
    pump(1450);
    assert(seen==2);
    echo=false;
    gate.offer(Word::Wake,3,1600,false);
    pump(1650);
    assert(seen==3 && !clean && word==Word::Wake);
    gate.offer(Word::Wake,3,1700,true);
    pump(1750);
    assert(seen==3);
    allowed=false;
    gate.offer(Word::Louder,3,1800,false);
    pump(1850);
    assert(seen==4);
    allowed=true;
    gate.offer(Word::Louder,3,1930,true);
    pump(1980);
    assert(seen==5 && clean && word==Word::Louder);
    gate.offer(Word::Quieter,3,2050,true);
    gate.reset();
    pump(2400);
    gate.offer(Word::Previous,3,2800,true);
    pump(3150);
    assert(seen==5);
}
