#include "assistant/live_actions.hpp"
#include "assistant/live_trial.hpp"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <string>

using namespace openstation::live_v3;
using openstation::json::Value;
static const std::string names="алиса\nалис\nяндекс";
static void check_permission() {
    int takes=0, reads=0;
    int64_t once=1000, primary=1000;
    auto trial=[&](bool take){if(take) ++takes;else ++reads;return once;};
    auto normal=[&]{return primary;};
    assert(!claim_permission(8,9,0,1000,trial,normal));
    assert(!claim_permission(8,8,0,0,trial,normal));
    // Same timestamp, different scopes. Primary cannot consume a newer trial.
    assert(claim_permission(8,8,0,1000,trial,normal)==1000);
    assert(!takes && !reads);
    assert(claim_permission(8,8,8,1000,trial,normal)==1000);
    assert(takes==1 && reads==1);
    once=0;
    assert(!claim_permission(8,8,8,1000,trial,normal)); // no promotion to primary
    once=1001;
    assert(!claim_permission(8,8,8,1000,trial,normal));
    assert(takes==1); // later ticket not consumed
    assert(!claim_permission(8,8,8,1000,[](bool take){return take?1001:1000;},normal));
    primary=0;
    assert(!claim_permission(8,8,0,1000,trial,normal));
    assert(takes==1);

    ActionEpoch issued{8,5,4,3,1000};
    auto current=issued;
    auto valid=[&]{return issued.current(current,8,0,1000);};
    assert(valid());
    assert(!issued.current(current,7,0,1000));
    assert(!issued.current(current,8,8,1000));
    assert(!issued.current(current,8,0,1001));
    current.ticket=0;assert(!valid()); // consent withdrawn while queued
    current=issued; ++current.generation; assert(!valid());
    current=issued; ++current.pcm; assert(!valid());
    current=issued; ++current.interruption; assert(!valid());
    current=issued; ++current.sid; assert(!valid());
}

// A delayed WebRTC reply can arrive while the second half of a sentence
// is already in the local microphone buffer. Playback must not override it.
static void check_audio_handoff() {
    for (int scenario=0;scenario<5;++scenario) {
        Trial audio(1000);
        audio.preroll(24000);
        assert(audio.ready_at(3000));
        for (int i=0;i<100;++i) audio.before_write(3000+i*20);
        ActionGate gate;
        gate.final("Включи свет",names,5000);
        gate.user_end();
        gate.request(1,Value::make_obj(),5020);
        ActionBoundary input;
        const auto activity=scenario==1 ? 2200 : 1400;
        input.watch(activity);
        int16_t tail[320]{};
        if (scenario==2) tail[319]=700;
        input.seal(audio,activity,false,tail,320);
        assert(audio.answer(5050)==false); // no question published from a tool
        audio.transcript("Включи свет",names);
        assert(audio.answer(5060)); // early acknowledgement from the model
        input.observe(activity,scenario==3);
        if (scenario==4) gate.input(); // late "в спальне" before another final
        input.observe(activity,false);
        const auto result=gate.take_due(5500,input.settled(5500),input.blocked());
        assert(result && result->command.has_value()==(scenario==0));
        assert(!gate.take_due(5550,true));
    }
}

int main() {
    check_permission();
    check_audio_handoff();
    const auto empty=Value::make_obj();
    for(const auto* sentence: {"Громкость 3", "Алиса, выключи свет.", "Пауза",
               "Поставь будильник на 10:15, 10:20, 10:30, 10:40", "Поставь таймер на 5 минут",
               "Включи мою волну","Алиса, открой Ютуб."}) {
        ActionGate gate;
        assert(gate.request(1,empty,100)==ActionGate::Offer::Pending);
        assert(!gate.take_due(400,true));
        gate.final(sentence,names,500,10);
        gate.user_end();
        assert(!gate.take_due(979,true));
        assert(!gate.take_due(980,false));
        auto r=gate.take_due(990,true);
        assert(r && r->command);
        assert(!gate.take_due(1000,true));
        assert(gate.request(2,empty,1100)==ActionGate::Offer::Refused);
        assert(!gate.take_due(1600,true));
    }
    for (const auto* prefix : {"не", "если"}) {
        for (const auto* phrase: {"поставь таймер на 1 минуту","включи свет","открой приложение Кинопоиск",
                                   "отключи все будильники","включи музыку","запусти мою волну","громкость 10"}) {
            const auto s=std::string(prefix)+" "+phrase;
            assert(!station_action(s,prefix,10)); // alias must not erase the guard word
            ActionGate gate;
            gate.final(s,prefix,50,10);
            gate.user_end();
            gate.request(1,empty,100);
            auto denied=gate.take_due(600,true);
            assert(denied && !denied->command);
        }
    }
    {
        ActionGate gate;
        gate.input();
        gate.user_end(); // missing user_final followed by another command
        gate.final("Выключи все будильники",names,300);
        gate.user_end();
        gate.request(1,empty,500);
        auto denied=gate.take_due(900,true);
        assert(denied && !denied->command);
    }
    {
        ActionGate gate;
        gate.final("Алиса!",names,200);
        gate.user_end();
        gate.request(1,empty,500);
        assert(!gate.take_due(2100,true));
        auto denied=gate.take_due(3500,true);
        assert(denied && !denied->command);
    }
    for(const auto* text: {"Не включи свет","Алиса","Сколько сейчас времени?",
          "«Включи музыку»","Можешь открыть приложение?", "Не меняй будильник",
          "Давай включи музыку и выключи все будильники", "Выключи свет в спальне и открой YouTube",
          "Пауза или громкость 2", "Алиса, если жарко, выключи свет",
          "Сколько громкость?", "Прочитай: включи свет", "включи свет 30%"}){
        assert(!station_action(text,names,10));
    }
    auto v=station_action("Алиса, громкость 3",names,10);
    assert(v && std::get<GroundedCommand>(*v).volume.amount==30);
    auto a=station_action("Громкость будильника 10",names,10);
    assert(a && std::get<GroundedCommand>(*a).target==GroundedTarget::AlarmVolume);
    assert(std::get<GroundedCommand>(*a).volume.amount==100);
    auto b=station_action("Включи свет",names,10);
    assert(b && std::get<GroundedCommand>(*b).light_on);
    auto c=station_action("Выключи свет",names,10);
    assert(c && !std::get<GroundedCommand>(*c).light_on);
    auto tpl=control_tool();
    assert(tpl["inputSchema"]["properties"].obj_val.empty());
    assert(!tpl["inputSchema"]["additionalProperties"].as_bool());
    auto unknown=level_status(Value{},false);
    assert(!unknown["ok"].as_bool());
    Value reply=Value::make_obj();
    reply["ok"]=Value::make_bool(true);
    reply["volumePercent"]=Value::make_int(40);
    reply["private"]=Value::make_str("hidden");
    auto level=level_status(reply,true);
    assert(level["alarmVolumePercent"].as_int()==40 && !level.get("private"));
    reply["volumePercent"]=Value::make_int(101);
    assert(!level_status(reply,false)["ok"].as_bool());
}
