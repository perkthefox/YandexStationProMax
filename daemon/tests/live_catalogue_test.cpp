#include "assistant/live_catalogue.hpp"

#include <cassert>
#include <limits>
#include <string>

using namespace openstation;
using namespace openstation::live_v3;

static Value json_value(const char* body) {
    Value value;
    assert(json::Parser::parse(body,value));
    return value;
}

static void check_args() {
    auto empty=Value::make_obj();
    auto list=json_value(R"({"action":"list"})");
    for (auto k : {"station_time","station_music","station_weather"}) {
        assert(allowed(k,empty));
        assert(!allowed(k,list));
        assert(!allowed(k,Value::make_arr()));
    }
    for (auto k : {"manage_timer","manage_apps"}) {
        assert(allowed(k,list));
        assert(!allowed(k,empty));
        for(auto bad:{R"({"action":"list","target":"all"})",R"({"action":"stop"})",
                      R"({"action":"set","seconds":1})",R"({"action":"inspect"})",
                      R"({"action":"list","__alertKind":"timer"})",R"({"action":1})"})
            assert(!allowed(k,json_value(bad)));
    }
    for (auto k : {"station_time ","get_weather","get_device_status","system_info","music_control",
                   "http_request","look_at_screen","shell_exec","manage_native_alarms","yandex_iot_devices",
                   "set_alarm","set_volume","unknown"}) assert(!allowed(k,empty)&&!allowed(k,list));
    for(auto good:{R"({"city":"Санкт-Петербург","days":1})",R"({"city":"New York","days":5})",R"({"city":""})"})
        assert(allowed("station_weather",json_value(good)));
    for(auto bad:{R"({"days":0})",R"({"days":6})",R"({"days":1.5})",R"({"days":"3"})",
                  R"({"city":"https://somewhere.invalid"})",R"({"city":"127.0.0.1"})",
                  R"({"city":"a\nb"})",R"({"city":"a\u0000b"})",R"({"city":null})",
                  R"({"url":"x"})",R"({"cardOnly":false})"})
        assert(!allowed("station_weather",json_value(bad)));
    Value days=Value::make_obj();
    days["days"]=Value::make_num(std::numeric_limits<double>::quiet_NaN());
    assert(!allowed("station_weather",days));
}

static void check_schema() {
    const auto source=json_value(R"([
      {"name":"get_device_status","type":"function","parameters":{"type":"object","properties":{}}},
      {"name":"shell_exec","type":"function","parameters":{"type":"object","properties":{}}},
      {"name":"manage_apps","type":"function","description":"MUST_NOT_COPY","parameters":{"type":"object","properties":{
        "action":{"type":"string","enum":["list","open","close"]},"url":{"type":"string"}}}}
    ])");
    auto output=tools(source);
    assert(output.arr_val.size()==2 && output.arr_val[0]["name"].str_val=="station_time");
    auto& apps=output.arr_val[1];
    assert(apps["name"].str_val=="manage_apps" && apps.obj_val.size()==3);
    auto& schema=apps["inputSchema"];
    assert(schema["type"].str_val=="object" && schema["additionalProperties"].is_bool() && !schema["additionalProperties"].bool_val);
    assert(schema["properties"].obj_val.size()==1 && schema["properties"]["action"]["enum"].dump()==R"(["list"])");
    assert(schema["required"].dump()==R"(["action"])");
    assert(output.dump().find("MUST_NOT_COPY")==std::string::npos);
    auto duplicate=source;
    duplicate.push(source.arr_val.back());
    assert(tools(duplicate).arr_val.size()==1);
    auto no_list=source;
    no_list.arr_val.back()["parameters"]["properties"]["action"]["enum"]=json_value(R"(["close"])");
    assert(tools(no_list).arr_val.size()==1);
    assert(tools(Value::make_obj()).arr_val.empty());
}

int main() {
    check_args();check_schema();
    auto read=[](const char* name, const char* raw, bool expected=true){
        auto v=result(name,json_value(raw));
        assert(v["ok"].is_bool() && v["ok"].bool_val==expected);
        assert(v.dump().find("PRIVATE")==std::string::npos && v.dump().size()<=16*1024);
        return v;
    };
    read("station_time",R"({"localTime":"2028-02-29 12:03:54","timezone":"MSK","ip":"PRIVATE"})");
    read("station_time",R"({"localTime":"2027-02-29 12:03:54","timezone":"MSK"})",false);
    read("station_time",R"({"localTime":"2026-01-01 25:00:00","timezone":"UTC"})",false);
    read("station_time",R"({"localTime":"2026-01-01 23:00:00"})",false);
    auto weather=read("station_weather",R"({"ok":true,"city":"Рязань","latitude":"PRIVATE",
        "current":{"tempNum":-7,"feelsLikeNum":-9,"humidityPct":"82","condition":"Снег","extra":"PRIVATE"},
        "forecast":[{"date":"2026-12-27","minC":"-11","maxC":"-4","stationLocation":"PRIVATE"}]})");
    assert(weather["current"]["humidityPct"].as_int()==82 && weather["forecast"].arr_val.size()==1);
    read("station_weather",R"({"ok":true,"current":{"tempNum":"999"}})",false);
    read("station_weather",R"({"ok":false,"error":"PRIVATE"})",false);
    auto music=read("station_music",R"({"playing":true,"paused":false,"title":"Track","artist":"Artist",
        "userLogin":"PRIVATE","streamUrl":"https://PRIVATE","externalPackage":"PRIVATE","hasAuth":true})");
    assert(music["title"].as_str()=="Track" && !music.get("hasAuth"));
    read("station_music",R"({"playing":false,"paused":false,"title":"PRIVATE"})");
    read("station_music",R"({"playing":true,"paused":false,"title":"PRIVATE","userLogin":"PRIVATE"})");
    read("station_music",R"({"playing":true,"paused":false,"title":"PRIVATE","sourceType":"external"})");
    read("station_music",R"({"playing":true,"paused":false,"title":"PRIVATE","isVideo":true})",false);
    read("station_music",R"({"playing":true,"paused":true})",false);
    read("station_music",R"({"playing":"true","paused":false})",false);
    auto apps=read("manage_apps",R"({"ok":true,"apps":[{"label":"Видео","package":"PRIVATE","intent":"PRIVATE"},
        {"label":"com.PRIVATE","package":"com.PRIVATE"}]})");
    assert(apps["apps"].arr_val.size()==1 && apps["apps"].arr_val[0].as_str()=="Видео" && apps["partial"].as_bool());
    read("manage_apps",R"({"ok":true,"apps":{}})",false);
    auto alerts=read("manage_timer",R"({"ok":true,"yandexScheduleAvailable":true,
        "timers":[{"id":"PRIVATE","mode":"alert","remainingSec":12,"label":"PRIVATE"}],
        "alarms":[{"time":"09:00","source":"openstation","enabled":true,"label":"PRIVATE","musicQuery":"PRIVATE",
          "days":[true,false,false,false,false,false,true]},
          {"source":"yandex","time":"17:03","enabled":true,"dates":["2026-12-31"],"id":"PRIVATE"}],
        "disabledYandexAlarms":[{"label":"PRIVATE"}]})");
    assert(alerts["alarms"].arr_val.size()==2 && alerts["alarms"].arr_val[0]["weekdaysMon1"].dump()=="[1,7]");
    assert(alerts["alarms"].arr_val[1]["dates"].arr_val[0].as_str()=="2026-12-31");
    auto partial=read("manage_timer",R"({"ok":true,"timers":[],"alarms":[],"warning":"PRIVATE"})");
    assert(!partial["yandexScheduleAvailable"].as_bool() && partial.get("warning"));
    read("manage_timer",R"({"ok":true,"timers":[]})",false);
    read("manage_timer",R"({"ok":true,"timers":[],"alarms":[{"enabled":true,"time":"24:00"}]})",false);
    read("fetch_url",R"({"ok":true,"content":"PRIVATE"})",false);
}
