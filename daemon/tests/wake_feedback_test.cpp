#include "hw/wake_feedback.hpp"
#include <cassert>
#include <cstdio>

int main(int argc, char**) {
    auto& pcm = openstation::wake_feedback_pcm();
    assert(pcm.size() == 2 * 12720 && pcm.front() == 0 && pcm.back() == 0);
    int peak = 0;
    for (size_t i = 0; i < pcm.size(); i+=2) {
        assert(pcm[i] == pcm[i+1]);
        peak = std::max(peak, std::abs(int(pcm[i])));
        if (i > 0) assert(std::abs(pcm[i] - pcm[i-2]) < 335);
    }
    assert(peak > 3300 && peak < 4400);
    if (argc > 1) std::fwrite(pcm.data(), sizeof(int16_t), pcm.size(), stdout);
}
