#include "assistant/live_alarms.hpp"

#include <cassert>
#include <limits>
#include <string>

using namespace openstation;
using namespace openstation::live_v3;
using json::Value;

static Value parse(const char* body) {
    Value value;
    assert(json::Parser::parse(body,value));
    return value;
}

static std::optional<AlarmCommand> cmd(const std::string& s) {
    return alarm_command(s,"▁а ли са @алиса\nАлис\nЯндекс\nМарвин");
}

static void phrases() {
    auto packet=cmd("Алиса, поставь будильник на 10:15, 10:20, 10:30, 10:40.");
    assert(packet && packet->tool=="manage_native_alarms");
    assert(packet->args.dump()==R"({"action":"create","times":["10:15","10:20","10:30","10:40"]})");
    for (auto s:{"поставь будильники на 10:15,10:20,10:30 и 10:40",
                 "ЯНДЕКС, пожалуйста, заведи мне будильники в 10:15, в 10:20, в 10:30 и в 10:40!",
                 "Поставь будильник на 10:15 10:20 10:30 10:40",
                 "установи будильник на 10:15, 10:20, 10:30, 10:40, 10:40"}) {
        const auto c=cmd(s);
        assert(c && c->args.dump()==packet->args.dump());
    }
    for (auto s:{"Поставь будильник на 7:05","разбуди меня в 07:05",
                 "Марвин, заведи будильник на семь часов пять минут",
                 "Алис, поставь, пожалуйста, будильник на 7:05 утра.",
                 "Поставь будильник, пожалуйста, на 7:05!"}) {
        const auto c=cmd(s);
        assert(c && c->args.dump()==R"({"action":"create","times":["07:05"]})");
    }
    assert(cmd("Разбуди меня в семь вечера")->args.dump()==R"({"action":"create","times":["19:00"]})");
    assert(cmd("Включи будильник на полночь")->args.dump()==R"({"action":"enable","times":["00:00"]})");
    assert(cmd("отключи будильник на 23:59")->args.dump()==R"({"action":"disable","times":["23:59"]})");
    assert(cmd("Выключи, пожалуйста, все будильники!")->args.dump()==R"({"action":"disable","all":true})");
    assert(cmd("включи все мои будильники")->args.dump()==R"({"action":"enable","all":true})");
    assert(cmd("Отмени будильник на 14:00")->args.dump()==R"({"action":"disable","times":["14:00"]})");
    for (auto s:{"Поставь шум моря на будильник","Поменяй мелодию будильника на «шум моря»",
                 "Установи звук будильника на шум моря","Поставь на будильник шум моря"}) {
        const auto c=cmd(s);
        assert(c && c->tool=="set_native_alarm_sound" && c->args.dump()==R"({"action":"set","title":"шум моря"})");
    }
    assert(cmd("Поменяй звук будильника на пение птиц")->args["title"].as_str()=="пение птиц");
    assert(cmd("Верни стандартную мелодию будильника")->args.dump()==R"({"action":"reset"})");
    assert(cmd("Сбрось звук будильника")->args.dump()==R"({"action":"reset"})");
    auto timer=cmd("Поставь таймер на 5 минут и 30 секунд.");
    assert(timer && timer->tool=="manage_timer");
    assert(timer->args.dump()==R"({"action":"set","mode":"alert","seconds":330})");
    assert(cmd("Таймер на полчаса")->args["seconds"].as_int()==1800);
    assert(cmd("Алиса, заведи таймер на 1,5 часа")->args["seconds"].as_int()==5400);
    assert(cmd("Таймер на 24 часа")->args["seconds"].as_int()==86400);
}

static void negatives() {
    for (auto s:{"","стоп","Алиса, хватит","останови таймер","сбрось таймер","выключи будильник",
            "Выключи таймеры","отмени все таймеры","останови будильник на 07:00",
            "Не ставь будильник на 10:00","Алиса, не выключи все будильники",
            "выключи все будильники кроме одного","отключи не все будильники",
            "отключи все будильники на 11:00","выключи все будильники и свет",
            "включи все мои будильники, но не сейчас","Включи все будильники?",
            "скажи «выключи все будильники»","расскажи как поставить будильник на 08:00",
            "поставь будильник на 10:10 и включи свет","поставь будильник на 11:11, стоп",
            "поставь будильник на 10:00. Включи музыку","поставь будильник на 10:00 или 11:00",
            "поставь будильник на 10:00, а лучше в 11:00","поставь будильник на 07:00 кроме субботы",
            "поставь на 10:15","поставь будильник на 7","поставь будильник на 12 вечера",
            "поставь будильник на 19 вечера","поставь будильник на 00:60","поставь будильник на 24:00",
            "поставь будильник на 7:5","поставь будильник на 7.30","поставь будильник на 07:01:02",
            "поставь будильник на 8:00,","поставь будильник на 08:00 и","поставь будильник на 08:00,,09:00",
            "поставь будильник на 00:00,01:00,02:00,03:00,04:00,05:00,06:00,07:00,08:00,09:00,10:00",
            "поставь будильник на завтра на 09:00","поставь будильник на 09:00 сегодня",
            "поставь будильник на 12:00 31 декабря","поставь будильник на 29.02.2028 в 09:00",
            "на понедельник поставь будильник на 08:00","поставь будильник на 8:00 по будням",
            "поставь будильник на 08:00 каждый день","поставь будильник через два часа",
            "поставь будильник на 06:00 по Москве","поставь будильник на 08:00 по часовому поясу UTC+1",
            "какие будильники установлены","включи будильник громкость 5","громкость будильника 10","громкость 3",
            "поменяй мелодию будильника на пение птиц и выключи свет",
            "поставь шум моря на будильник на 6:00","поменяй только этот будильник на шум моря",
            "поставь https://private.invalid на будильник","поставь на будильник случайную песню",
            "поставь таймер на 10 минут и выключи свет","поставь таймер сна на 20 минут",
            "поставь таймер на 10 минут и","таймер на 25 часов","таймер на 0 минут","таймер на -5 минут",
            "таймер на 1 час и 120 минут","таймер на 2 минуты 5 минут","таймер на 12:15",
            "включи радио, поставь будильник на 08:00","Марина, поставь будильник на 08:00"}) {
        assert(!cmd(s));
    }
    assert(!cmd(std::string("поставь будильник на 09:00")+'\0'+"скрыто"));
    assert(!cmd(std::string("поставь будильник на 09:00")+'\xff'));
    assert(!cmd(std::string(1000,' ')+"включи все будильники"));
}

// Construct an anonymous native AlarmStorage record in memory. Exercise the
// actual parser and Change reducer, including midnight across a year boundary.
static std::string wire(int n,const std::string& bytes) {
    assert(bytes.size()<128);
    return std::string{char(n*8+2),char(bytes.size())}+bytes;
}

static void schedule() {
    std::tm today{};
    today.tm_year=126;today.tm_mon=11;today.tm_mday=31;today.tm_wday=4;
    const auto old=wire(5,wire(2,"\x08\xea\x0f\x10\x0c\x18\x1e"));
    const auto tomorrow=wire(5,wire(2,"\x08\xeb\x0f\x10\x01\x18\x01"));
    const auto clock=wire(1,"private")+wire(2,"")+wire(7,wire(1,"Europe/Moscow"));
    auto empty=Value::make_arr();
    assert(native_alarms::append(wire(3,clock+old),today,empty,true) && empty.arr_val.empty());
    native_alarms::Change create;
    assert(create.prepare(cmd("Алиса, поставь будильник на полночь")->args,empty));
    const auto single=wire(3,clock+tomorrow);
    auto active=Value::make_arr();
    assert(native_alarms::append(single,today,active,true));
    assert(active.arr_val.size()==1 && active.arr_val[0]["dates"].arr_val[0].as_str()=="2027-01-01");
    assert(native_alarms::match_stream_start(active,today)<0);
    std::tm next{};next.tm_year=127;next.tm_mday=1;next.tm_wday=5;
    assert(native_alarms::match_stream_start(active,next)==0);
    const auto accepted=alarm_receipt(native_alarms::name,create.verify(active,true));
    assert(accepted.get("ok")->as_bool() && accepted.dump().find("private")==std::string::npos);
    assert(!alarm_receipt(native_alarms::name,create.verify(active,false))["ok"].as_bool());
    native_alarms::Change repeat;
    assert(!repeat.prepare(cmd("поставь будильник на 00:00")->args,active));
    const auto off=wire(3,clock+tomorrow+"\x48\x01");
    auto disabled=Value::make_arr();
    assert(native_alarms::append(off,today,disabled,true));
    native_alarms::Change disable,enable,all;
    assert(disable.prepare(cmd("отключи будильник на 0:00")->args,active));
    assert(disable.argument=="00:00" && alarm_receipt(native_alarms::name,disable.verify(disabled,true))["ok"].as_bool());
    assert(enable.prepare(cmd("включи будильник на 00:00")->args,disabled));
    assert(alarm_receipt(native_alarms::name,enable.verify(active,true))["ok"].as_bool());
    assert(all.prepare(cmd("включи все будильники")->args,disabled) && all.argument=="all");
    auto conflict=active;conflict.push(disabled.arr_val.front());
    assert(!alarm_receipt(native_alarms::name,all.verify(conflict,true))["ok"].as_bool());
    auto monday=Value::make_arr();
    assert(native_alarms::append(wire(3,clock+wire(5,"\x08\x01")),today,monday,true));
    next.tm_mday=4;next.tm_wday=1;
    assert(native_alarms::match_stream_start(monday,next)==0);
    const auto request=cmd("поставь будильник на 10:15, 10:20, 10:30, 10:40");
    native_alarms::Change batch;
    assert(batch.prepare(request->args,active));
    assert(batch.argument=="10:15,10:20,10:30,10:40");
    auto after=parse(R"([{"time":"10:20","enabled":true}])");
    auto receipt=alarm_receipt(request->tool,batch.verify(after,true));
    assert(receipt["status"].as_str()=="partial" && !receipt["ok"].as_bool());
    assert(receipt["confirmed"].dump()==R"(["10:20"])");
    assert(receipt["unconfirmed"].dump()==R"(["10:15","10:30","10:40"])");
    for (auto time:{"10:15","10:30","10:40"}) {
        Value row=Value::make_obj();row["time"]=Value::make_str(time);row["enabled"]=Value::make_bool(true);
        after.push(std::move(row));
    }
    receipt=alarm_receipt(request->tool,batch.verify(after,true));
    assert(receipt["ok"].as_bool() && receipt["confirmed"].arr_val.size()==4);
}

static void receipts() {
    for (auto tool:{"manage_native_alarms","manage_timer","set_native_alarm_sound","set_volume","unknown"}) {
        auto receipt=alarm_receipt(tool,parse(R"({"ok":true,"error":"private"})"));
        assert(!receipt["ok"].as_bool() && receipt.dump().find("private")==std::string::npos);
    }
    for (auto s:{R"({"ok":true,"action":"disable","confirmed":[],"unconfirmed":[]})",
                 R"({"ok":true,"action":"enable","confirmed":["07:00"],"unconfirmed":["07:01"]})",
                 R"({"ok":true,"action":"enable","confirmed":["07:00","private"],"unconfirmed":[]})",
                 R"({"ok":false,"action":"enable","confirmed":["07:00"],"unconfirmed":["07:00"]})",
                 R"({"ok":1,"action":"enable","confirmed":["07:00"],"unconfirmed":[]})",
                 R"({"ok":true,"action":"all","confirmed":["07:00"],"unconfirmed":[]})"}) {
        auto r=alarm_receipt(native_alarms::name,parse(s));
        assert(!r["ok"].as_bool() && r["status"].as_str()=="unconfirmed" && !r.get("confirmed"));
    }
    auto sound=native_alarm_sound::result(0,true);
    sound["title"]=Value::make_str("private");
    auto r=alarm_receipt(native_alarm_sound::kName,sound);
    assert(r["ok"].as_bool() && !r.get("title"));
    sound["volumePercent"]=Value::make_int(31);
    assert(!alarm_receipt(native_alarm_sound::kName,sound)["ok"].as_bool());
    assert(!alarm_receipt(native_alarm_sound::kName,native_alarm_sound::result(3,false))["ok"].as_bool());
    auto timer=parse(R"({"ok":true,"id":2,"seconds":320,"mode":"alert","label":"private","activeTimers":[
        {"id":1,"mode":"sleep","label":"private","totalSec":123,"remainingSec":1},
        {"id":2,"mode":"alert","label":"private","totalSec":320,"remainingSec":319}]})");
    r=alarm_receipt("manage_timer",timer);
    assert(r["ok"].as_bool() && r["seconds"].as_int()==320 && !r.get("id") && !r.get("activeTimers") && r.dump().find("private")==std::string::npos);
    for (auto k:{"mode","seconds","id","activeTimers","ok"}) {
        auto invalid=timer;
        invalid.obj_val.erase(k);
        assert(!alarm_receipt("manage_timer",invalid)["ok"].as_bool());
    }
    timer["id"]=Value::make_int(1);
    assert(!alarm_receipt("manage_timer",timer)["ok"].as_bool());
    timer["id"]=Value::make_int(2);
    timer["seconds"]=Value::make_num(std::numeric_limits<double>::quiet_NaN());
    assert(!alarm_receipt("manage_timer",timer)["ok"].as_bool());
}

int main() {
    phrases();
    negatives();
    schedule();
    receipts();
}
