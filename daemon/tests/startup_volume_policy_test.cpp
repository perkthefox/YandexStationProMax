#include "system/startup_volume_policy.hpp"
#include "hw/max_hdmi_parameters.hpp"

#include <cassert>

int main() {
    using namespace openstation;
    using namespace std::literals;
    assert(max_hdmi_parameters(false, 40) == "Audio hdmi-out mute=0;speaker_mute=1"sv);
    assert(max_hdmi_parameters(true, 10) == "Audio hdmi-out mute=0;speaker_mute=0"sv);
    assert(max_hdmi_parameters(false, 0) == "Audio hdmi-out mute=1;speaker_mute=1"sv);
    AlertVolumeRestore restore;
    restore.begin(0);
    restore.user_changed();
    assert(!restore.finish());
    restore.begin(0);
    restore.begin(70);
    assert(restore.finish()==0);
    assert(!restore.finish());
    restore.begin(55);
    assert(restore.finish()==55);
    assert(stale_volume_event(1000, 1002, 1020));
    assert(!stale_volume_event(0, 1002, 1020));
    assert(!stale_volume_event(1002, 1002, 1020));
    assert(!stale_volume_event(1005, 1002, 1020));

    assert(!saved_volume_percent(""));
    assert(!saved_volume_percent("invalid"));
    assert(!saved_volume_percent("0oops"));
    assert(!saved_volume_percent("-1"));
    assert(!saved_volume_percent("101"));
    assert(!saved_volume_percent("123456789012345"));
    assert(saved_volume_percent("0") == 0);
    assert(saved_volume_percent("35") == 35);
    assert(saved_volume_percent("100") == 100);

    assert(hdmi_startup_playback(true, 1, 1));
    assert(!hdmi_startup_playback(false, 1, 1));
    assert(!hdmi_startup_playback(true, 1, -1));
    assert(!hdmi_startup_playback(true, 0, 1));
    assert(!hdmi_startup_playback(true, 1, 0));

    // Cold boot: daemon starts ~20 s after power-on; a mid-session restart (OTA) is not a power-on.
    assert(is_cold_boot(22.0));
    assert(is_cold_boot(200.0));
    assert(!is_cold_boot(kColdBootWindowSec));
    assert(!is_cold_boot(3600.0));
    assert(!is_cold_boot(-1.0));  // uptime unknown -> no cap (old behaviour)

    // Cap only on power-on, clamped to 1..100.
    assert(startup_cap_pct(true, 30) == 30);
    assert(startup_cap_pct(false, 30) == 100);
    assert(startup_cap_pct(true, 0) == 1);
    assert(startup_cap_pct(true, 250) == 100);

    // The reported case: last volume 79% -> the station comes up at 30%, not 79%.
    assert(startup_boot_target(79, startup_cap_pct(true, 30)) == 30);
    // Quiet listeners keep their own volume; a mid-session restart keeps 79%.
    assert(startup_boot_target(7, 30) == 7);
    assert(startup_boot_target(79, startup_cap_pct(false, 30)) == 79);
    assert(startup_boot_target(0, 30) == 0);  // muted stays muted

    // Both an intermediate and the final scheduled step can acquire the lock
    // after a manual mute. Neither may restore the stale startup target.
    using Write = AndroidVolumeWrite;
    const auto step = plan_android_volume_write(Write::RampStep, 2, 4, 100, false);
    assert(step && step->previous_pct == 2 && step->target_pct == 4);
    const auto mute = plan_android_volume_write(Write::User, 4, 0, 100, true);
    assert(mute && mute->target_pct == 0);
    assert(!plan_android_volume_write(Write::RampStep, mute->target_pct, 6, 100, true));
    assert(!plan_android_volume_write(Write::RampStep, mute->target_pct, 30, 100, true));

    // A boot probe returning 79% after a user change only affects the key
    // delta. The live volume, including saved mute, remains authoritative.
    const auto boot = plan_android_volume_write(Write::SyncAndroid, *saved_volume_percent("0"), 79, 100, false);
    assert(boot && boot->previous_pct == 79 && boot->target_pct == 0);
    const auto sync = plan_android_volume_write(Write::SyncAndroid, 7, 79, 100, true);
    assert(sync && sync->previous_pct == 79 && sync->target_pct == 7);
    const auto capped = plan_android_volume_write(Write::SyncAndroid, 28, 79, 15, true);
    assert(capped && capped->target_pct == 15);
    const auto internal = plan_android_volume_write(Write::Internal, 28, 15, 15, true);
    assert(internal && internal->target_pct == 15);
    // Dedicated alarm/timer volume bypasses night cap (15%) while preserving the previous level.
    const auto alarm = plan_android_volume_write(Write::AlarmAlert, 15, 70, 15, true);
    assert(alarm && alarm->previous_pct == 15 && alarm->target_pct == 70);
    const auto alarm_clamped = plan_android_volume_write(Write::AlarmAlert, 15, 130, 15, true);
    assert(alarm_clamped && alarm_clamped->target_pct == 100);

    // First background sync from Android during power-on: a louder restored value is rejected...
    assert(reject_android_boot_volume(true, false, 79, 30));
    // ...but not a quiet one, not a user action with OSD, not later syncs, and never without a cap.
    assert(!reject_android_boot_volume(true, false, 20, 30));
    assert(!reject_android_boot_volume(true, true, 79, 30));
    assert(!reject_android_boot_volume(false, false, 79, 30));
    assert(!reject_android_boot_volume(true, false, 79, 100));
    assert(reject_android_boot_volume(true, false, 5, 30, true));
    assert(!reject_android_boot_volume(true, false, 0, 30, true));
    assert(!reject_android_boot_volume(true, true, 5, 30, true));
    assert(reject_android_boot_volume(false, false, 5, 30, true));
    assert(reject_android_boot_volume(false, false, 25, 30, true));
    assert(!reject_android_boot_volume(false, true, 25, 30, true));

    return 0;
}
