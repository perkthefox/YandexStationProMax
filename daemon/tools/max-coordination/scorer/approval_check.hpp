#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace scorer::approval {

// Only the preset IO SDK 3.367.25 arm64 image accepted by load_library().
// One-shot private process with networking, Binder and microphone access
// disabled. No live SDK instance, device ID, user data or remote request.
struct alignas(8) Source {
    std::uint8_t bytes[64];
};

// The platform C++ ABI passes a non-trivial shared result via x8.
// Do not pass an SDK allocation to our own C++ allocator at exit.
struct Shared {
    void* request;
    void* owner;
    ~Shared() {}
};
static_assert(sizeof(std::string) == 24 && sizeof(Shared) == 16 && sizeof(Source) == 64);

template <class T>
T field(const void* object, std::size_t offset) {
    T value;
    std::memcpy(&value, static_cast<const std::uint8_t*>(object) + offset, sizeof(T));
    return value;
}

inline bool inspect(const char* label, const void* options, bool expected) {
    if (!options) return false;
    const bool present = (field<std::uint32_t>(options, 0x10) & 2) != 0;
    const auto value = field<std::uint8_t>(options, 0x48);
    std::printf("%s approvalPresent=%d waitApproval=%u\n", label, present, static_cast<unsigned>(value));
    return present == expected && value == static_cast<unsigned>(expected);
}

inline bool check(std::uintptr_t base) {
    // Test the predicate on isolated copies, including a positive control.
    // These are not the settings of the running SDK.
    struct alignas(8) Settings { std::uint8_t data[0xf0]; };
    auto getDefaults = reinterpret_cast<Settings (*)()>(base + 0x2c2de68);
    auto hybridVoice = reinterpret_cast<bool (*)(const Settings*, bool)>(base + 0x2c36310);
    auto settings = getDefaults();
    if (settings.data[0] != 0 || settings.data[2] != 0 || settings.data[5] != 1 ||
        settings.data[0x81] != 1 || hybridVoice(&settings, false) || !hybridVoice(&settings, true))
        return false;
    settings.data[3] = 1; // hybrid_text_inputs
    const auto textOnly = hybridVoice(&settings, false);
    std::printf("tv.defaults onlineHybridVoice=0 fallbackHybridVoice=1 textOnlyHybridVoice=%d\n", textOnly);
    if (textOnly) return false;
    auto voiceOnly = getDefaults();
    voiceOnly.data[2] = 1; // hybrid_voice_inputs, only on this in-memory copy
    const auto voiceEnabled = hybridVoice(&voiceOnly, false);
    const auto defaults = getDefaults();
    const auto baseline = hybridVoice(&defaults, false);
    std::printf("voice.control onlineHybridVoice=%d freshDefaults=%d\n", voiceEnabled, baseline);
    if (!voiceEnabled || baseline) return false;

    // Reproduce construction only, stopping before any directive dispatch.
    // These are inert in-memory objects. The initial setting cannot establish
    // whether a later processing stage changes it for a live request.
    auto source = reinterpret_cast<Source (*)(const char*, std::size_t)>(base + 0x1b92e20);
    auto typeOf = reinterpret_cast<unsigned (*)(void*)>(base + 0x1b9dee8);
    auto action = reinterpret_cast<void (*)(void*, std::string*, std::string*)>(base + 0x1b89e1c);
    auto request = reinterpret_cast<Shared (*)(void*, void*, int, void*)>(base + 0x1b94940);
    auto kind = reinterpret_cast<unsigned (*)(void*)>(base + 0x1b9c2a8);
    auto options = reinterpret_cast<void* (*)(void*)>(base + 0x1b9ba98);

    Source event = source("", 0);
    const auto voice = typeOf(event.bytes + 0x38);
    if (voice != 2 || field<std::uint32_t>(&event, 0x30) != 1 ||
        field<std::uint32_t>(&event, 0x34) != 3) return false;
    std::string name("listen"), target("local_action");
    alignas(16) std::uint8_t directive[1024]{}, no_override[64]{};
    action(directive, &name, &target);
    const auto msg = request(directive, &event, voice, no_override);
    if (!msg.request || !msg.owner || kind(msg.request) != 2) return false;
    const auto* initial = options(msg.request);
    if (reinterpret_cast<std::uintptr_t>(initial) != base + 0x48e81b8 ||
        !inspect("listen.initial", initial, false)) return false;

    // Positive control. Only the hybrid option setter, given an unrelated
    // empty protobuf. The user's voice session is not involved.
    alignas(16) std::uint8_t blank[512]{};
    auto init = reinterpret_cast<void (*)(void*, void*)>(base + 0x186eb18);
    auto decorate = reinterpret_cast<void (*)(void*, void*)>(base + 0x2b7cc94);
    init(blank, nullptr);
    decorate(nullptr, blank);
    auto* rq = field<void*>(blank, 0x68);
    return rq && inspect("hybrid.control", field<void*>(rq, 0x48), true);
}
} // namespace scorer::approval
