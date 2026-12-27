#include "assistant/volume_command.hpp"
#include "assistant/command_transcript_gate.hpp"
#include "assistant/short_music_command.hpp"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <limits>
#include <iostream>
using namespace openstation;
using O=VolumeOperation;
void expect(const std::string& phrase,O op,int value=0,const std::string& names="алиса") {
    auto c=parse_volume_command(phrase,names);
    if(c.operation!=op||c.amount!=value) {
        std::cerr<<"Mismatch: "<<phrase<<" op="<<int(c.operation)<<" value="<<c.amount<<"\n";
        std::abort();
    }
}
std::string spoken(int n) {
    const char* small[]={"ноль","один","два","три","четыре","пять","шесть","семь","восемь","девять","десять","одиннадцать","двенадцать","тринадцать","четырнадцать","пятнадцать","шестнадцать","семнадцать","восемнадцать","девятнадцать"};
    const char* tens[]={"","","двадцать","тридцать","сорок","пятьдесят","шестьдесят","семьдесят","восемьдесят","девяносто"};
    if(n==100)return "сто";
    if(n<20)return small[n];
    return std::string(tens[n/10])+(n%10?" "+std::string(small[n%10]):"");
}
int main() {
    using json::Value;
    auto args = Value::make_obj();
    assert(!valid_volume_request(args, true) && !valid_volume_request(args, false));
    for (double n : {-1., 0.5, 100.1, 101., 1e40, std::numeric_limits<double>::infinity(),
                     std::numeric_limits<double>::quiet_NaN()}) {
        args["percent"] = Value::make_num(n);
        assert(!valid_volume_request(args, false) && !valid_volume_request(args, true));
    }
    args["percent"] = Value::make_str("30");
    assert(!valid_volume_request(args, false));
    args["percent"] = Value::make_int(100);
    assert(valid_volume_request(args, false) && valid_volume_request(args, true));
    args["target"] = Value::make_str("headphones");
    assert(valid_volume_request(args, false) && !valid_volume_request(args, true));
    args["target"] = Value::make_str("unknown");
    assert(!valid_volume_request(args, false));
    args["target"] = Value::make_str("all");
    args["direction"] = Value::make_str("up");
    assert(!valid_volume_request(args, false));
    args.obj_val.erase("percent");
    assert(valid_volume_request(args, false));
    args["steps"] = Value::make_int(11);
    assert(!valid_volume_request(args, false));
    args["steps"] = Value::make_int(1);
    assert(valid_volume_request(args, false));
    args["direction"] = Value::make_str("mute");
    assert(!valid_volume_request(args, false));
    args.obj_val.erase("steps");
    assert(valid_volume_request(args, false));
    args = Value::make_obj();
    args["deltaPercent"] = Value::make_int(-100);
    assert(valid_volume_request(args, true) && !valid_volume_request(args, false));
    args["deltaPercent"] = Value::make_int(-101);
    assert(!valid_volume_request(args, true));
    args["deltaPercent"] = Value::make_int(10);
    args["percent"] = Value::make_int(30);
    assert(!valid_volume_request(args, true) && !valid_volume_request(args, false));

    // Exhaust the full public percentage range in both ASR representations.
    for(int n=0;n<=100;++n)for(const auto& token:{std::to_string(n),spoken(n)}) {
        expect("Алиса, громкость "+token+" процентов.",O::Absolute,n);
        expect("поставь громкость на "+token+"%",O::Absolute,n);
        expect("а если громче на "+token+" процентов?",O::Relative,n);
        expect("тише на "+token+" процентов",O::Relative,-n);
        const int level = (n >= 1 && n <= 10) ? n * 10 : n;
        expect("громкость "+token,O::Absolute,level);
        expect("громкость на "+token,O::Absolute,level);
        expect("поставь громкость на "+token,O::Absolute,level);
        expect("уменьши громкость до "+token,O::Absolute,level);
        expect("тише на "+token,O::Relative,-n);
        expect("громче на "+token,O::Relative,n);
        expect("громкость "+token+" пунктов",O::Absolute,n);
    }
    for (int n = 1; n <= 100; ++n) {
        for (auto number : {std::to_string(n), spoken(n)}) {
            auto alarm = parse_alarm_volume_command("громкость будильника " + number, "алиса");
            assert(alarm.operation == O::Absolute && alarm.amount == (n <= 10 ? n * 10 : n));
            assert(parse_alarm_volume_command("громкость будильника " + number + "%", "алиса").amount == n);
            assert(parse_volume_command("громкость будильника " + number, "алиса").operation == O::None);
        }
    }
    assert(parse_alarm_volume_command("Установи громкость будильника на пять", "алиса").amount == 50);
    assert(parse_alarm_volume_command("убавь громкость будильника на пять", "алиса").operation == O::None);
    assert(parse_alarm_volume_command("громкость три", "алиса").operation == O::None);
    assert(parse_alarm_volume_command("не ставь громкость будильника 10", "алиса").operation == O::None);
    assert(parse_alarm_volume_command("громкость будильника 0", "алиса").operation == O::None);
    assert(mentions_alarm_volume("Громкость будильника 10"));
    assert(!mentions_alarm_volume("Громкость 10"));
    expect("Алиса, громкость пятнадцать процентов.",O::Absolute,15);
    expect("А если громче на пятнадцать процентов?",O::Relative,15);
    expect("Алиса тише",O::Relative,-kVoiceVolumeStep);
    expect("Алиса, сделай, пожалуйста, музыку тише на пять процентов",O::Relative,-5);
    expect("Сделай потише музыку",O::Relative,-kVoiceVolumeStep);
    expect("Прибавь музыку на 7 процентов",O::Relative,7);
    expect("Убавь музыку до двадцати",O::Absolute,20);
    expect("Убавь музыку в спальне",O::None);
    expect("Не прибавь музыку",O::None);
    expect("Сделай музыку потише и включи свет",O::None);
    expect("сделай музыку потише",O::Relative,-kVoiceVolumeStep);
    expect("увеличь громкость",O::Relative,kVoiceVolumeStep);
    expect("снизь громкость до двадцати пяти процентов",O::Absolute,25);
    expect("Джарвис громкость 57%",O::Absolute,57,"джарвис");
    expect("Макс, пожалуйста, сделай громче на 7 процентов",O::Relative,7,"макс");
    expect("Jarvis громкость 15",O::Absolute,15,"джарвис");
    expect("громче на один процентный пункт",O::Relative,1);
    expect("тише на два процентных пункта",O::Relative,-2);
    expect("громкость 00085%",O::Absolute,85);
    for(const auto* n:{"101","150","000150","100000000000000000000","сто один","сто двадцать",
                      "двести","тысяча","сто ноль","0,5",".5",",5","15½","1/2","½","пять запятая три",
                      "пять целых три десятых","+ 15","- 15","плюс","процентных"}) {
        for(const auto* prefix:{"громкость ","поставь громкость на ","громче на ","убавь звук до "}) {
            const auto request = std::string(prefix)+n+" процентов";
            expect(request,O::Clarify);
            auto args = volume_command_args(parse_volume_command(request,"алиса"));
            assert(!args.get("percent") && !args.get("deltaPercent"));
        }
    }
    expect("громче на сто двадцать процентов",O::Clarify);
    expect("громкость 100000000000000000000",O::Clarify);
    expect("громкость 100,1%",O::Clarify);
    expect("сделай громкость до",O::Clarify);
    expect("прибавь громкость на процентов",O::Clarify);
    expect("убавь громкость на 2 процентных",O::Clarify);
    expect("«Алиса, громче на сорок процентов»",O::None);
    for(const auto* s:{"громкость 15 или 57","громкость 15 57","громкость -15","громкость −15","громкость - 15",
        "громкость 15.5%","громкость 15,5 процента","громкость полтора процента","тише на","громкость",
        "громче 15","громкость двадцать тридцать","громкость на сколько-то процентов"}) expect(s,O::Clarify);
    for(const auto* s:{"Алиса стоп","Алиса расскажи сказку","пауза","дальше","продолжи","не делай громче",
        "скажи громкость пятнадцать","что значит громче","громкость 15 и поставь музыку","сделай голос тише",
        "увеличь громкость сабвуфера до 15","громкость телевизора 15","какая сейчас громкость",
        "сделай громкость в два раза тише","увеличь бас","добавь пятнадцать","поставь музыку",
        "установи громкость низкочастотного канала на 15","громкость в спальне пятнадцать процентов"})expect(s,O::None);
    expect("Алиса громкость 15",O::None,0,"макс");
    auto absolute=volume_command_args(parse_volume_command("громкость 15","алиса"));
    assert(absolute.get("percent")->as_int()==15&&!absolute.get("deltaPercent"));
    auto relative=volume_command_args(parse_volume_command("громче на 15","алиса"));
    assert(relative.get("deltaPercent")->as_int()==15&&!relative.get("percent"));
    // Reproduce the reported race: speculative 57 must stay queued until final
    // transcript 15; streaming partial numbers must not execute a second command.
    CommandTranscriptGate gate;live::LiveEvent e;e.kind=live::LiveEvent::Kind::ToolCalls;
    live::ToolCall call;call.name="set_volume";call.args=absolute;call.args["percent"]=json::Value::make_int(57);e.calls.push_back(call);
    assert(gate.stash(e,100));assert(!gate.ready(true,200));
    e={};e.kind=live::LiveEvent::Kind::UserTextDelta;e.text="Алиса громкость пять";gate.input(e,300);assert(!gate.ready(true,400));
    e.text="Алиса громкость пятнадцать процентов";e.user_text_final=true;gate.input(e,500);
    assert(gate.ready(true,500));assert(parse_volume_command(gate.text,"алиса").amount==15);
    gate.held.clear();gate.resolved=true;assert(gate.held.empty());
    gate.reset();e={};e.kind=live::LiveEvent::Kind::UserTextDelta;e.text="Джарвис громче на ";gate.input(e,600);
    e.text="двадцать пять процентов";e.user_text_finished=true;gate.input(e,650);
    assert(gate.ready(false,650));expect(gate.text,O::Relative,25,"джарвис");
    assert(short_voice_stop("Макс стоп","макс"));
    assert(short_music_command("Алиса дальше","алиса")==ShortMusicCommand::Next);
    // Custom configurable default step (voiceVolumeStep from Web UI)
    assert(parse_volume_command("Алиса тише","алиса",12).amount==-12);
    assert(parse_volume_command("увеличь громкость","алиса",15).amount==15);
    assert(parse_volume_command("громче на 7 процентов","алиса",15).amount==7);
    std::cout<<"PASS numeric/spoken 0..100, relative/absolute, unsafe inputs, names and transcript ordering\n";
}
