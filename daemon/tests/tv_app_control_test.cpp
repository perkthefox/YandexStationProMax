#include "system/tv_app_control.hpp"
#include "system/screen_elements.hpp"
#include "system/station_helpers.hpp"
#include "hw/uinput_keys.hpp"
#include <cassert>
#include <algorithm>
#include <iostream>

namespace openstation {
using json::Value;
std::atomic<bool> g_stop{false};
namespace {
const std::string pkg = "ru.kinopoisk.tv";
std::string focus = pkg + "/.Main", media, xml, typed;
std::vector<std::vector<std::string>> calls;
bool lose_focus = false, reject_play = false, change_activity = false;
bool reject_search = false, timeout_launch = false, change_during_media = false;
int sends = 0, screenshots = 0;
std::string after_tap, after_text, uncompressed_xml, shelf, after_right, during_screenshot, before_dispatch;
std::string node(const std::string& text, const std::string& extra = "", const std::string& bounds="[10,40][50,100]") {
    return "<node package=\"" + pkg + "\" enabled=\"true\" text=\"" + text +
           "\" bounds=\"" + bounds + "\" " + extra + "/>";
}
std::string screen(std::string contents) { return "<hierarchy>" + contents + "</hierarchy>"; }
std::string card(const std::string& children, const std::string& extra = "") {
    return "<node package=\"" + pkg + "\" clickable=\"true\" " + extra + ">" + children + "</node>";
}
std::string search_box(std::string text = {}) {
    return node(text,"class=\"androidx.leanback.widget.SearchEditText\" focused=\"true\" resource-id=\"ru.kinopoisk.tv:id/lb_search_text_editor\"");
}
Value app(const char* package) {
    auto item = Value::make_obj();
    item["package"] = Value::make_str(package);
    item["label"] = Value::make_str("Кинопоиск HD");
    return item;
}
}
UinputKeys::~UinputKeys() = default;
bool UinputKeys::send_android_action(const std::string& key) { calls.push_back({"key",key});
    if (key=="right" && !after_right.empty()) shelf=after_right;
    return true; }
bool is_valid_package_name(const std::string& p) { return !p.empty() && p.find('.') != std::string::npos; }
bool is_udp_port_bound(int port) { return port == 8085; }
void dispatch_remote_text(const std::string& s) {
    ++sends;
    typed = s;
    if (!after_text.empty()) xml = after_text;
}
std::string get_tv_media_summary() {
    if (change_during_media) focus = pkg + "/.Login";
    return media;
}
std::string get_tv_foreground_summary() { return focus; }
TvScreenCapture capture_tv_screen_for_assistant(int) { ++screenshots;
    TvScreenCapture cap;
    if (!during_screenshot.empty()) {
        cap.ok=true;
        cap.foreground_app=focus.substr(0,focus.find('/'));
        cap.focused_window=focus;
        cap.jpeg_base64="SAMPLE";
        shelf=during_screenshot;
    }
    return cap; }
ShellResult run_argv_with_timeout(const std::vector<std::string>& argv, int, size_t, int) {
    calls.push_back(argv);
    if (argv.front() == "/system/bin/uiautomator") {
        if (lose_focus) focus = "another.app/.Main";
        if (change_activity) focus = pkg + "/.Login";
        if (argv.size() == 3 && !uncompressed_xml.empty()) return {0,false,uncompressed_xml};
        return {0,false,xml};
    }
    if (argv.front() == "/system/bin/dumpsys") {
        assert(argv[1] == "activity" && argv[2] == focus && argv[3] == "--station-home-json");
        auto visible=shelf;
        if (!before_dispatch.empty()) shelf=before_dispatch;
        return {0,false,visible};
    }
    if (argv.front() == "/system/bin/am") {
        assert(argv[4] == "-p" && argv[5] == pkg);
        if (timeout_launch) return {-1,true,""};
        if (reject_search && argv[3].find("SEARCH") != std::string::npos) return {1,false,"Error"};
        if (reject_play && argv[3] == "android.media.action.MEDIA_PLAY_FROM_SEARCH")
            return {0,false,"Error: Activity not started, unable to resolve Intent"};
    }
    if (argv.front() == "/system/bin/input" && !after_tap.empty()) xml = after_tap;
    return {0,false,""};
}
} // namespace openstation

int main() {
    using namespace openstation;
    using namespace openstation::tvapp;
    assert(rank("КиноПоиск",pkg,"KP") > 0);
    assert(rank("Кино Поиск",pkg,"Кинопоиск HD") > 0);
    assert(rank("ютуб","com.google.android.youtube.tv","YT") > 0);
    assert(rank("Кинопоиске","com.example.video","Кинопоиск ТВ") > 0);
    assert(rank("Ютубе","com.example.video","YouTube TV") > 0);
    assert(!rank("Кинопоиск","fake.kinopoiskfake.tv","Other"));
    assert(rank("Открой приложение «Бай Лампа» на телевизоре","top.rootu.bylumpa","") == 2);
    assert(rank("в приложении Лампа","top.rootu.bylumpa","top.rootu.bylumpa") == 1);
    assert(rank("в Лампе","top.rootu.bylumpa","BYLAMPA") == 1);
    assert(rank("Лампа","other.app","Lampa") > rank("Лампа","top.rootu.bylumpa","BYLAMPA"));
    assert(!rank("Включи лампу на кухне","top.rootu.bylumpa","BYLAMPA"));
    assert(!rank("Лампа и Кинопоиск","top.rootu.bylumpa","BYLAMPA"));
    assert(!rank("не открывай Лампу","top.rootu.bylumpa","BYLAMPA"));
    assert(!rank("яндекс","ru.yandex.kinopoisk","Яндекс Кинопоиск"));
    assert(rank("в ВК Видео","a.b","VK Видео") == 2);
    assert(rank("Смарт Тюб","com.liskovsoft.smarttubetv","") == 2);
    assert(rank("ютуб","com.google.android.youtube.tv","") > rank("ютуб","com.liskovsoft.smarttubetv",""));
    assert(rank("запусти Коди","org.xbmc.kodi","") == 2);
    assert(display_name("com.openstation.launcher") == "OpenStation");
    assert(display_name("com.perkthefox.station.home") == "Главный экран");
    assert(!music_app("Яндекс Кинопоиск") && music_app("Яндекс Музыка"));
    assert(!valid_text(" \n ") && !valid_key("power") && !valid_key("home"));
    assert(!started(0,"java.lang.SecurityException"));
    assert(playing(pkg+" [3]: Дюна, 2021",pkg,"Дюна"));
    assert(playing(pkg+" [3]: Дюна (2021), null, null",pkg,"Дюна"));
    assert(playing(pkg+" [3]: Дюна, null, null",pkg,"Дюна"));
    assert(playing(pkg+" [3]: Дюна, 2021, фильм",pkg,"Дюна (2021)"));
    assert(playing(pkg+" [3]: Дюна (2021), null, null",pkg,"Дюна, 2021, фильм"));
    assert(!playing(pkg+" [3]: Дюна, 2021, трейлер",pkg,"Дюна"));
    assert(!playing(pkg+" [3]: Дюна, 2021, трейлер",pkg,"Дюна (2021)"));
    assert(!playing(pkg+" [3]: Дюна, null, Трейлер",pkg,"Дюна"));
    assert(!playing(pkg+" [3]: Дюна (2021), 2 серия",pkg,"Дюна"));
    assert(!playing(pkg+" [3]: Дюна, 1984, фильм",pkg,"Дюна (2021)"));
    assert(playing(pkg+" [3]: Дюна (2021), null, null",pkg,"Дюна 2021 года"));
    assert(!playing(pkg+" [3]: Дюна (1984)",pkg,"Дюна 2021 года"));
    assert(!playing(pkg+" [3]: Дюна, 2021, бонус",pkg,"Дюна 2021 года"));
    assert(!playing(pkg+" [3]: Дюна, 2021, 2",pkg,"Дюна"));
    assert(playing(pkg+" [3]: Метод, сезон 2, серия 3",pkg,"Метод 2 сезон 3 серия"));
    assert(playing(pkg+" [3]: Метод, S02E03, null",pkg,"Метод сезон 2 серия 3"));
    assert(!playing(pkg+" [3]: Метод, сезон 2, серия 13",pkg,"Метод 2 сезон 3 серия"));
    assert(!playing(pkg+" [3]: Метод, сезон 1, серия 3",pkg,"Метод S02E03"));
    assert(!playing(pkg+" [3]: Метод, сезон 2, серия 3",pkg,"Метод"));
    assert(!playing(pkg+" [3]: Метод, сезон 2, серия 3, трейлер",pkg,"Метод S02E03"));
    assert(!playing(pkg+" [3]: Такси 2, 2000, фильм",pkg,"Такси"));
    assert(playing(pkg+" [3]: Такси 2, 2000, фильм",pkg,"Такси 2 2000 года"));
    assert(!playing(pkg+" [3]: Бегущий по лезвию 2049",pkg,"Бегущий по лезвию"));
    assert(!playing(pkg+" [3]: Дюна, часть 2",pkg,"Дюна"));
    assert(!playing(pkg+" [2]: Дюна",pkg,"Дюна"));
    assert(!playing(pkg+" [3]: Дюна 2",pkg,"Дюна"));
    assert(!playing("other.tv [3]: Дюна",pkg,"Дюна"));
    assert(!read_screen(screen(node("Дюна")), "other.tv").unique("Дюна"));
    assert(!read_screen(screen(node("Дюна")+node("Дюна","","[0,0][100,120]")),pkg).unique("Дюна"));
    assert(read_screen(screen(node("A &amp; B")),pkg).unique("A & B"));
    assert(!read_screen(screen(node("Купить")),pkg).unique("Купить"));
    assert(!read_screen(screen(node("Смотреть","content-desc=\"Оплатить 99 ₽\"")),pkg).unique("Смотреть"));
    assert(!read_screen(screen(node("Войти")),pkg).unique("Войти"));
    assert(read_screen(screen(node("","content-desc=\"Код подтверждения\"")+node("secret")),pkg).secret);
    assert(read_screen(screen(node("","resource-id=\"tv:id/qr_code\"")),pkg).secret);
    assert(!read_screen(screen(node("Выбрать","","[]")),pkg).unique("Выбрать"));
    const auto dune = node("","content-desc=\"Дюна, 2021, фильм\"");
    const auto remake = node("Дюна (1984)","","[5,90][99,190]");
    assert(read_screen(screen(dune),pkg).unique("Дюна"));
    assert(!read_screen(screen(dune + remake),pkg).unique("Дюна"));
    assert(read_screen(screen(dune + remake),pkg).unique("Дюна (1984)"));
    assert(read_screen(screen(dune + remake),pkg).unique("Дюна (2021)"));
    assert(read_screen(screen(dune + remake),pkg).unique("Дюна 2021"));
    assert(read_screen(screen(dune + remake),pkg).unique("Дюна, 1984, фильм"));
    assert(!read_screen(screen(dune + remake),pkg).unique("Дюна (2024)"));
    const auto trailer = node("Дюна","content-desc=\"Дюна, 2021, трейлер\"");
    assert(!read_screen(screen(trailer),pkg).unique("Дюна"));
    assert(!read_screen(screen(trailer),pkg).unique("Дюна (2021)"));
    assert(!read_screen(screen(card(search_box("Дюна"),"enabled=\"false\"")),pkg).has_query("Дюна"));
    assert(read_screen(screen(dune+remake),pkg).unique("Дюна 2021 года"));
    assert(!read_screen(screen(node("Дюна","content-desc=\"Дюна, трейлер\"")),pkg).unique("Дюна"));
    assert(!read_screen(screen(node("Дюна, трейлер","content-desc=\"Дюна\"")),pkg).unique("Дюна"));
    const auto episodes = read_screen(screen(node("Серия 3")+node("13 серия","","[60,90][100,150]")),pkg);
    assert(episodes.unique("3 серию") && episodes.unique("3 серию")->x == 30);
    assert(episodes.unique("эпизод 13") && episodes.unique("эпизод 13")->x == 80);
    assert(!episodes.unique("3") && !episodes.unique("сезон 3") && !episodes.unique("серия 1"));
    assert(!read_screen(screen(node("Метод","content-desc=\"Метод S01E03\"")),pkg).unique("Метод"));
    assert(!read_screen(screen(node("Дюна, часть 2")),pkg).unique("Дюна"));
    assert(!read_screen(screen(node("Дюна 2")),pkg).unique("Дюна"));
    assert(!read_screen(screen(card(node("Смотреть"),"enabled=\"false\"")),pkg).unique("Смотреть"));
    assert(!read_screen(screen(card(node("Смотреть"),"content-desc=\"Купить\"")),pkg).unique("Смотреть"));
    assert(!read_screen(screen(card(node("Смотреть")+node("399 ₽"))),pkg).unique("Смотреть"));
    assert(!read_screen(screen(card(node("Смотреть"),"resource-id=\"tv:id/btn_pay\"")),pkg).unique("Смотреть"));
    assert(read_screen(screen(card(node("499 ₽")) + card(node("Смотреть"))),pkg).unique("Смотреть"));
    assert(read_screen(screen(node("","clickable=\"true\" resource-id=\"tv:id/search_button\"")),pkg).unique("Поиск"));
    assert(!read_screen(screen(node("","clickable=\"true\" resource-id=\"tv:id/search_history\"")),pkg).unique("Поиск"));
    assert(!read_screen(screen(node("Смотреть","visible-to-user=\"false\"")),pkg).unique("Смотреть"));
    assert(!read_screen(screen(search_box()+search_box()),pkg).focused());
    assert(!read_screen("<hierarchy>"+node("Смотреть"),pkg).readable);
    UinputKeys remote;
    auto args = Value::make_obj(), apps = Value::make_arr();
    args["app"] = Value::make_str("Кинопоиск");
    apps.push(app(pkg.c_str()));
    std::atomic<bool> abort{false};
    auto step = [&](const char* action, const char* text) {
        calls.clear();
        args["action"] = Value::make_str(action);
        args["query"] = Value::make_str(text);
        auto result = execute(args,apps,remote,&abort);
        assert(!result.get("stopSession"));
        return result;
    };
    xml = screen(node("Дюна"));
    auto opened = step("open","");
    assert(opened.get("ok")->as_bool() && opened.get("visibleLabels")->arr_val.size() == 1);
    timeout_launch = true;
    assert(!step("play","Дюна").get("ok")->as_bool() && calls.size() == 1);
    timeout_launch = false;
    media = pkg+" [3]: Дюна, 2021";
    auto r = step("play","Дюна (2021)");
    assert(r.get("playbackVerified")->as_bool() && calls.size() == 1);
    change_during_media = true;
    r = step("play","Дюна");
    assert(!r.get("ok")->as_bool() && !r.get("playbackVerified"));
    focus = pkg + "/.Main";
    r = step("inspect","");
    assert(!r.get("ok")->as_bool() && !r.get("visibleLabels") && !r.get("media"));
    focus = pkg + "/.Main";
    change_during_media = false;
    r = step("search","Дюна");
    assert(r.get("screenReadable")->as_bool() && !r.get("playbackVerified")->as_bool());
    reject_play = true;
    r = step("play","Дюна");
    assert(r.get("screenReadable")->as_bool() && !r.get("textVerified")->as_bool());
    media.clear();
    assert(r.get("ok")->as_bool() && !r.get("playbackVerified")->as_bool());
    assert(calls[0][3] == "android.media.action.MEDIA_PLAY_FROM_SEARCH");
    assert(calls[1][3] == "android.intent.action.SEARCH" && calls[1].back() == "Дюна");
    args["title"] = Value::make_str("Дюна");
    r = step("select","дюна");
    assert(r.get("ok")->as_bool() && calls[1] == (std::vector<std::string>{"/system/bin/input","tap","30","70"}));
    xml = screen(card(node("Дюна"),"enabled=\"true\" focused=\"true\""));
    r = step("select","Дюна");
    assert(r.get("ok")->as_bool() && calls[1] == (std::vector<std::string>{"key","center"}));
    media = pkg+" [3]: Дюна, 2021";
    assert(step("inspect","").get("playbackVerified")->as_bool());
    media.clear();
    xml = screen(node("","class=\"android.widget.EditText\" focused=\"true\""));
    assert(!step("type","Дюна").get("ok")->as_bool() && typed.empty());
    xml = screen(search_box());
    r = step("type","Дюна");
    assert(r.get("ok")->as_bool() && typed == "Дюна" && !r.get("textVerified")->as_bool());
    reject_search = true;
    xml = screen(node("Поиск"));
    after_tap = screen(search_box());
    after_text = screen(search_box("Дюна")+dune);
    r = step("play","Дюна");
    assert(r.get("ok")->as_bool() && sends == 2 && r.get("textVerified")->as_bool());
    assert(!r.get("playbackVerified")->as_bool());
    r = step("type","Дюна");
    assert(sends == 2 && r.get("stage")->as_str() == "already_entered");
    after_tap.clear();
    after_text.clear();
    xml = screen(node("Рекомендации"));
    r = step("search","Дюна");
    assert(!r.get("ok")->as_bool() && !r.get("textVerified")->as_bool());
    assert(r.get("visibleLabels")->arr_val.size() == 1 && sends == 2);
    reject_search = false;
    xml = screen(node("Дюна","class=\"android.widget.EditText\" focused=\"true\" resource-id=\"ru.kinopoisk.tv:id/search\""));
    args["key"] = Value::make_str("center");
    assert(!step("key","Другой фильм").get("ok")->as_bool());
    assert(step("key","Дюна").get("ok")->as_bool());
    assert(!step("type","Дюна 2").get("ok")->as_bool());
    xml = screen(node("Дюна","focused=\"true\" content-desc=\"Дюна, 2021, фильм\"")+remake);
    r = step("inspect","");
    assert(r.get("visibleLabels")->arr_val[0].as_str() == "Дюна, 2021, фильм");
    assert(!step("key","").get("ok")->as_bool() && calls.size() == 1);
    assert(!step("key","Дюна").get("ok")->as_bool() && calls.size() == 1);
    r = step("key","Дюна 2021 года");
    assert(r.get("ok")->as_bool() && calls[1] == (std::vector<std::string>{"key","center"}));
    xml = screen(node("Метод, S01E03")+node("Метод, S02E03","","[60,90][100,150]"));
    args["title"] = Value::make_str("Метод 2 сезон 3 серия");
    media = pkg+" [3]: Метод, сезон 2, серия 3";
    r = step("select","Метод сезон 2 серия 3");
    assert(r.get("playbackVerified")->as_bool() && calls[1] == (std::vector<std::string>{"/system/bin/input","tap","80","120"}));
    xml = screen(node("Поиск","focused=\"true\""));
    r = step("select","Поиск");
    assert(r.get("ok")->as_bool() && !r.get("playbackVerified")->as_bool());
    media.clear();
    xml = screen(node("Смотреть","focused=\"true\"")+node("Ещё","focused=\"true\""));
    assert(!step("select","Смотреть").get("ok")->as_bool() && calls.size() == 1);
    xml = screen(node("Трейлер","focused=\"true\""));
    assert(!step("key","Смотреть").get("ok")->as_bool());
    xml = screen(card(node("Смотреть","focused=\"true\"")+node("Оформить подписку")));
    assert(!step("key","Смотреть").get("ok")->as_bool());
    r = step("select","Смотреть");
    assert(!r.get("ok")->as_bool() && r.get("userActionRequired")->as_bool());
    xml = screen(node("Введите код из СМС")+node("1234","class=\"android.widget.EditText\" focused=\"true\""));
    args["image"] = Value::make_bool(true);
    r = step("inspect","");
    assert(!r.get("ok")->as_bool() && r.get("userActionRequired")->as_bool());
    assert(!screenshots && r.dump(-1).find("1234") == std::string::npos);
    xml = screen(node("","class=\"android.widget.EditText\" focused=\"true\" resource-id=\"tv:id/otp_field\""));
    assert(!step("type","Дюна").get("ok")->as_bool() && sends == 2);
    xml = screen(node("secret","focused=\"true\" password=\"true\""));
    r = step("type","123");
    assert(!r.get("ok")->as_bool() && typed == "Дюна" && r.dump(-1).find("secret") == std::string::npos);
    xml = screen(node("Дюна"));
    change_activity = true;
    assert(!step("select","Дюна").get("ok")->as_bool() && calls.size() == 1);
    focus = pkg + "/.Main";
    change_activity = false;
    lose_focus = true;
    assert(!step("select","Дюна").get("ok")->as_bool() && calls.size() == 1);
    args["key"] = Value::make_str("right");
    assert(!step("key","").get("ok")->as_bool() && calls.empty());
    abort = true;
    assert(!step("play","Дюна").get("ok")->as_bool() && calls.empty());
    abort = false;
    apps.push(app("ru.kinopoisk.other"));
    r = step("play","Дюна");
    assert(!r.get("ok")->as_bool() && r.get("candidates")->arr_val.size() == 2 && calls.empty());
    apps = Value::make_arr(); // The foreground app can be absent from the launcher cache.
    args.obj_val.erase("app");
    args.obj_val.erase("image");
    focus = pkg + "/.Main";
    lose_focus = false;
    xml = screen(node("Дюна","focused=\"true\"")+node("Оплатить подписку"));
    r = step("inspect","");
    assert(r.get("ok")->as_bool() && r.get("focusedWindow")->as_str() == focus);
    assert(r.get("visibleLabels")->arr_val.size() == 1 && r.get("selectableLabels")->arr_val.size() == 1);
    assert(r.get("focused")->as_str() == "Дюна" && r.get("availableActions")->arr_val.size() == 4);
    assert(r["elements"].arr_val.size()==1 && r["elements"].arr_val.front()["focused"].as_bool());
    assert(r.dump(-1).find("Оплатить") == std::string::npos);
    assert(!step("open","").get("ok")->as_bool() && calls.empty());
    args["app"] = Value::make_str("текущее");
    assert(step("select","Дюна").get("ok")->as_bool() && calls[1].back()=="center");
    xml = screen(search_box());
    assert(step("type","Летнее кино").get("ok")->as_bool() && typed == "Летнее кино");
    xml = "ERROR: null root node returned by UiTestAutomationBridge.";
    uncompressed_xml = screen(node("Афиша"));
    assert(step("inspect","").get("screenReadable")->as_bool() && calls.size() == 2);
    uncompressed_xml.clear();
    args["image"] = Value::make_bool(true);
    r = step("inspect","");
    assert(r.get("navigationOnly")->as_bool() && !screenshots);
    assert(!step("select","Афиша").get("ok")->as_bool() && calls.size() == 2);
    args["key"] = Value::make_str("center");
    assert(!step("key","Афиша").get("ok")->as_bool() && calls.size() == 2);
    args["key"] = Value::make_str("right");
    assert(step("key","").get("ok")->as_bool() && calls[2].back() == "right");
    change_activity = true;
    assert(!step("key","").get("ok")->as_bool() && calls.size() == 1);
    change_activity = false;
    assert(step("inspect","").get("userActionRequired")->as_bool() && calls.empty());
    assert(!screenshots);
    focus = "com.perkthefox.station.home/com.openstation.launcher.StationHomeActivity";
    shelf = "ACTIVITY...\nSTATION_HOME_JSON:{\"private\":true}\n";
    assert(step("inspect","").get("userActionRequired")->as_bool() && calls.size()==1 && !screenshots);
    args.obj_val.erase("image");
    shelf = R"(STATION_HOME_JSON:{"private":true,"widgetId":931})";
    auto widget = step("inspect","");
    assert(widget.get("userActionRequired")->as_bool() && widget.get("widgetId")->as_i64() == 931 && !screenshots);
    shelf = R"(STATION_HOME_JSON:{"private":false,"items":[{"label":"Музыка","focused":true,"enabled":true,"x":450,"y":780}]})";
    r = step("inspect","");
    assert(r.get("ok")->as_bool() && r.get("appLabel")->as_str() == "Главный экран");
    assert(r.get("focused")->as_str() == "Музыка" && calls.size()==1);
    args["app"] = Value::make_str("Главный экран");
    assert(step("inspect","").get("ok")->as_bool());
    assert(step("select","Музыка").get("ok")->as_bool() && calls[2].back() == "center");
    shelf += "\nSTATION_HOME_JSON:{\"private\":true}";
    assert(!step("select","Музыка").get("ok")->as_bool() && calls.size()==1);
    args.obj_val.erase("app");
    const std::string first=R"(STATION_HOME_JSON:{"private":false,"screen":"home","revision":4,"imageAllowed":false,"items":[{"role":"app","label":"Плеер","focused":true,"enabled":true,"bounds":[10,10,110,110],"x":60,"y":60},{"role":"app","label":"Плеер","focused":false,"enabled":true,"bounds":[120,10,220,110],"x":170,"y":60}]})";
    const std::string second=R"(STATION_HOME_JSON:{"private":false,"screen":"home","revision":5,"imageAllowed":false,"items":[{"role":"app","label":"Плеер","focused":false,"enabled":true,"bounds":[10,10,110,110],"x":60,"y":60},{"role":"app","label":"Плеер","focused":true,"enabled":true,"bounds":[120,10,220,110],"x":170,"y":60}]})";
    shelf=first;
    args["image"]=Value::make_bool(true);
    r=step("inspect","");
    assert(r["elements"].arr_val.size()==2 && r["selectableLabels"].arr_val.empty() && screenshots==0);
    auto el=r["elements"].arr_val.back();
    assert(el["role"].as_str()=="app" && el["bounds"].arr_val.size()==4 && el["x"].as_int()==170);
    args["element"]=el["ref"];
    shelf=second;
    r=step("select","");
    assert(r["staleElement"].as_bool() && !r["ok"].as_bool() && calls.size()==1);
    args["element"]=Value::make_str("170,60");
    assert(!step("select","")["ok"].as_bool() && calls.empty());
    args.obj_val.erase("element");
    shelf=first;
    assert(!step("select","Плеер")["ok"].as_bool() && calls.size()==1);
    auto right_ref=[&] {
        args.obj_val.erase("element");
        auto layout=step("inspect","");
        args["element"]=layout["elements"].arr_val.back()["ref"];
    };
    right_ref();
    r=step("select","");
    assert(r["ok"].as_bool() && r["actionSent"].as_bool() && !r["observedChange"].as_bool());
    assert(calls[2]==(std::vector<std::string>{"/system/bin/input","tap","170","60"}));
    assert(step("select","")["staleElement"].as_bool() && calls.size()==1);
    right_ref();
    before_dispatch=second;
    assert(step("select","")["staleElement"].as_bool() && calls.size()==2);
    before_dispatch.clear();
    shelf=first;
    right_ref();
    after_right=second;
    r=step("focus","");
    assert(r["focusVerified"].as_bool() && r["observedChange"].as_bool());
    assert(calls.size()==4 && calls[1]==(std::vector<std::string>{"key","right"}));
    right_ref();
    assert(step("focus","")["focusVerified"].as_bool() && calls.size()==2);
    right_ref();
    calls.clear();
    assert(!execute(args,apps,remote,&abort,[]{return false;})["ok"].as_bool() && calls.empty());
    args.obj_val.erase("element");
    shelf=first;
    shelf.replace(shelf.find("Allowed\":false")+9,5,"true");
    during_screenshot=shelf;
    r=step("inspect","");
    assert(r["__liveImageB64"].as_str()=="SAMPLE");
    during_screenshot=second;
    r=step("inspect","");
    assert(!r["ok"].as_bool() && !r.get("__liveImageB64") && !r.get("elements"));
    const auto now=std::chrono::steady_clock::now();
    Elements refs;
    auto visible=read_screen(screen(node("Плеер","clickable=\"true\"")),pkg);
    auto map=Value::make_obj();
    refs.publish(map,visible,"tv.app/.Main",now);
    auto ref=map["elements"].arr_val.front()["ref"].as_str();
    assert(refs.resolve(ref,visible,"tv.app/.Main",now));
    assert(!refs.resolve(ref,visible,"tv.app/.Other",now));
    assert(!refs.resolve(ref,visible,"tv.app/.Main",now+std::chrono::seconds(46)));
    std::cout << "TV app control OK\n";
}
