#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace scorer {

constexpr char apk[] = "/system/priv-app/ServicesIosdk/ServicesIosdk.apk";
constexpr char library[] = "/system/priv-app/ServicesIosdk/ServicesIosdk.apk!/lib/arm64-v8a/libquasar_daemons.so";
constexpr char model[] = "local-ab1-tiny-husky-53";
constexpr std::size_t apk_bytes = 151845945;
constexpr std::size_t library_offset = 21528576;
constexpr std::size_t build_offset = 0x2e0;
constexpr std::uintptr_t anchor_offset = 0x1445818;
using BuildId = std::array<std::uint8_t, 20>;
constexpr BuildId expected_build = {
    0x7b, 0xb6, 0x01, 0x5e, 0xd1, 0x06, 0xc6, 0xec, 0xfa, 0x5d,
    0xe3, 0x6b, 0x77, 0xaa, 0xb7, 0x07, 0x9f, 0xa5, 0x60, 0x7f
};
constexpr int rate = 16000, frames = 320;
constexpr int ids[] = {0, 3, 4}; // logical OMNI, BNR, synchronized RAW
constexpr std::size_t samples_per_block = 3 * frames;
constexpr std::size_t blocks_per_trial = 4 * rate / frames;
constexpr std::size_t trial_bytes = blocks_per_trial * samples_per_block * sizeof(std::int16_t);

enum class Mode { invalid, check, synthetic, hybrid, approval };
inline Mode parse(int argc, const char* const argv[]) {
    if (argc != 2) return Mode::invalid;
    if (!std::strcmp(argv[1], "--approval")) return Mode::approval;
    if (!std::strcmp(argv[1], "--hybrid")) return Mode::hybrid;
    if (!std::strcmp(argv[1], "--check")) return Mode::check;
    if (!std::strcmp(argv[1], "--synthetic")) return Mode::synthetic;
    return Mode::invalid;
}

inline bool supported(std::size_t size, const BuildId& build) {
    return size == apk_bytes && build == expected_build;
}

inline bool required_channels(const int* channels, bool activation) {
    const int expected[] = {1, 0, 0, activation ? 0 : 1, 1, 0};
    return channels && std::equal(expected, expected + 6, channels);
}

inline int noise(std::uint32_t& seed) {
    seed = seed * 1664525u + 1013904223u;
    return static_cast<int>(seed >> 28) - 8;
}

// One or two complete, identically synthesized wake prompts. The generator
// puts a deterministic noise bed under the whole fixture, including padding.
// This is a format check, not proof of provenance. Never use real recordings.
inline bool valid_fixture(const std::int16_t* data, std::size_t bytes) {
    if (!data || (bytes != trial_bytes && bytes != 2 * trial_bytes)) return false;
    std::uint32_t seed = 0x44aa, previous = seed;
    constexpr std::size_t period = 4 * rate;
    bool signal = false;
    for (std::size_t i = 0; i < bytes / 6; ++i) {
        const auto* row = data + 3*i;
        const int dry = row[0] - noise(seed);
        const auto t = i % period;
        if (row[0] != row[1] || row[2] != std::clamp(2*row[0], -32768, 32767)) return false;
        if ((t < rate || t >= 3*rate) && dry != 0) return false;
        if (i >= period && dry != data[3*t] - noise(previous)) return false;
        signal |= dry > 64 || dry < -64;
    }
    return signal;
}
} // namespace scorer
