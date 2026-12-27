#ifdef NDEBUG
#undef NDEBUG
#endif
#include "assistant/grounded_command.hpp"
#include "assistant/native_alarm_sound.hpp"
#include <cassert>
#include <iostream>

using namespace openstation;
using namespace openstation::live_v3;
using Target = GroundedTarget;
using Music = ShortMusicCommand;
using Op = VolumeOperation;
using Offer = GroundedGate::Offer;
using Value = json::Value;
const std::string names = "▁а ли са @алиса\nАлис\nЯндекс\nДжарвис\nМакс";
const auto empty = Value::make_obj();

void check(bool valid, const std::string& phrase) {
    if (!valid) std::cerr << "Unexpected result for synthetic fixture: " << phrase << '\n';
    assert(valid);
}

void speaker() {
    for (int n=0;n<=100;++n) {
        const auto digit=std::to_string(n);
        for (auto prefix: {"Громкость ", "Громкость будильника "}) {
            for (auto suffix: {"","%"," процентов"}) {
                const auto phrase=std::string("Алиса, ")+prefix+digit+suffix+".";
                auto c=grounded_command(phrase,names);
                const bool alarm=std::string(prefix).find("будильника")!=std::string::npos;
                if (alarm && n==0) {check(!c,phrase);continue;}
                check(c && c->target==(alarm?Target::AlarmVolume:Target::Volume),phrase);
                check(c->volume.operation==Op::Absolute && c->volume.amount==(!*suffix&&n<=10?10*n:n),phrase);
                check(valid_volume_request(volume_command_args(c->volume),!alarm),phrase);
                if (alarm) check(native_alarm_sound::volume_percent(volume_command_args(c->volume)) == c->volume.amount,phrase);
            }
        }
    }
    for (auto s:{"Громкость пять","Джарвис, громкость на пять","Alice, поставь громкость до 5!", "Алис, громкость 50%"}) {
        auto c=grounded_command(s,names);
        check(c && c->target==Target::Volume && c->volume.amount==50,s);
    }
    for (auto s:{"Громкость будильников пять", "Алиса, громкость на будильнике на пять",
                 "Установи громкость для будильника 5","Установи громкость будильника на пять"}) {
        auto c=grounded_command(s,names);
        check(c && c->target==Target::AlarmVolume && c->volume.amount==50,s);
    }
    for (auto s:{"Яндекс, потише", "Сделай, пожалуйста, чуть тише!", "Алис, убавь громкость",
        "сделай музыку потише", "Алиса, тише на пять процентов"}) {
        auto c=grounded_command(s,names,5);
        check(c && c->target==Target::Volume && c->volume.operation==Op::Relative && c->volume.amount==-5,s);
    }
    for (auto s : {"Джарвис громче", "Погромче сделай звук!","Алиса, сделай музыку погромче"}) {
        auto c=grounded_command(s,names);
        check(c && c->target==Target::Volume && c->volume.operation==Op::Relative && c->volume.amount==kVoiceVolumeStep,s);
    }
    auto c=grounded_command("Убавь музыку до двадцати пяти процентов",names);
    assert(c && c->target==Target::Volume && c->volume.operation==Op::Absolute && c->volume.amount==25);
    c=grounded_command("Алиса, громкость будильника десять",names);
    assert(c && c->target==Target::AlarmVolume && c->volume.amount==100);
    c=grounded_command("Громкость три процента",names);
    assert(c && c->target==Target::Volume && c->volume.amount==3);
    c=grounded_command("Громкость пятьдесят пять",names);
    assert(c && c->target==Target::Volume && c->volume.amount==55);
}

void local() {
    const std::pair<const char*,Music> cases[] = {
        {"Пауза",Music::Pause},{"Макс, поставь музыку на паузу!",Music::Pause},
        {"Алис, дальше",Music::Next},{"Alice, следующая песня",Music::Next},
        {"Включи следующий трек",Music::Next},{"Яндекс, предыдущий трек",Music::Prev},
        {"Назад",Music::Prev},{"Алиса, назад, пожалуйста.",Music::Prev},
        {"Алиса, продолжи",Music::Resume},{"Jarvis, возобнови музыку!",Music::Resume},
        {"Выключи музыку",Music::Stop},{"Останови воспроизведение",Music::Stop}
    };
    for (const auto& [s,music]:cases) {
        auto c=grounded_command(s,names);
        check(c && c->target==Target::Music && c->music==music,s);
    }
    for (auto s:{"Алиса, включи свет!", "Алис включи свет", "включи свет в этой комнате", "Включи свет, пожалуйста."}) {
        auto c=grounded_command(s,names);
        check(c && c->target==Target::RoomLight && c->light_on,s);
    }
    for (auto s:{"выключи свет","Яндекс, выключи свет в этой комнате","Пожалуйста, выключи свет!",
                 "Алиса. Выключи свет в этой комнате, пожалуйста."}) {
        auto c=grounded_command(s,names);
        check(c && c->target==Target::RoomLight && !c->light_on,s);
    }
    assert(!grounded_command("Макс, пауза","Алиса"));
    assert(!grounded_command("Не включи свет","не"));
    assert(!grounded_command("Если громкость пять","если"));
    assert(grounded_command("Эй, Джарвис, пауза","▁эй ▁джар вис @эй джарвис"));
}

void reject() {
    for(auto s:{""," ", "Алиса", "Алис!","не ставь на паузу","не делай громче","если громче",
        "А если громче на пятнадцать процентов?", "А если громкость 5","Если выключи свет",
        "скажи громкость пять","проговори слово пауза","Скажи: дальше","Что значит вперед",
        "громкость 10?","Пауза?","Алиса, тише...","громкость 5,","‘громкость 5’",
        "'поставь на паузу'","«тише»","«Алиса включи свет»", "“выключи музыку”",
        "Алиса, громкость", "громкость 8 или 10", "громкость 5 5", "громкость 101",
        "Громкость −5", "громкость ½", "громкость 2.1", "громкость -15", "громкость 0,1%",
        "тише на 0","громче 15","тише на","чуть","повыше","давай громкость","Сделай повыше",
        "громкость 5,   ","громкость двадцать. Пять!","громкость двадцать, пять",
        "Громче. На три","прибавь, громче","А громкость 5","Включи. Свет.",
        "Громкость будильника 0","Громкость будильника","тише будильник","убавь громкость будильника на пять",
        "Громкость телевизора 5", "громкость в спальне 7","тише наушники","включи свет в спальне",
        "включи свет на кухне","выключи весь свет","Включи свет завтра","Установи будильник на 10",
        "громкость 3 и дальше","тише потом выключи свет","пауза, погода","Включи свет и выключи музыку",
        "Поставь музыку на паузу и включи свет в этой комнате","Пауза. Громкость 3", "ещё раз","продолжи сказку",
        "Включи музыку","следующая серия","назад на 5 минут","назад в меню", "Алиса, хватит","Стоп!",
        "Который час", "Алиса, скажи время", "погода в Москве","Пауза 1","пауза ５","🎶 пауза",
        "3 Алиса громкость 5","Алиса3 тише","Алиса\nпауза", "громче и не выключай музыку"}) {
        check(!grounded_command(s,names),s);
    }
    for (auto s:{"Пауза","выключи свет","дальше","Громкость будильника 10","громче","назад"}) {
        for (auto extra:{" и дальше"," в гостиной"," либо на кухне"," через час"," а потом включи свет"})
            check(!grounded_command(std::string(s)+extra,names),s);
    }
    assert(!grounded_command(std::string("пауза\0",11),names));
    assert(!grounded_command(std::string(220,' ')+"громче",names));
    assert(!grounded_command(std::string("пауза")+"\xD0",names));
}

void gate() {
    GroundedGate g;
    assert(g.request(1,empty,0)==Offer::Pending);
    assert(!g.take_due(1,true));
    g.final("Алиса!",names,100);
    g.user_end();
    assert(!g.take_due(300,true));
    g.final("Громкость пять",names,400);
    g.user_end();
    assert(!g.take_due(879,true));
    assert(!g.take_due(880,false));
    assert(g.request(1,empty,887)==Offer::Duplicate);
    auto d=g.take_due(900,true);
    assert(d && d->id==1 && d->command && d->command->volume.amount==50);
    assert(!g.take_due(999,true));
    assert(g.request(1,empty,1100)==Offer::Duplicate);
    assert(g.request(2,empty,1100)==Offer::Refused);
    assert(!g.take_due(1200,true));

    GroundedGate forged;
    assert(forged.request(65,empty,0)==Offer::Refused);
    assert(forged.request(0,empty,0)==Offer::Refused);
    assert(forged.request(64,empty,0)==Offer::Pending);
    auto tampered=empty;
    tampered["percent"]=Value::make_int(100);
    assert(forged.request(64,tampered,20)==Offer::Duplicate);
    forged.final("громкость 1",names,30);
    d=forged.take_due(500,true);
    assert(d && d->id==64 && !d->command);

    GroundedGate f;
    f.final("Пауза",names,0);
    f.user_end();
    assert(!f.take_due(550,true));
    assert(f.request(14,empty,600)==Offer::Pending);
    d=f.take_due(600,true);
    assert(d && d->id==14 && d->command && d->command->music==Music::Pause);
    GroundedGate uncertain;
    uncertain.final("Выключи свет",names,0);
    uncertain.user_end();
    assert(uncertain.request(3,empty,100)==Offer::Pending);
    assert(!uncertain.take_due(2999,false));
    d=uncertain.take_due(3000,true);
    assert(d && !d->command);
    for(int test=0;test<11;++test){
        GroundedGate q;
        auto args=empty;
        if(test==0)args["text"]=Value::make_str("включи свет");
        if(test==1)args=Value::make_arr();
        if(test==2)args=Value{};
        if(test==3)q.cancel();
        if(test==4)q.final("Дальше",names,0);
        if(test==4)q.user_end();
        const int time=test==4?3000:100;
        assert(q.request(2,args,time)==Offer::Pending);
        if(test!=4&&test!=5)q.final(test==6?"Алиса включи":test==7?"Какая погода":"Включи свет",names,130);
        if(test!=4&&test!=5)q.user_end();
        if(test==8)q.final("на кухне",names,205);
        if(test==9)assert(q.request(3,empty,400)==Offer::Refused);
        if(test==5)assert(!q.take_due(3099,true));
        const int deadline=test==5?3100:test==4?3000:700;
        auto denied=q.take_due(deadline,true,test==10);
        assert(denied && denied->id==2 && !denied->command);
        assert(!q.take_due(deadline+1,true));
    }
}

void boundaries() {
    // Neither a transcript without turn_end, nor turn_end without a
    // transcript can authorize any part of the next user turn.
    GroundedGate missing;
    missing.input();
    missing.user_end();
    missing.final("Выключи свет",names,200);
    missing.user_end();
    assert(missing.request(1,empty,300)==Offer::Pending);
    auto refused=missing.take_due(800,true);
    assert(refused && !refused->command);

    GroundedGate delayed;
    delayed.final("громкость 3",names,0);
    assert(delayed.request(1,empty,1)==Offer::Pending);
    assert(!delayed.take_due(500,true));
    delayed.user_end();
    auto accepted=delayed.take_due(501,true);
    assert(accepted && accepted->command && accepted->command->volume.amount==30);
    assert(!delayed.blocked());
    delayed.input();
    assert(delayed.blocked()); // a queued write must be cancelled too

    for (int reason=0;reason<5;++reason) {
        GroundedGate g;
        g.final("Включи свет",names,0);
        assert(g.has_final() && g.request(2,empty,50)==Offer::Pending);
        if (reason!=1) g.user_end();
        if (reason==0) g.input();
        if (reason==1) g.final("Включи свет",names,70);
        if (reason==2) g.user_end();
        if (reason==3) g.final("на кухне",names,300);
        if (reason==4) g.final("",names,60);
        auto denied=g.take_due(490,true);
        assert(g.blocked() && denied && !denied->command && !g.pending());
    }

    GroundedGate never_ended;
    never_ended.request(1,empty,0);
    never_ended.final("Пауза",names,10);
    assert(!never_ended.take_due(2999,true));
    auto timeout=never_ended.take_due(3000,true);
    assert(timeout && !timeout->command);
}

int main() {
    speaker();local();reject();gate();boundaries();
    std::cout << "grounded_command_test OK\n";
}
