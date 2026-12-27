#include "assistant/alarm_stop_policy.hpp"
#include "assistant/factory_policy.hpp"
#include <cassert>
#include <string>
#include <vector>

using namespace openstation;

int main() {
    for (auto q : {"Стоп", "хватит!", "Хватит, пожалуйста", "Замолчи.", "Алиса, хватит!",
                   "Пожалуйста, стоп", "отбой", "stop"})
        assert(short_alarm_stop(q, "алиса"));
    assert(short_alarm_stop("Макс, хватит", "макс"));
    for (auto q : {"", "хватит?", "скажи хватит", "не стоп", "«хватит»", "\"стоп\"",
                   "стоп музыку", "отключи будильник на завтра", "хватит и включи свет",
                   "стоп 7", "Стоп, включи музыку", "хватит уже слушать"})
        assert(!short_alarm_stop(q, "алиса"));

    std::vector<std::string> events;
    const auto quick = [&](const QuickAction& a) {
        assert(a.command == QuickCommand::AlarmStop);
        assert(a.alarm_target == AlarmTarget::Any);
        events.emplace_back("stop-ringing");
    };
    for (bool awake : {false,true}) for (bool playback : {true,false})
        for (bool named : {false,true}) for (bool interrupt : {false,true}) {
            LocalContext ctx{awake, playback, false, named, true, true, true, interrupt, true};
            for (auto w : {FactorySpeech::Enough, FactorySpeech::Stop}) {
                events.clear();
                assert(local_target(w,ctx) == LocalTarget::Alarm);
                assert(dispatch_ringing_stop(ctx.ringing, quick, [&] {
                    if (awake) events.emplace_back("finish-reply");
                }));
                assert(events.size() == (awake ? 2 : 1));
                assert(events.back() == "stop-ringing");
            }
        }
    events.clear();
    assert(!dispatch_ringing_stop(false, quick, [&]{assert(false);}));
    assert(dispatch_ringing_stop(true, {}, [&]{assert(false);}));
    assert(events.empty());
}
