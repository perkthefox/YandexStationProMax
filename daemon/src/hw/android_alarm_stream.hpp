#pragma once

#include <cstdint>
#ifdef __ANDROID__
#include <dlfcn.h>
#endif

namespace openstation {

// Max (Android 9, 5000000921) exposes this read-only native AudioSystem
// query. Unlike music focus, AUDIO_STREAM_ALARM identifies the actual
// ringing player, including the stock IO SDK's OpenSL ES alarm track.
// Keep the library loaded while Android's Binder client is alive.
constexpr int kAndroidAlarmStream = 4;
using AndroidStreamQuery = int32_t (*)(int, bool*, uint32_t);
inline AndroidStreamQuery android_alarm_probe() {
#ifdef __ANDROID__
    static void* const client = dlopen("libaudioclient.so", RTLD_NOW | RTLD_LOCAL);
    if (client) {
        return reinterpret_cast<AndroidStreamQuery>(dlsym(
            client, "_ZN7android11AudioSystem14isStreamActiveE19audio_stream_type_tPbj"));
    }
#endif
    return nullptr;
}

} // namespace openstation
