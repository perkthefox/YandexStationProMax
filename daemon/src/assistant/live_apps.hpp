#pragma once

#include "assistant/video_request.hpp"
#include "system/apps_catalog_policy.hpp"
#include "system/tv_video.hpp"
#include <optional>
#include <sstream>

namespace openstation::live_v3 {

struct AppCommand {
    std::string tool;
    json::Value args;
};

namespace app_detail {
using json::Value;
using detail::intent_in;
using View = std::string_view;

inline std::string field(const Value& v, const char* key) {
    const auto* p = v.get(key);
    return p && p->is_str() ? p->str_val : "";
}
inline bool yes(const Value& v, const char* key) {
    const auto* p = v.get(key);
    return p && p->is_bool() && p->bool_val;
}

// Reviewed media apps from market_catalog.json, external_media_session.hpp
// and tv_app_policy.hpp. A label, substring or declared package alone does
// not authorize opening an installed app. No generic system or store target.
struct Player { View name, package; };
inline constexpr Player players[] = {
    {"Кинопоиск","ru.kinopoisk.tv"}, {"Кинопоиск","ru.kinopoisk"},
    {"Okko","tv.okko.androidtv"}, {"Иви","ru.ivi.client"}, {"Wink","ru.rt.video.app.tv"},
    {"PREMIER","one.premier.rustoretv"}, {"START","ru.start.androidtv"},
    {"VK Видео","com.vk.tv"}, {"RUTUBE","ru.rutube.app.tv"},
    {"BYLAMPA","top.rootu.bylumpa"}, {"LAMPA","top.rootu.lampa"},
    {"VLC","org.videolan.vlc"}, {"Kodi","org.xbmc.kodi"}, {"Plex","com.plexapp.android"},
    {"Netflix","com.netflix.ninja"}, {"Twitch","tv.twitch.android.app"}
};

inline std::string player_name(const std::string& phrase, bool explicit_app) {
    const auto id = tvapp::alias(phrase);
    if (auto video = video_detail::service(phrase); !video.empty()) return std::string(video);
    if (id=="youtube" || id=="youtubetv" || id=="ютубтв") return "YouTube";
    if (id=="smarttube" || id=="smarttubetv" || id=="смарттьюб") return "SmartTube";
    if (id=="lampa" && !explicit_app) return {}; // "включи лампу" belongs to the home
    for (const auto& app : players)
        if (id==tvapp::alias(tvapp::normalize(std::string(app.name)))) return std::string(app.name);
    return {};
}

// The standard request parser accepts URLs and quoted titles. This channel
// accepts only literal words, digits and internal hyphens. Check original
// text before the tokenizer can drop quotes or non-verbal context.
inline bool plain_text(const std::string& s) {
    if (s.empty() || s.size()>384 || !utf8_is_valid(s)) return false;
    for (size_t i=0; i<s.size(); ++i) {
        const unsigned char c=s[i];
        if ((c>='a'&&c<='z') || (c>='A'&&c<='Z') || (c>='0'&&c<='9') || c==' ' || c==',') continue;
        if (c=='-' && i && i+1<s.size() && s[i-1]!=' ' && s[i+1]!=' ' && s[i+1]!='-') continue;
        if (c!=0xd0 && c!=0xd1) return false;
        const unsigned char t=s[++i];
        if (c==0xd0 ? (t<0x90 && t!=0x81) : (t>0x8f && t!=0x91)) return false;
    }
    return true;
}

inline bool safe_title(const std::string& title) {
    if (!plain_text(title) || title.size()>240 || title.find(',')!=title.npos ||
        tvapp::restricted(title) || youtube::looks_like_url(title)) return false;
    std::istringstream original(title);
    for (std::string token; original>>token;)
        if (youtube::valid_video_id(token)) return false;
    auto lower=tvapp::normalize(title);
    std::replace(lower.begin(),lower.end(),'-',' ');
    std::istringstream input(lower);
    bool letters=false;
    for (std::string w;input>>w;) {
        if (video_detail::reserved(w) || compound_detail::verb(w) || compound_detail::separator(w) ||
            intent_in(w, {"или","либо","ли","иначе","пока","после","без","только","надо",
                          "сейчас","это","этот","его","ее","её","то","же","который","сколько",
                          "and","or","if","when","not","unless","www","http","https","url","apk",
                          "intent","package","com","подтверди","настрой","купить","пуск","магазин",
                          "вход","выйди","ютуб","кинотеатр","клип","радио","music","playlist","song",
                          "открыть","включить","выключить","install","download","settings","logout","login"}))
            return false;
        for (auto prefix : {"песн","плейлист","альбом","трек","музык","будильник","таймер","громк","свет",
                            "ламп","покуп","платеж","скача","установ","обнови","нажм","удал","парол","подпиш",
                            "настро","погод","позвон","разреш","запуст","перезагруз","сброс","аккаунт"})
            if (w.rfind(prefix,0)==0) return false;
        if (w.find_first_not_of("0123456789")!=w.npos) letters=true;
    }
    return letters;
}

inline bool consume(std::string& line, View prefix) {
    if (line.compare(0,prefix.size(),prefix)!=0) return false;
    line.erase(0,prefix.size());
    return true;
}
} // namespace app_detail

// Only a complete user_final. No package, URL, tool arguments, UI step or
// text from the model is ever accepted as an alternative source.
inline std::optional<AppCommand> app_command(const std::string& final, const std::string& names) {
    using namespace app_detail;
    if (final.empty() || final.size()>384 || !utf8_is_valid(final)) return {};
    std::string text=final;
    text.erase(text.find_last_not_of(' ')+1);
    if (!text.empty() && (text.back()=='.' || text.back()=='!')) text.pop_back();
    if (!plain_text(text) || compound_command(text)) return {};

    const auto wake=recovery_wake_prefix(text,names);
    if (!wake.empty()) {
        size_t end=text.find_first_of(" ,");
        while (end!=text.npos && SentencePieceTokenizer().normalize_spoken_phrase(text.substr(0,end))!=wake)
            end=text.find_first_of(" ,",end+1);
        if (end==text.npos || text.find_first_of("0123456789")<end) return {};
        text.erase(0,text.find_first_not_of(" ,",end));
    }
    auto line=tvapp::normalize(text);
    if (line.empty() || line.back()==',' || tvapp::restricted(line)) return {};
    if (auto video=parse_video_request(text,""); video) {
        if (!video.explicit_app() || !safe_title(video.query)) return {};
        return AppCommand{"play_video",video_request_args(video)};
    }
    auto polite=[&]{ if (!consume(line,"пожалуйста, ")) consume(line,"пожалуйста "); };
    polite();
    if (!consume(line,"открой ") && !consume(line,"запусти ") && !consume(line,"включи ")) return {};
    polite();
    const bool explicit_app=consume(line,"приложение ");
    for (View suffix : {", пожалуйста"," пожалуйста"," на телевизоре"," на тв"}) {
        if (line.size()>suffix.size() && line.compare(line.size()-suffix.size(),suffix.size(),suffix)==0)
            line.resize(line.size()-suffix.size());
    }
    const auto target=player_name(line,explicit_app);
    if (target.empty()) return {};
    auto args=Value::make_obj();
    args["action"]=Value::make_str("open");
    args["app"]=Value::make_str(target);
    return AppCommand{"manage_apps",std::move(args)};
}

// Pass the exact current installed-app array, never search suggestions or
// a remote catalogue. The returned arguments are PRIVATE to the local dispatcher.
inline std::optional<AppCommand> pin_app(const AppCommand& request,const json::Value& apps) {
    using namespace app_detail;
    const auto& args=request.args;
    if (!apps.is_arr() || !args.is_obj()) return {};
    const auto app=field(args,"app"), action=field(args,"action");
    const bool video=app=="YouTube" || app=="SmartTube";
    if (request.tool=="manage_apps") {
        if (action!="open" || args.obj_val.size()!=2) return {};
    } else if (request.tool=="play_video") {
        if (!video || !intent_in(action,{"play","search"}) || args.obj_val.size()!=3 ||
            !safe_title(field(args,"query"))) return {};
    } else return {};
    std::string selected;
    if (video) {
        selected=tv_video::select(apps,app); // prefer installed SmartTube; no web/URL fallback
    } else {
        for (const auto& row:apps.arr_val) {
            const auto pkg=field(row,"package"), label=field(row,"label");
            if (tvapp::rank(app,pkg,label)<2) continue;
            const bool known=std::any_of(std::begin(players),std::end(players),[&](const Player& p){
                return app==p.name && pkg==p.package;
            });
            if (!known || (!selected.empty() && selected!=pkg)) return {};
            selected=pkg;
        }
    }
    if (selected.empty() || is_protected_app_package(selected)) return {};
    auto result=request;
    result.args["app"]=Value::make_str(selected);
    return result;
}

// Never forward a provider reply, video ID, app label, URL, screen, account
// data or diagnostic message. Confirmation stages belong to the local handler.
inline json::Value app_receipt(const std::string& tool,const json::Value& raw) {
    using namespace app_detail;
    auto out=Value::make_obj();
    out["ok"]=Value::make_bool(false);
    out["stage"]=Value::make_str("unconfirmed");
    out["message"]=Value::make_str("Действие на ТВ не подтверждено. Не повторяй его.");
    if (!raw.is_obj() || !yes(raw,"ok") || raw.get("error") || yes(raw,"userActionRequired")) return out;
    for (auto k : {"opened","userActionRequired","playbackVerified","pending","playing","directPlayback"})
        if (raw.get(k) && !raw.get(k)->is_bool()) return out;
    const auto stage=field(raw,"stage"), action=field(raw,"action"), pkg=field(raw,"package");
    if (raw.get("action") && action.empty()) return out;
    if (raw.get("package") && !tv_video::known(pkg) &&
        (tool!="manage_apps" || std::none_of(std::begin(players),std::end(players),
            [&](const Player& p){return pkg==p.package;}))) return out;
    bool partial=false, playing=false;
    std::string answer;
    if (tool=="manage_apps" && stage=="app_opened" && (action.empty() || action=="open")) {
        const auto window=field(raw,"focusedWindow");
        const bool foreground=!pkg.empty() && window.rfind(pkg+"/",0)==0 && !tvapp::sensitive_window(window);
        if (raw.get("focusedWindow") && !foreground) return out;
        if (!yes(raw,"opened") && !foreground) return out;
        if (raw.get("opened") && !yes(raw,"opened")) return out;
        answer="Приложение открыто.";
    } else if (tool=="play_video" && yes(raw,"opened") && (action=="play" || action=="search")) {
        if (stage=="playing" && action=="play" && yes(raw,"playbackVerified") && !yes(raw,"pending") &&
            (!raw.get("playing") || yes(raw,"playing")) &&
            (!raw.get("directPlayback") || yes(raw,"directPlayback"))) {
            playing=true;
            answer="Воспроизведение ролика подтверждено.";
        } else if (stage=="search_opened" && !yes(raw,"playbackVerified")) {
            partial=action=="play";
            answer="Открыт поиск. Воспроизведение не подтверждено.";
        } else if (stage=="play_requested" && action=="play" && !yes(raw,"playbackVerified")) {
            partial=true;
            answer="Плеер открыт. Воспроизведение не подтверждено.";
        } else return out;
    } else return out;
    out["ok"]=Value::make_bool(true);
    out["opened"]=Value::make_bool(true);
    out["stage"]=Value::make_str(stage);
    out["playbackVerified"]=Value::make_bool(playing);
    out["partial"]=Value::make_bool(partial);
    out["message"]=Value::make_str(answer);
    return out;
}

} // namespace openstation::live_v3
