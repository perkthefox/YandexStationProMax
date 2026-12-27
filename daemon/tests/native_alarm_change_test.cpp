#include "assistant/native_alarm_change.hpp"
#include <cassert>
using namespace openstation;
using namespace openstation::native_alarms;
static Value parse(const char* body) {
    Value v;
    assert(json::Parser::parse(body,v));
    return v;
}

int main() {
    {
        // Replay the real Max trace: the file has no CurrentlyPlaying field.
        std::tm now{};
        now.tm_year = 126; now.tm_mon = 11; now.tm_mday = 26; now.tm_wday = 6;
        now.tm_hour = 17; now.tm_min = 42;
        auto list = parse(R"([{"time":"17:42","enabled":true,"dates":["2026-12-26"]}])");
        RingMatch match;
        assert(match.observe(false,list,now) == -1);
        assert(match.observe(true,list,now) == 1062);
        now.tm_min = 44;
        assert(match.observe(true,list,now) == 1062);
        assert(match.observe(false,list,now) == -1);
        assert(match.observe(true,list,now) == -1);
        now.tm_min = 42;
        assert(match.observe(true,list,now) == -1); // unrelated stream already active
        now.tm_sec = 20;
        assert(match_stream_start(list,now) == -1);
        now.tm_sec = 1;
        now.tm_mday = 25;
        assert(match_stream_start(list,now) == -1);
        now.tm_mday = 26;
        list.arr_val[0]["enabled"] = Value::make_bool(false);
        assert(match_stream_start(list,now) == -1);
        list = parse(R"([{"time":"17:42","enabled":true,"weekdaysMon1":[6,7]}])");
        assert(match_stream_start(list,now) == 1062);
        auto copy = list.arr_val.front();
        list.push(copy);
        assert(match_stream_start(list,now) == -1);
    }
    {
        using namespace openstation;
        auto list = json::Value::make_arr();
        auto alarm = json::Value::make_obj();
        alarm["time"] = json::Value::make_str("00:00");
        list.push(alarm);
        assert(native_alarms::playing_minute(list) == -1);
        alarm["ringing"] = json::Value::make_bool(true);
        list.push(alarm);
        assert(native_alarms::playing_minute(list) == 0);
        assert(native_alarms::playing_clock(0) == "00:00");
        assert(native_alarms::playing_clock(1439) == "23:59");
        list.push(alarm);
        assert(native_alarms::playing_minute(list) == -1);
    }
    assert(explicit_all("отключи мне все будильники","disable"));
    assert(explicit_all("включи все мои будильники","enable"));
    assert(!explicit_all("не выключай все будильники","disable"));
    assert(!explicit_all("какие все будильники","disable"));
    assert(!explicit_all("выключи все будильники кроме одного","disable"));
    assert(!explicit_all("выключи все будильники","enable"));
    assert(!explicit_all("выключи будильник","disable"));
    auto before = parse(R"([{"time":"14:00","enabled":true},{"time":"07:00","enabled":false}])");
    Change batch;
    assert(batch.prepare(parse(R"({"action":"create","times":["10:15","10:20","10:30","10:40","10:20"]})"),before));
    assert(batch.argument == "10:15,10:20,10:30,10:40");
    auto some = parse(R"([{"time":"10:20","enabled":true}])");
    auto report = batch.verify(some,true);
    assert(!report.get("ok")->as_bool() && report.get("confirmed")->arr_val.size() == 1);
    assert(report.get("unconfirmed")->arr_val.size()==3);
    Change off;
    assert(off.prepare(parse(R"({"action":"disable","times":["14:00"]})"),before));
    auto disabled = parse(R"([{"time":"14:00","enabled":false}])");
    assert(!off.verify(before,true).get("ok")->as_bool());
    assert(off.verify(disabled,true).get("ok")->as_bool());
    assert(!off.verify(disabled,false).get("ok")->as_bool());
    Change all;
    assert(all.prepare(parse(R"({"action":"disable","all":true})"),before) && all.argument=="all");
    assert(all.verify(disabled,true).get("ok")->as_bool());
    Change on;
    assert(on.prepare(parse(R"({"action":"enable","times":["07:00"]})"),before));
    assert(on.verify(parse(R"([{"time":"07:00","enabled":true}])"),true).get("ok")->as_bool());
    for (auto bad : {R"({"action":"create","times":["14:00"]})",R"({"action":"create","times":["00:00","24:00"]})",
        R"({"action":"create","times":["12:60"]})",R"({"action":"enable","times":["06:00"]})",
        R"({"action":"create","all":true})", R"({"action":"disable","all":true,"times":["14:00"]})",
        R"({"action":"delete","all":true})", R"({"action":"disable"})"}) {
        Change invalid;
        assert(!invalid.prepare(parse(bad),before));
    }
}
