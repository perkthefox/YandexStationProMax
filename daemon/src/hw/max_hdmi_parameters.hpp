#pragma once

#include <string_view>
#ifdef __ANDROID__
#include <dlfcn.h>
#include <sys/system_properties.h>
#endif

namespace openstation {
// Android 9 on Max routes MUSIC to HDMI but SYSTEM to the speaker. Legacy
// StationAudioService mirrors SYSTEM back into MUSIC whenever hdmiActive is
// true. Send the same output mute flags directly, without enabling that loop.
constexpr const char* max_hdmi_parameters(bool speaker, int pct) {
    if (speaker)
        return pct>0 ? "Audio hdmi-out mute=0;speaker_mute=0" : "Audio hdmi-out mute=1;speaker_mute=0";
    return pct>0 ? "Audio hdmi-out mute=0;speaker_mute=1" : "Audio hdmi-out mute=1;speaker_mute=1";
}

inline bool apply_max_hdmi_parameters(bool speaker, int pct) {
#if defined(__ANDROID__) && defined(__aarch64__)
    // This is the Android 9 ARM64 AudioSystem ABI only. Keep the libraries
    // resident, as for android_alarm_probe. Construct and release String8
    // through the same system library, never access its internal pointer.
    struct AudioApi {
        using Construct=void (*)(void*, const char*);
        using Destroy=void (*)(void*);
        using Apply=int (*)(const void*);
        Construct construct=nullptr;
        Destroy destroy=nullptr;
        Apply apply=nullptr;
        AudioApi() {
            char prop[PROP_VALUE_MAX]{};
            __system_property_get("ro.build.version.sdk",prop);
            if (std::string_view(prop)!="28") return;
            __system_property_get("ro.product.device",prop);
            if (std::string_view(prop)!="yandexstation_2") return;
            auto* client=dlopen("libaudioclient.so",RTLD_NOW|RTLD_LOCAL);
            auto* utils=dlopen("libutils.so",RTLD_NOW|RTLD_LOCAL);
            if (!client || !utils) return;
            construct=reinterpret_cast<Construct>(dlsym(utils,"_ZN7android7String8C1EPKc"));
            destroy=reinterpret_cast<Destroy>(dlsym(utils,"_ZN7android7String8D1Ev"));
            apply=reinterpret_cast<Apply>(dlsym(client,"_ZN7android11AudioSystem13setParametersERKNS_7String8E"));
        }
    };
    static const AudioApi api;
    if (!api.construct || !api.destroy || !api.apply) return false;
    alignas(16) unsigned char storage[64]{};
    api.construct(storage, max_hdmi_parameters(speaker, pct));
    const auto rc=api.apply(storage);
    api.destroy(storage);
    return rc==0;
#else
    (void)speaker; (void)pct;
    return false;
#endif
}
} // namespace openstation
