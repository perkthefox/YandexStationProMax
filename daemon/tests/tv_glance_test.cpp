#include "system/tv_glance.hpp"
#include <cassert>
#include <cstdlib>

using openstation::json::Value;
using openstation::tv_glance::build;

static Value parse(const char* text) {
    Value v;
    assert(openstation::json::Parser::parse(text,v));
    return v;
}

static time_t stamp(int year, int month, int day, int hour, int minute, int dst=-1) {
    std::tm t{};
    t.tm_year=year-1900; t.tm_mon=month-1; t.tm_mday=day;
    t.tm_hour=hour; t.tm_min=minute; t.tm_isdst=dst;
    return std::mktime(&t);
}

int main() {
    setenv("TZ","Europe/Moscow",1);
    tzset();
    const auto now=stamp(2026,12,26,13,35)+15; // Saturday, UTC+3
    assert(now==1798281315);
    const auto empty=Value::make_arr();
    assert(build(empty,empty,empty,{},now,true).dump()==R"({"ok":true})");
    const auto once=parse(R"([{"enabled":true,"time":"10:20","label":"private","id":9,
        "days":[false,false,false,false,false,false,false]}])");
    const auto monday=parse(R"([{"enabled":true,"time":"14:00",
        "days":[true,false,false,false,false,false,false]}])");
    const auto schedule=parse(R"([
        {"enabled":false,"time":"13:36","dates":["2026-12-26"]},
        {"enabled":true,"time":"13:30","dates":["2026-12-26"]},
        {"enabled":true,"time":"13:40","dates":["2026-12-25"]},
        {"enabled":true,"time":"14:00","dates":["2027-01-05","2026-12-26"],"timezone":"Europe/Moscow"},
        {"enabled":true,"time":"13:58","weekdaysMon1":[7]}])");
    auto next=[&](const Value& local, const Value& native, time_t clock, bool available=true){
        auto out=build(local,native,empty,{},clock,available);
        return out["alarmEpoch"].as_i64();
    };
    assert(next(once,schedule,now)==stamp(2026,12,26,14,0));
    assert(next(once,schedule,now,false)==stamp(2026,12,27,10,20));
    assert(next(empty,schedule,now,false)==0);
    assert(next(monday,empty,now)==stamp(2026,12,28,14,0));
    assert(next(once,empty,stamp(2026,12,26,0,0))==stamp(2026,12,26,10,20));
    assert(next(once,schedule,0)==0);
    assert(next(empty,schedule,stamp(2026,12,26,14,0))==stamp(2026,12,27,13,58));
    auto repeat=parse(R"([{"enabled":true,"time":"13:35","weekdaysMon1":[6]}])");
    assert(next(empty,repeat,now)==stamp(2027,1,2,13,35));
    repeat.arr_val.front()["dates"]=parse(R"(["2026-12-31"])");
    assert(next(empty,repeat,now)==stamp(2026,12,31,13,35));
    assert(next(empty,parse(R"([{"enabled":true,"time":"00:00","dates":["2027-02-29","2028-02-29"]}])"),now)
            ==stamp(2028,2,29,0,0));
    assert(next(empty,parse(R"([{"enabled":true,"time":"00:00","weekdaysMon1":[1,7]}])"),now)
            ==stamp(2026,12,27,0,0));
    auto invalid=parse(R"([
        {"time":"11:10","dates":["2027-01-08"]},
        {"time":"11:10","enabled":1,"dates":["2027-01-08"]},
        {"time":"11:10","enabled":true,"ringing":true,"dates":["2027-01-08"]},
        {"time":"11:10","enabled":true,"timezone":"Unknown","dates":["2027-01-08"]},
        {"time":"11:10","enabled":true,"weekdaysMon1":[8,-1,0,2.1,"2"]},
        {"time":"11:10","enabled":true,"days":[false,0,0]},
        {"time":"xx:01","enabled":true,"weekdaysMon1":[1]},
        {"time":"24:60","enabled":true,"weekdaysMon1":[1]},
        {"time":"11:10","enabled":true,"dates":["2026-12-01","2027-02-30","20x7-01-01","2027-04-3x"]}])");
    assert(next(invalid,invalid,now)==0);
    setenv("TZ","America/New_York",1);
    tzset();
    auto sundays=parse(R"([{"enabled":true,"time":"02:30","weekdaysMon1":[7]}])");
    assert(next(empty,sundays,stamp(2026,3,7,23,59))==stamp(2026,3,15,2,30));
    sundays.arr_val.front()["time"]=Value::make_str("01:30");
    assert(next(empty,sundays,stamp(2026,11,1,1,35,1))==stamp(2026,11,1,1,30,0));

    auto timers=parse(R"([{"id":5,"mode":"alert","remainingSec":61,"label":"private"},
        {"mode":"sleep","remainingSec":3},{"mode":"plugin_action","remainingSec":1},
        {"mode":"stop_music","remainingSec":2},{"mode":"alert","remainingSec":0},
        {"mode":"alert","remainingSec":-1},{"mode":"alert","remainingSec":3.2},
        {"mode":"alert","remainingSec":15}])");
    auto music=parse(R"({"sourceType":"search","playing":true,"paused":false,"title":"Песня",
        "artist":"Группа","trackId":"private","userLogin":"private","sourceLabel":"Поиск private",
        "streamUrl":"https://example.org/private","coverUrl":"https://example.org/private"})");
    auto snapshot=build(once,empty,timers,music,now,true);
    assert(snapshot["timerSeconds"].as_int()==15);
    assert(snapshot.dump().find("private")==std::string::npos);
    assert(snapshot["music"].obj_val.size()==5 && snapshot["music"]["playing"].as_bool());
    assert(snapshot["music"]["source"].as_str()=="Яндекс Музыка");
    auto shown=[&]{ return build(empty,empty,empty,music,now,true).get("music")!=nullptr; };
    music["sourceType"]=Value::make_str("external");
    assert(!shown());
    music["isVideo"]=Value::make_bool(true);
    assert(!shown());
    music["isVideo"]=Value::make_bool(false);
    assert(shown());
    music["buffering"]=Value::make_bool(true);
    assert(!shown());
    music["buffering"]=Value::make_bool(false);
    music["playing"]=Value::make_bool(false);
    assert(!shown());
    music["paused"]=Value::make_bool(true);
    assert(shown());
    for (const auto* bad : {"  ","private","title\nsecond","https://example.org/private","\xff"}) {
        music["title"]=Value::make_str(bad);
        assert(!shown());
    }
}
