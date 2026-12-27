#pragma once

#include "assistant/assistant_intents.hpp"
#include "assistant/compound_command.hpp"
#include "assistant/wake_recovery_policy.hpp"
#include "net/youtube_match.hpp"
#include "system/tv_app_policy.hpp"
#include "utils/json_min.hpp"
#include "utils/text.hpp"
#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace openstation {

struct VideoRequest {
    std::string query;
    std::string app;  // Empty for "включи видео …" without a named service.
    std::string action;

    explicit operator bool() const { return !query.empty() && (play() || action == "search"); }
    bool explicit_app() const { return !app.empty(); }
    bool play() const { return action == "play"; }
};

namespace video_detail {
using View = std::string_view;
using detail::intent_in;

inline View service(View word) {
    if (intent_in(word, {"ютуб", "ютубе", "ютуби", "ютюб", "ютюбе", "ютюби", "youtube"}))
        return "YouTube";
    if (intent_in(word, {"смарттуб", "смарттубе", "смарттюб", "смарттюбе", "смарттьюб",
                         "смарттьюбе", "смарт-тьюб", "смарт-тьюбе", "смарт-туб", "смарт-тубе",
                         "смарт-тюб", "смарт-тюбе", "smarttube", "smart-tube", "smarttubenext"}))
        return "SmartTube";
    return {};
}

// Match only complete service clauses, never a substring of a channel name.
inline View service_clause(View prep, View first, View second, size_t& length) {
    if (!intent_in(prep, {"на", "в", "во", "через"})) return {};
    length = 2;
    if (const auto app = service(first); !app.empty()) return app;
    length = 3;
    if (first == "you" && second == "tube") return "YouTube";
    if (intent_in(first, {"смарт", "smart"}) &&
        intent_in(second, {"туб", "тубе", "тюб", "тюбе", "тьюб", "тьюбе", "tube"}))
        return "SmartTube";
    return {};
}

// A named app owns the request even when the user explicitly says "видео".
// Use the TV launcher's aliases, but only in a provider clause, so e.g.
// "видео Старт ракеты" is a title and "видео … в Старте" is not.
inline bool other_provider(View prep, View word) {
    if (!intent_in(prep, {"на", "в", "во", "из", "через"}) || word.empty()) return false;
    return intent_in(tvapp::alias(std::string(word)), {
        "kinopoisk", "rutube", "vkvideo", "ivi", "okko", "wink", "premier", "start", "netflix",
        "bylampa", "lampa", "plex", "jellyfin", "vlc", "kodi", "вконтакте", "телеграме", "telegram",
        "телеграм", "приложении", "приложения", "музыке", "spotify", "спотифай", "яндекс", "yandex", "яндексе", "дзене"
    });
}

// Keep the fast path narrow. A follow-up about a control, app navigation,
// other provider, conditional or additional action belongs to the normal router.
inline bool reserved(View word) {
    return intent_in(word, {
        "не", "нет", "отмени", "отмена", "если", "когда", "потом", "затем", "позже", "завтра",
        "через", "погромче", "потише", "прибавь", "убавь", "повысь", "снизь", "перейди",
        "включи", "выключи", "поставь", "сделай", "запусти", "покажи", "найди", "поищи",
        "открой", "закрой", "вруби", "воспроизведи", "скажи", "расскажи", "напомни",
        "паузу", "пауза", "паузы", "стоп", "останови", "продолжи", "перемотай", "промотай",
        "назад", "вперед", "дальше", "сначала", "паузе", "прокрути", "переключи", "пропусти",
        "громче", "тише", "громкость", "субтитры",
        "следующий", "следующее", "предыдущий", "предыдущее", "настройки", "подписки",
        "историю", "рекомендации", "главную", "библиотеку", "подписаться", "отписаться",
        "повтори", "остановить", "продолжай", "продолжить", "приложение", "таймер", "будильник", "плейлист",
        "вк", "vk", "кинопоиска", "кинопоиску"
    });
}

} // namespace video_detail

// Parse a *final* transcript. Match grammar on lowercase views but slice the
// original bytes for the title: KWS normalization loses numbers and URL case.
inline VideoRequest parse_video_request(std::string_view text, const std::string& keywords = "алиса") {
    using namespace video_detail;
    if (text.empty() || text.size() > 1024) return {};
    for (unsigned char c : text) if ((c < 32 && c != '\t') || c == 127 || c == ';') return {};
    const std::string lower = ascii_and_ru_lower(std::string(text));
    if (!utf8_is_valid(lower)) return {};
    const View line = lower;
    struct Token { View word; size_t start, end; };
    std::vector<Token> tokens;
    for (size_t pos = 0; pos < text.size();) {
        pos = line.find_first_not_of(" ,\t", pos);
        if (pos == View::npos) break;
        size_t end = line.find_first_of(" ,\t", pos);
        if (end == View::npos) end = text.size();
        size_t r = end;
        while (r > pos && intent_in(line.substr(r-1, 1), {".", "!", ":"})) --r;
        if (r != pos) tokens.push_back({line.substr(pos, r-pos), pos, r});
        pos = end;
    }
    if (tokens.size() < 2) return {};
    size_t i = 0, end = tokens.size();
    auto word = [&](size_t n) -> View { return n < end ? tokens[n].word : View{}; };
    auto play_verb = [](View v) {
        return intent_in(v, {"включи", "поставь", "запусти", "покажи", "вруби", "воспроизведи"});
    };
    auto search_verb = [](View v) { return intent_in(v, {"найди", "поищи"}); };
    if (!play_verb(word(i)) && !search_verb(word(i)) && word(i) != "пожалуйста") {
        if (keywords.empty() || std::none_of(tokens.begin()+1, tokens.end(), [&](const Token& token) {
            return play_verb(token.word) || search_verb(token.word);
        })) return {};
        const auto wake = recovery_wake_prefix(lower, keywords);
        if (wake.empty()) return {};
        i = 1 + std::count(wake.begin(), wake.end(), ' ');
        // A digit dropped by the KWS tokenizer must not shift the command boundary.
        if (i >= end || SentencePieceTokenizer().normalize_spoken_phrase(
                lower.substr(0, tokens[i-1].end)) != wake) return {};
    }
    if (word(i) == "пожалуйста") ++i;
    const bool play = play_verb(word(i));
    if (!play && !search_verb(word(i))) return {};
    ++i;
    if (word(i) == "пожалуйста") ++i;
    if (word(end-1) == "пожалуйста") --end;
    if (i >= end || text[tokens[end-1].end - 1] == '?') return {};

    View app;
    bool video = false;
    for (size_t n = i; n < end; ++n) {
        size_t length = 0;
        const auto match = service_clause(word(n), word(n+1), word(n+2), length);
        if (!match.empty()) {
            if (!app.empty() || intent_in(word(n+length), {"music", "мьюзик", "мюзик"})) return {};
            app = match;
            if (n == i) i += length;
            else if (n + length == end) end = n;
            else return {}; // Removing a service from inside a title is ambiguous.
            n += length - 1;
        } else if (n == i && (word(n) == "пожалуйста" || word(n) == "мне")) {
            ++i;
        } else if (n == i && !video && intent_in(word(n), {"видео", "ролик", "видос", "клип"})) {
            ++i;
            video = true;
        } else if (reserved(word(n)) || !service(word(n)).empty() || other_provider(word(n), word(n+1))) {
            return {};
        }
    }
    if (i >= end) return {};
    View query = text.substr(tokens[i].start, tokens[end-1].end - tokens[i].start);
    // Trim only a matching pair around the whole title, keeping punctuation inside it.
    for (const auto& pair : {std::pair<View, View>{"«", "»"}, {"\"", "\""}, {"“", "”"}, {"„", "“"}}) {
        if (query.size() >= pair.first.size() + pair.second.size() &&
            query.substr(0, pair.first.size()) == pair.first &&
            query.substr(query.size() - pair.second.size()) == pair.second) {
            query.remove_prefix(pair.first.size());
            query.remove_suffix(pair.second.size());
            break;
        }
    }
    if (query.empty() || query.size() > 240 || query.find_first_not_of(" \t,.-!?…:") == View::npos)
        return {};
    if (youtube::looks_like_url(query)) {
        if (query.find_first_of(" \t") != View::npos || youtube::direct_video_id(query).empty()) return {};
        if (app.empty()) app = "YouTube";
    } else {
        if ((!video && app.empty()) || query.find('?') != View::npos || compound_command(lower)) return {};
        if (intent_in(word(i), {"на", "в", "во", "из", "с", "со", "к", "до", "снова",
                "это", "этот", "его", "первое", "первый",
                "второе", "второй", "последнее", "последний", "текущее", "текущий",
                "экран", "звук", "скорость", "качество", "автовоспроизведение", "поиск",
                "видео", "ролик", "видос", "клип"})) return {};
        if (end == i+1 && intent_in(word(i), {"про", "о", "об"})) return {};
    }
    return {std::string(query), std::string(app), play ? "play" : "search"};
}

inline json::Value video_request_args(const VideoRequest& request) {
    auto args = json::Value::make_obj();
    if (!request) return args;
    args["query"] = json::Value::make_str(request.query);
    args["action"] = json::Value::make_str(request.action);
    if (request.explicit_app()) args["app"] = json::Value::make_str(request.app);
    return args;
}

} // namespace openstation
