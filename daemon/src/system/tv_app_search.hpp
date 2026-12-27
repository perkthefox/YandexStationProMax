#pragma once
#include "assistant/assistant_catalog.hpp"
#include "system/apps_catalog_policy.hpp"
#include "system/tv_app_policy.hpp"
#include <map>
#include <sstream>

namespace openstation::tvapp {
using json::Value;
inline constexpr char find_name[] = "find_tv_apps";
inline Value find_declaration() {
    auto p = Value::make_obj();
    p["query"] = make_prop("STRING","App name, category, purpose or common spoken alias, in the user's language.");
    p["market"] = make_prop("BOOLEAN","Include the on-device app store catalogue, e.g. for discovery. Does not install anything.");
    return make_func_decl(find_name, "Find TV apps by purpose or name. Matches are ranked, with installed apps first for similar names. Use manage_apps with a confirmed package to open one.",
                          std::move(p), {"query"}, false);
}

inline std::string section_for(const std::string& raw) {
    auto q = app_query(normalize(raw));
    if (q=="маркет" || q=="маркет приложений" || q=="магазин" || q=="магазин приложений" ||
        is_virtual_market_pkg(q) || q=="market") return "market";
    if (q=="дом" || q=="умный дом" || q=="мой дом" || q=="дом яндекса" ||
        q=="яндекс дом" || q=="яндекс умный дом" || q=="smart home") return "home";
    if (music_app(q)) return "music";
    if (q=="радио" || q=="интернет-радио" || q=="radio") return "radio";
    if (q=="пульт" || q=="пульт тв" || q=="настройка пульта") return "remote";
    if (q=="виджеты" || q=="редактор виджетов" || q=="виджеты главного экрана" ||
        q=="настройки виджетов" || q=="widgets") return "widgets";
    if (q=="настройки" || q=="настройки станции" || q=="settings") return "settings";
    return {};
}

// Suggestions are never authorization to launch or install anything. Inexact
// results only help the assistant disambiguate spoken names and user intent.
class AppSearch {
    struct Choice { int score; Value item; };
    std::map<std::string,Choice> results_;
    const std::string query_;
    std::vector<std::string> terms_;

    static std::string get(const Value& row, const char* key) {
        const auto* v = row.get(key);
        return v && v->is_str() ? v->as_str() : "";
    }
    static bool one_typo(const std::string& a, const std::string& b) {
        // Only Latin identifiers: byte distance would mis-rank Cyrillic text.
        if (std::min(a.size(), b.size()) < 5 || std::max(a.size(), b.size()) > 60 ||
            a.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789") != std::string::npos ||
            b.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789") != std::string::npos) return false;
        size_t i = 0, j = 0;
        int edits = 0;
        while (i < a.size() && j < b.size()) {
            if (a[i] == b[j]) { ++i; ++j; continue; }
            if (++edits > 1) return false;
            if (a.size() >= b.size()) ++i;
            if (b.size() >= a.size()) ++j;
        }
        return edits + (a.size()-i) + (b.size()-j) <= 1;
    }
public:
    explicit AppSearch(const std::string& query) : query_(app_query(normalize(query))) {
        std::istringstream input(query_);
        for (std::string word; input >> word && terms_.size()<10;) {
            while (!word.empty() && std::strchr(".,!?:;", word.back())) word.pop_back();
            if (word.size()<3 || word=="для" || word=="или" || word=="чтобы" || word=="мне" ||
                word=="найди" || word=="смотреть" || word=="через" || word=="приложение" || word=="приложения") continue;
            if (word.find("фильм")==0 || word.find("кино")==0 || word.find("сериал")==0) word="кино";
            if (word.find("ютуб")==0 || word.find("ютюб")==0 || word=="youtube") word="youtube";
            if (word.find("плеер")==0 || word.find("проигрывател")==0) word="плеер";
            if (word.find("музык")==0) word="музык";
            if (word=="впн") word="vpn";
            if (word.find("ролик")==0 || word.find("видос")==0) word="ролики";
            if (word.find("файл")==0 || word.find("флешк")==0 || word.find("флэшк")==0) word="файлы";
            if (word.find("песн")==0 || word.find("плейлист")==0 || word.find("трек")==0) word="музык";
            if (word.find("мультфильм")==0) word="кино";
            if (word=="скачать" || word=="магазин" || word=="установить") word="маркет";
            if (word=="тюб" || word=="туб") word="smarttube";
            if (std::find(terms_.begin(), terms_.end(), word) == terms_.end()) terms_.push_back(word);
        }
    }

    void add(const Value& row, bool market) {
        const auto pkg = get(row, market ? "id" : "package");
        if (pkg.empty() || pkg.size()>180 || pkg=="com.openstation.ime" ||
            pkg=="com.perkthefox.station.overlay") return;
        const auto label = display_name(pkg,get(row,market ? "name" : "label"));
        if (!valid_text(label)) return;
        const auto group = get(row,"group");
        const auto display = normalize(label);
        auto context = normalize(group + " " + get(row,"description").substr(0,1200));
        if (display.find("smarttube")!=std::string::npos || display.find("youtube")!=std::string::npos)
            context += " youtube видео ролики ютуб";
        if (pkg=="top.rootu.bylumpa" || display.find("кинопоиск")!=std::string::npos)
            context += " кино фильмы сериалы кинотеатр";
        if (display=="vlc" || display=="kodi" || display.find("player")!=std::string::npos)
            context += " плеер видео файлы";
        if (pkg == kVirtualMusicPkg || music_app(display)) context += " музыка плейлисты треки песни";
        if (pkg == kVirtualMarketPkg) context += " маркет магазин установка приложений";
        const bool installed = !market || !get(row,"installed").empty() ||
            get(row,"state")=="current" || get(row,"state")=="update";
        int score = rank(query_,pkg,label) * 100;
        auto id = alias(query_);
        if (!score && id.size()>=4 && alias(display).find(id)!=std::string::npos) score=75;
        if (!score && one_typo(id,alias(display))) score=55;
        for (const auto& t:terms_) {
            if (display.find(t)!=std::string::npos) score += 21;
            else if (context.find(t)!=std::string::npos) score += 7;
        }
        if (!score) return;
        if (installed) score+=25;
        auto it=results_.find(pkg);
        if (it!=results_.end() && it->second.score>=score) return;
        auto item = Value::make_obj();
        item["package"]=Value::make_str(pkg);
        item["label"]=Value::make_str(label);
        item["installed"]=Value::make_bool(installed);
        if (!group.empty() && group.size()<=100) item["category"]=Value::make_str(group);
        results_[pkg]={score,std::move(item)};
    }
    Value finish() const {
        std::vector<const Choice*> picks;
        for (const auto& pair:results_) picks.push_back(&pair.second);
        std::stable_sort(picks.begin(),picks.end(),[](auto* a,auto* b){return a->score>b->score;});
        auto out=Value::make_arr();
        for (size_t i=0; i<std::min<size_t>(8,picks.size()); ++i) out.push(picks[i]->item);
        return out;
    }
};
} // namespace openstation::tvapp
