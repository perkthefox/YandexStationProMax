#include "config.hpp"
#include "hw/alarm_output.hpp"
#include <cassert>

int main() {
    using namespace openstation;
    using Source = AlarmOutput;
    AudioConfig a;
    auto& alarm = AudioConfig::alarm_output;
    assert(!alarm.active());
    for (const char* route : {"auto", "speakers", "headphones", "both", "hdmi"}) {
        for (bool tv : {false,true}) for (bool jack : {false,true}) {
            AudioConfig::tv_on = tv;
            AudioConfig::jack_inserted = jack;
            a.output_route = route;
            const auto prior = a.effective_route();
            for (auto src : {Source::Android, Source::Local}) {
                assert(alarm.update(src, true));
                assert(!alarm.update(src, true));
                assert(a.effective_route() == "speakers");
                assert(a.output_route == route);
                assert(alarm.update(src, false));
                assert(!alarm.update(src, false));
                assert(a.effective_route() == prior);
            }
        }
    }

    a.output_route = "auto";
    AudioConfig::tv_on = true;
    AudioConfig::jack_inserted = false;
    assert(a.effective_route() == "hdmi");
    assert(alarm.update(Source::Android, true));
    assert(!alarm.update(Source::Local, true));
    assert(!alarm.update(Source::Android, false));
    assert(!alarm.android_active());
    assert(a.effective_route() == "speakers");
    AudioConfig::jack_inserted = true;
    assert(alarm.update(Source::Local, false));
    assert(a.effective_route() == "headphones");

    // A user preference change during the alarm applies when ringing ends.
    assert(alarm.update(Source::Local, true));
    a.output_route = "hdmi";
    assert(a.effective_route() == "speakers");
    assert(alarm.update(Source::Local, false));
    assert(a.effective_route() == "hdmi");

    assert(alarm.update(Source::Android,true));
    assert(alarm.speaker_gain(0,100) == 0);
    alarm.native_minute = 0;
    assert(alarm.speaker_gain(0,100) == 10);
    assert(alarm.speaker_gain(0,5) == 5);
    assert(alarm.speaker_gain(25,100) == 25);
    assert(alarm.update(Source::Android,false));
    assert(alarm.speaker_gain(0,100) == 0);
    alarm.native_minute = -1;

    AlarmStreamHold hold;
    assert(!hold.observe(false, 0));
    assert(hold.observe(true, 100));
    assert(hold.observe(false, 500));
    assert(hold.observe(true, 600));
    assert(hold.observe(false, 1349));
    assert(!hold.observe(false, 1350));
}
