#pragma once

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <optional>
#include <string_view>

namespace openstation {

// The Android broadcast can arrive via HTTP after a newer rotary command.
// SystemClock.uptimeMillis and Android steady_clock both use CLOCK_MONOTONIC.
// Older launchers do not provide a timestamp and retain the original behavior.
inline bool stale_volume_event(int64_t event_ms, int64_t command_ms, int64_t now_ms) {
    return event_ms > 0 && command_ms <= now_ms && event_ms < command_ms;
}

// Power-on volume policy. After power-on the daemon starts at audio.startup_volume and ramps to the
// last user volume on the first sound, but never above audio.startup_max_volume. A user who last
// listened at 79% (or whose phone/Spotify/AirPlay left Android's stream volume there) gets a
// moderate volume at power-on instead of a blast. A daemon restart mid-session (OTA, crash) is not
// a power-on, so the cap does not apply there.

constexpr double kColdBootWindowSec = 240.0;

// A saved zero is the user's mute setting. Missing or corrupt data must still
// fall back to the probed Android index, not to atoi's zero.
inline std::optional<int> saved_volume_percent(std::string_view value) {
    if (value.empty()) return std::nullopt;
    int pct = -1;
    const auto end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, pct);
    if (parsed.ec != std::errc{} || parsed.ptr != end || pct < 0 || pct > 100) return std::nullopt;
    return pct;
}

// External HDMI apps can play through a direct output without producing FFT
// data or a launcher music session. Wait until the output really is connected.
inline bool hdmi_startup_playback(bool playing, int requested, int connected) {
    return playing && requested == 1 && connected == 1;
}

inline bool is_cold_boot(double system_uptime_sec) {
    return system_uptime_sec >= 0.0 && system_uptime_sec < kColdBootWindowSec;
}

/** Loudest volume allowed while the station comes up: the configured cap on power-on, else no cap. */
inline int startup_cap_pct(bool cold_boot, int configured_max) {
    return cold_boot ? std::clamp(configured_max, 1, 100) : 100;
}

/** Volume the station ramps to (or sits at) after start: the last user volume, limited by the cap. */
inline int startup_boot_target(int last_user_pct, int cap_pct) {
    return std::clamp(std::min(last_user_pct, cap_pct), 0, 100);
}

// Do not restore an old mute over a level the user chose during a timer.
class AlertVolumeRestore {
    std::optional<int> before_;
public:
    void begin(int current) { if (!before_) before_ = current; }
    void user_changed() { before_.reset(); }
    std::optional<int> finish() {
        auto saved = before_;
        before_.reset();
        return saved;
    }
};

enum class AndroidVolumeWrite { User, Internal, RampStep, SyncAndroid, AlarmAlert, AlarmRestore };

struct AndroidVolumePlan {
    int previous_pct;  // Base for volume keys when the launcher is unavailable.
    int target_pct;
};

// Decide under the volume lock, immediately before applying the result. A
// delayed Android probe is only a key-count baseline, never a new user level.
inline std::optional<AndroidVolumePlan> plan_android_volume_write(
        AndroidVolumeWrite source, int current, int requested, int cap, bool ramp_cancelled) {
    if (source == AndroidVolumeWrite::RampStep && ramp_cancelled) return std::nullopt;
    if (source == AndroidVolumeWrite::SyncAndroid)
        return AndroidVolumePlan{requested, std::clamp(current, 0, cap)};
    if (source == AndroidVolumeWrite::AlarmAlert)
        return AndroidVolumePlan{current, std::clamp(requested, 0, 100)};
    return AndroidVolumePlan{current, std::clamp(requested, 0, cap)};
}

/**
 * The launcher's first background volume sync after start reports Android's restored stream volume.
 * During power-on that value must not override the daemon's capped volume.
 * A saved mute also survives subsequent background reports until an explicit change.
 */
inline bool reject_android_boot_volume(bool first_sync, bool show_osd, int android_pct, int cap_pct,
                                       bool user_muted = false) {
    return !show_osd && (user_muted ? android_pct > 0 : first_sync && android_pct > cap_pct);
}

}  // namespace openstation
