#include "assistant/compound_command.hpp"
#include "assistant/focus_request.hpp"
#include <cassert>
#include <cstdlib>
#include <iostream>

static void check(const char* request, bool expected) {
    if (openstation::compound_command(request) != expected) {
        std::cerr << "Unexpected command classification for " << request << '\n';
        std::abort();
    }
}

int main() {
    using namespace openstation;
    using json::Value;
    assert(screen_focus::only("Выдели соседнее приложение слева от Маркета и скажи, как оно называется. Не запускай."));
    assert(screen_focus::only("Переведи выделение на Радио, не включай его"));
    assert(screen_focus::only("Выдели «Открой дверь»"));
    assert(screen_focus::only("Сдвинь фокус вправо"));
    assert(!screen_focus::only("Открой виджеты и выдели календарь"));
    assert(!screen_focus::only("Выдели левую и нажми ОК"));
    assert(!screen_focus::only("Открой Маркет"));
    assert(!screen_focus::only("Расскажи про фокус камеры"));
    assert(!screen_focus::only("Не выделяй календарь"));
    auto args=Value::make_obj();
    std::string name="manage_apps";
    args["app"]=Value::make_str("Маркет");
    args["action"]=Value::make_str("open");
    assert(screen_focus::constrain(name,args) && args["action"].as_str()=="inspect" && !args.get("app"));
    args["action"]=Value::make_str("select");
    args["element"]=Value::make_str("e4-8");
    assert(screen_focus::constrain(name,args) && args["action"].as_str()=="focus" && args["element"].as_str()=="e4-8");
    name="remote_control";
    args["action"]=Value::make_str("ok");
    assert(screen_focus::constrain(name,args) && name=="manage_apps" && args["action"].as_str()=="inspect");
    args["action"]=Value::make_str("key");
    args["key"]=Value::make_str("center");
    assert(screen_focus::constrain(name,args) && args["action"].as_str()=="inspect");
    name="play_video";
    args["action"]=Value::make_str("play");
    assert(screen_focus::constrain(name,args) && name=="manage_apps" && args["action"].as_str()=="inspect");
    for (auto s : {
        "Поставь громкость на пять и включи музыку",
        "Включи музыку и выключи свет",
        "Громкость 3, открой Кинопоиск",
        "Включи свет и музыку",
        "Открой приложение, найди фильм и нажми воспроизвести",
        "Следующий трек и погромче",
        "Поставь будильник, а потом включи свет",
        "Поставь таймер на 5 минут и будильник на семь",
        "Поставь на паузу и скажи, который час",
        "потише и дальше",
        "Сначала поставь будильник. Затем проверь погоду.",
        "Включи Король и Шут и погаси свет",
        "Включи «Король и Шут» и сделай потише",
        "Включи свет поставь таймер на пять минут",
        "Громкость пять включи музыку",
        "Включи музыку громкость 5",
        "Открой ютуб выключи свет",
        "Set the volume to 5 open YouTube",
        "Позови меня через час и выключи музыку",
        "Покажи время и погоду",
        "Какая сейчас погода? И выключи свет",
        "Сколько времени и какая погода",
        "What time is it and play music",
        "Turn off the TV and play music",
        "Set the volume to 50%, then open YouTube",
        "Play rock and roll and dim the lights",
        "Open Netflix and search for Tom and Jerry",
        "Volume 7 and play my playlist",
        "Turn on the lights and the TV",
        "Play 'Stop and Go' and turn the lights off",
        "Play “Earth, Wind & Fire” and open the blinds",
        "Turn off the lamp; play music",
    }) check(s, true);
    for (auto s : {
        "", "и", "and", "Громкость 5", "Включи музыку",
        "Открой Кинопоиск", "Сделай музыку потише",
        "Включи группу Король и Шут", "Поставь Песню льда и пламени",
        "Включи «Выключи свет и поставь чайник»",
        "Включи \"Включи и выключи\"",
        "Найди фильм Иван Васильевич меняет профессию",
        "Прочитай «Скажи время. Включи музыку»",
        "Скажи, какая сейчас погода?", "Какая сейчас погода?",
        "Включи музыку и не выключай свет",
        "Включи музыку или открой радио",
        "поставь таймер на час и пять минут",
        "Найди песни Короля и Шута",
        "поставь громкость 5 процентов",
        "Открой, пожалуйста, приложение",
        "Play Simon and Garfunkel", "Play Earth, Wind and Fire", "Play Tom and Jerry",
        "Play music on Google Play",
        "Open Google Play Music",
        "Включи видео Том и Джерри на Ютубе",
        "Play rock and roll", "Play “Turn on the lights and stop”",
        "play 'open and close'", "play music and don't turn on the lights",
        "Turn on the TV or play music",
        "Play, please, my favorite song",
        "set a timer for one hour and two minutes",
    }) check(s,false);
    std::cout << "PASS compound command routing\n";
}
