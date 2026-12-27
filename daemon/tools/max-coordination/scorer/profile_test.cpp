#include "profile.hpp"
#include <cassert>
#include <cstdio>

int main() {
    using namespace scorer;
    const char* args[] = {"ca-scorer", "--synthetic", "--extra"};
    assert(parse(2, args) == Mode::synthetic);
    assert(parse(1, args) == Mode::invalid && parse(3, args) == Mode::invalid);
    args[1] = "--hybrid";
    assert(parse(2, args) == Mode::hybrid);
    args[1] = "--approval";
    assert(parse(2, args) == Mode::approval);
    args[1] = "--serve";
    assert(parse(2, args) == Mode::invalid);
    args[1] = "--check";
    assert(parse(2, args) == Mode::check);

    assert(supported(apk_bytes, expected_build));
    assert(!supported(apk_bytes - 1, expected_build));
    auto other = expected_build;
    other[0] ^= 1;
    assert(!supported(apk_bytes, other));
    const int wake[] = {1, 0, 0, 0, 1, 0};
    const int bnr[] = {1, 0, 0, 1, 1, 0};
    assert(required_channels(wake, true) && required_channels(bnr, false));
    assert(!required_channels(wake, false) && !required_channels(bnr, true));
    assert(!required_channels(nullptr, false));

    static std::int16_t data[2 * blocks_per_trial * samples_per_block];
    assert(!valid_fixture(nullptr, trial_bytes));
    assert(!valid_fixture(data, sizeof(data)));
    std::uint32_t seed = 0x44aa;
    for (std::size_t i = 0; i < sizeof(data) / 6; ++i) {
        const int x = noise(seed) + (i % (4*rate) == rate ? 500 : 0);
        data[3*i] = data[3*i+1] = static_cast<std::int16_t>(x);
        data[3*i+2] = static_cast<std::int16_t>(2*x);
    }
    assert(valid_fixture(data, trial_bytes) && valid_fixture(data, sizeof(data)));
    assert(!valid_fixture(data, trial_bytes - 1) && !valid_fixture(data, sizeof(data) + 1));
    data[2] ^= 1;
    assert(!valid_fixture(data, trial_bytes));
    data[2] ^= 1;
    data[3*rate+1] ^= 1;
    assert(!valid_fixture(data, trial_bytes));
    data[3*rate+1] ^= 1;
    data[0]++; data[1]++; data[2] += 2;
    assert(!valid_fixture(data, trial_bytes)); // bad preamble
    data[0]--; data[1]--; data[2] -= 2;
    data[3*rate]++; data[3*rate+1]++; data[3*rate+2] += 2;
    assert(valid_fixture(data, trial_bytes) && !valid_fixture(data, sizeof(data)));
    std::puts("Profile, CLI and synthetic framing checks passed");
}
