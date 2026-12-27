#ifdef NDEBUG
#undef NDEBUG
#endif
#include "assistant/live_apps.hpp"
#include <cassert>
#include <iostream>

using namespace openstation;
using namespace openstation::live_v3;
using json::Value;
const std::string names="▁а ли са @алиса\nАлис\nЯндекс\nДжарвис\nЭй станция";
using app_detail::field;
using app_detail::yes;

void check(bool valid,const std::string& phrase){
    if (!valid) std::cerr << "Unexpected result for synthetic fixture: " << phrase << '\n';
    assert(valid);
}
Value object(const std::string& json){
    Value v;assert(json::Parser::parse(json,v));return v;
}
Value row(const char* pkg,const char* label){
    auto r=Value::make_obj();r["package"]=Value::make_str(pkg);r["label"]=Value::make_str(label);return r;
}

void opening(){
    const std::pair<const char*,const char*> fixtures[]={
        {"Алиса, открой приложение Кинопоиск.","Кинопоиск"},
        {"Эй, Станция, запусти Кино Поиск HD","Кинопоиск"},
        {"Запусти Смарттуб","SmartTube"},{"Яндекс, открой Смарт Тьюб!","SmartTube"},
        {"Открой SmartTube Next","SmartTube"},{"Алис, запусти YouTube","YouTube"},
        {"Alice, запусти Ютуб","YouTube"},{"Включи Ютюб на телевизоре","YouTube"},
        {"Открой приложение ВК Видео","VK Видео"},{"Открой RUTUBE на ТВ","RUTUBE"},
        {"Джарвис, пожалуйста, открой Окко","Okko"},{"Запусти приложение Лампа","LAMPA"},
        {"Открой Плекс, пожалуйста.","Plex"},{"Открой VLC","VLC"},{"Запусти Коди","Kodi"}
    };
    for(auto [s,name]:fixtures){
        auto c=app_command(s,names);check(c&&c->tool=="manage_apps",s);
        check(field(c->args,"action")=="open"&&field(c->args,"app")==name&&c->args.obj_val.size()==2,s);
    }
    assert(!app_command("Алиса, запусти Ютуб","Джарвис"));
}
void video(){
    struct Case { const char *s,*app,*query,*action; };
    for(auto [s,app,q,a]:{
        Case{"Алиса, включи видео Полёт марсохода на Ютубе!","YouTube","Полёт марсохода","play"},
        Case{"Покажи мне на YouTube видео про Юпитер","YouTube","про Юпитер","play"},
        Case{"Яндекс, найди в СмартТубе Как устроен телескоп","SmartTube","Как устроен телескоп","search"},
        Case{"Поищи в Smart Tube марсоход 2021","SmartTube","марсоход 2021","search"},
        Case{"Пожалуйста, найди на Ютюбе видео Луна 4K.","YouTube","Луна 4K","search"},
        Case{"Эй станция, включи на YouTube Me at the zoo","YouTube","Me at the zoo","play"},
        Case{"Запусти ролик Роботы-2 в Смарттубе","SmartTube","Роботы-2","play"}
    }){
        auto c=app_command(s,names);check(c&&c->tool=="play_video",s);
        check(field(c->args,"query")==q&&field(c->args,"action")==a&&field(c->args,"app")==app,s);
        check(c->args.obj_val.size()==3&&tv_video::target(app),s);
    }
}

void refusals(){
    for(auto s:{"","Алиса","Алиса запусти","Открой приложение","Если запусти YouTube","Не открывай приложение YouTube",
        "Алиса, не запусти Кинопоиск","Скажи запусти Кинопоиск","Как запустить Кинопоиск",
        "Алиса, открой приложение Кинопоиск?", "Запусти приложение «Кинопоиск»", "'запусти ютуб'",
        "Открой приложение \"YouTube\"","Открой приложение запусти Кинопоиск",
        "Запусти приложение com.android.settings","Открой приложение com.perkthefox.station.home",
        "Открой приложение org.smarttube.stable","Запусти ru.kinopoisk.tv", "Открой приложение Системные настройки",
        "Запусти лаунчер","Открой маркет","Установи приложение Кинопоиск","Открой браузер",
        "Включи лампу","Включи свет","Открой музыку","Открой Яндекс Музыку","Включи Трек на Ютубе",
        "Поставь будильник","Поставь таймер на 5 минут","Назад","Включи видео","Включи видео на YouTube",
        "Алиса, открой умный дом","Громкость 5","Который час","Алиса, найди погоду",
        "Запусти Ютуб и сделай громче","Открой YouTube, потом выключи свет",
        "Открой Кинопоиск Дюна","Открой Кинопоиск и найди фильм","Запусти в Кинопоиске Дюна",
        "Включи на YouTube музыку для сна","Поставь радио маяк на youtube","Включи на ютубе свет",
        "Запусти на YouTube таймер на час","Включи видео Луна в Кинопоиске",
        "Включи видео Луна и купи подписку на YouTube","Купи фильм на YouTube",
        "Включи на YouTube ролик Луна или Марс","Включи на YouTube Луна а затем закрой окно",
        "Включи на YouTube Луна не сейчас","Включи на YouTube «Луна»","Включи на YouTube видео ‘Луна’",
        "Включи на YouTube нажми кнопку","Покажи на ютубе это видео","Покажи на YouTube настройки",
        "Включи видео https://youtu.be/AbC-12_dEf0 на YouTube","Покажи на YouTube example.com",
        "Включи YouTube https://example.invalid","Покажи в SmartTube abCD1234EFG",
        "Покажи на Ютубе ролик а потом установи программу","Покажи на YouTube Луна AbC-1234EFG",
        "Запусти на YouTube обнови систему","Покажи на YouTube позвони маме",
        "Открой на YouTube intent://launch","Алиса 2 включи YouTube","Открой YouTube\nкупи",
        "Найди на YouTube купить билеты","Покажи на ютубе \xff","Включи на YouTube видео 42"}){
        check(!app_command(s,names),s);
    }
    for (auto s:{"открой приложение Кинопоиск","Запусти Смарттуб","включи видео Луна на ютубе"}){
        for (auto prefix:{"Если ","Не ","Скажи ","«","Как ","После фильма ","Пожалуйста не "})
            check(!app_command(std::string(prefix)+s,names),std::string(prefix)+s);
        for (auto suffix:{" и громче"," и выключи свет"," затем купи подписку","; нажми кнопку"," если получится","?"})
            check(!app_command(std::string(s)+suffix,names),std::string(s)+suffix);
    }
}
void pinning(){
    const auto kp=*app_command("Запусти Кинопоиск",names);
    const auto yt=*app_command("Открой YouTube",names);
    const auto st=*app_command("Открой Смарттуб",names);
    const auto film=*app_command("Включи видео Луна на ютубе",names);
    auto apps=Value::make_arr();
    assert(!pin_app(kp,apps)&&!pin_app(st,apps)&&!pin_app(yt,apps));
    apps.push(row("com.google.android.youtube.tv","YouTube"));
    assert(!pin_app(st,apps));
    assert(field(pin_app(yt,apps)->args,"app")=="com.google.android.youtube.tv");
    apps.push(row("org.smarttube.beta","SmartTube Beta"));
    apps.push(row("org.smarttube.stable","SmartTube"));
    for (auto request:{yt,st,film}){
        auto pinned=pin_app(request,apps);
        assert(pinned&&field(pinned->args,"app")=="org.smarttube.stable");
        assert(!pin_app(*pinned,apps));
    }
    assert(field(film.args,"app")=="YouTube");
    apps.push(row("ru.kinopoisk.tv","Кинопоиск ТВ"));
    assert(field(pin_app(kp,apps)->args,"app")=="ru.kinopoisk.tv");
    apps.push(row("ru.kinopoisk","Кинопоиск"));
    assert(!pin_app(kp,apps));
    for(auto pkg:{"android","com.android.settings","com.openstation.launcher","com.perkthefox.station.live",
                  "com.perkthefox.station.home","fake.kinopoisk.app","org.smarttube.stable"}){
        auto unsafe=Value::make_arr();unsafe.push(row(pkg,"Кинопоиск"));assert(!pin_app(kp,unsafe));
    }
    auto weak=Value::make_arr();weak.push(row("ru.kinopoisk.tv","Unknown"));assert(!pin_app(kp,weak));
    auto forged=yt;forged.args["url"]=Value::make_str("https://example.invalid");assert(!pin_app(forged,apps));
    forged=film;forged.args["query"]=Value::make_str("https://example.invalid");assert(!pin_app(forged,apps));
    forged=film;forged.args["action"]=Value::make_str("key");assert(!pin_app(forged,apps));
    forged=yt;forged.args["app"]=Value::make_str("org.smarttube.stable");assert(!pin_app(forged,apps));
    forged=yt;forged.tool="shell_exec";assert(!pin_app(forged,apps));
}
void receipts(){
    auto opened=object(R"({"ok":true,"stage":"app_opened","package":"ru.kinopoisk.tv","focusedWindow":"ru.kinopoisk.tv/.MainActivity","screen":"PRIVATE","playbackVerified":false})");
    auto r=app_receipt("manage_apps",opened);
    assert(yes(r,"ok")&&yes(r,"opened")&&!yes(r,"playbackVerified")&&!yes(r,"partial"));
    assert(r.dump(-1).find("PRIVATE")==std::string::npos&&!r.get("package"));
    auto yt=object(R"({"ok":true,"opened":true,"action":"open","stage":"app_opened","playbackVerified":false})");
    assert(yes(app_receipt("manage_apps",yt),"ok"));
    auto played=object(R"({"ok":true,"action":"play","opened":true,"stage":"playing","playbackVerified":true,"playing":true,"videoId":"PRIVATE","title":"PRIVATE","media":"PRIVATE","appLabel":"PRIVATE","message":"PRIVATE"})");
    r=app_receipt("play_video",played);
    assert(yes(r,"ok")&&yes(r,"playbackVerified")&&!yes(r,"partial")&&r.dump(-1).find("PRIVATE")==std::string::npos);
    for(auto stage:{"search_opened","play_requested"}){
        auto partial=object(R"({"ok":true,"action":"play","opened":true,"pending":true,"playing":true,"playbackVerified":false})");
        partial["stage"]=Value::make_str(stage);
        r=app_receipt("play_video",partial);
        assert(yes(r,"opened")&&!yes(r,"playbackVerified")&&yes(r,"partial")&&field(r,"stage")==stage);
        if(std::string(stage)=="search_opened"){
            partial["action"]=Value::make_str("search");
            r=app_receipt("play_video",partial);
            assert(yes(r,"ok")&&!yes(r,"partial")&&!yes(r,"playbackVerified"));
        }
    }
    for(auto s:{R"({})",R"({"ok":false,"error":"PRIVATE"})",R"({"ok":"true","stage":"app_opened","opened":true})",
        R"({"ok":true,"stage":"window_changed"})",R"({"ok":true,"stage":"playing","playing":true,"opened":true})",
        R"({"ok":true,"stage":"playing","action":"play","opened":true,"playbackVerified":false})",
        R"({"ok":true,"stage":"app_opened","userActionRequired":true,"opened":true})",
        R"({"ok":true,"stage":"app_opened","opened":true,"package":"com.android.settings"})",
        R"({"ok":true,"stage":"app_opened","opened":true,"package":"ru.kinopoisk.tv","focusedWindow":"ru.kinopoisk.tv/.LoginActivity"})",
        R"({"ok":true,"stage":"playing","action":"play","opened":true,"playbackVerified":true,"directPlayback":false})",
        R"({"ok":true,"stage":"playing","action":"play","opened":true,"playbackVerified":true,"pending":"true"})",
        R"({"ok":true,"stage":"playing","action":"play","opened":true,"playbackVerified":true,"pending":true})"}){
        for(auto tool:{"manage_apps","play_video","shell_exec"}){
            auto failed=app_receipt(tool,object(s));
            assert(!yes(failed,"ok")&&failed.dump(-1).find("PRIVATE")==std::string::npos);
        }
    }
}
int main(){opening();video();refusals();pinning();receipts();std::cout<<"live_apps_test OK\n";}
