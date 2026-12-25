// Device-only streaming test. Uses local 16 kHz mono s16le fixtures.
// No microphone, speaker, network, or assistant session.
#include "assistant/factory_speech.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <string>

using namespace std::chrono_literals;
using openstation::FactorySpeech;
using Clock = std::chrono::steady_clock;

static std::vector<int16_t> read_pcm(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::vector<int16_t> data;
    int16_t v;
    while (in.read(reinterpret_cast<char*>(&v), sizeof(v))) data.push_back(v);
    return data;
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const auto base = std::string(argv[1]) + "/";
    auto background = read_pcm(base + "background.pcm");
    if (background.empty()) return 2;
    struct Case { const char* file; FactorySpeech::Word expected; bool echo; };
    const Case cases[] = {
        {"stop", FactorySpeech::Stop, false}, {"enough", FactorySpeech::Enough, false},
        {"alice_stop", FactorySpeech::Stop, false}, {"jarvis_stop", FactorySpeech::Stop, false},
        {"stop", FactorySpeech::Count, true}, {"enough", FactorySpeech::Count, true},
        {"louder", FactorySpeech::Louder, false}, {"quieter", FactorySpeech::Quieter, false},
        {"next", FactorySpeech::Next, false}, {"prev", FactorySpeech::Previous, false},
        {"pause", FactorySpeech::Pause, false},
        {"louder", FactorySpeech::Count, true}, {"quieter", FactorySpeech::Count, true},
        {"alice", FactorySpeech::Count, true},
        {"alice", FactorySpeech::Wake, false}, {"other", FactorySpeech::Wake, false},
        {"alice_music", FactorySpeech::Wake, false}, {"jarvis_music", FactorySpeech::Count, false},
        {"background", FactorySpeech::Count, false},
    };
    FactorySpeech detector;
    std::atomic<int> names{0};
    std::atomic<int> hits{0}, word{-1}, delay{-1};
    std::atomic<uint64_t> current{0};
    std::atomic<int64_t> end{0};
    auto millis = [] { return std::chrono::duration_cast<std::chrono::milliseconds>(
        Clock::now().time_since_epoch()).count(); };
    detector.start([&](FactorySpeech::Word w, uint64_t epoch) {
        if (w == FactorySpeech::Wake) { ++names; return; }
        word = epoch == current ? static_cast<int>(w) : -1;
        delay = static_cast<int>(millis() - end);
        ++hits;
    });
    for (int i = 0; i < 200 && !detector.ready(); ++i) std::this_thread::sleep_for(50ms);
    if (!detector.supports(false) || !detector.supports(true)) return 3;
    int failures = 0;
    for (const auto& test : cases) {
        auto input = read_pcm(base + test.file + ".pcm");
        if (input.empty()) return 2;
        int peak = 0;
        for (auto v : input) peak = std::max(peak, std::abs(int(v)));
        auto last = std::find_if(input.rbegin(), input.rend(), [peak](int v) { return std::abs(v) > peak / 50; });
        if (last == input.rend()) return 2;
        const auto speech_end = last.base() - input.begin();
        std::vector<int16_t> pcm(8000);
        pcm.insert(pcm.end(), input.begin(), input.end());
        pcm.resize(pcm.size() + 8000);
        ++current;
        hits = names = 0;
        const bool alt = std::string(test.file) == "other";
        const auto starts = detector.starts(), ends = detector.ends();
        delay = -1;
        const auto echoes = detector.echoes();
        const auto start = Clock::now();
        end = millis() + 500 + speech_end / 16;
        for (size_t i = 0; i < pcm.size(); i += 320) {
            const size_t n = std::min<size_t>(320, pcm.size() - i);
            int16_t ref[320];
            for (size_t j = 0; j < n; ++j)
                ref[j] = test.echo ? pcm[i+j] : background[(i+j) % background.size()];
            std::this_thread::sleep_until(start + std::chrono::microseconds((i+n)*1000/16));
            detector.feed(ref, n, current, true, alt);
            detector.feed(pcm.data()+i, n, current, false, alt);
        }
        std::this_thread::sleep_for(100ms);
        bool ok = test.expected == FactorySpeech::Count ? hits == 0 :
            (hits == 1 && word == test.expected && delay >= -50 && delay < 350);
        if (test.expected == FactorySpeech::Wake) ok = names == 1 && hits == 0;
        if (test.echo) ok &= detector.echoes() > echoes && names == 0;
        if (test.expected == FactorySpeech::Wake || std::string(test.file) == "background")
            ok &= detector.starts() > starts && detector.ends() > ends;
        std::printf("names=%d vad=%llu/%llu lag=%lld drops=%llu ", names.load(),
                    static_cast<unsigned long long>(detector.starts()-starts),
                    static_cast<unsigned long long>(detector.ends()-ends),
                    static_cast<long long>(detector.lag_ms()), static_cast<unsigned long long>(detector.drops()));
        std::printf("%s %s echo=%d hits=%d end_to_stop_ms=%d\n",
                    ok ? "PASS" : "FAIL", test.file, test.echo, hits.load(), delay.load());
        std::fflush(stdout);
        if (!ok) ++failures;
    }
    detector.stop();
    return failures || detector.drops() ? 1 : 0;
}
