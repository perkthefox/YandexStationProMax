#pragma once
#include "assistant/assistant_intents.hpp"
#include <string>
#include <string_view>
#include <vector>

namespace openstation {
namespace compound_detail {

// Treat a quoted title as one opaque object. Keep punctuation as a possible
// clause boundary before the ordinary intent normalizer strips it.
inline std::string words(std::string_view input) {
    std::string text;
    text.reserve(input.size());
    std::string_view close;
    for (size_t i = 0; i < input.size();) {
        auto consume = [&](std::string_view token) {
            if (input.substr(i, token.size()) != token) return false;
            i += token.size();
            return true;
        };
        if (!close.empty()) {
            if (consume(close)) close = {};
            else ++i;
            continue;
        }
        if (consume("«")) close = "»";
        else if (consume("“")) close = "”";
        else if (consume("„")) close = "“";
        else if (consume("\"")) close = "\"";
        else if ((i == 0 || input[i-1] == ' ') && consume("'")) close = "'";
        if (!close.empty()) {
            text += " title ";
            continue;
        }
        if (consume("—") || consume("…")) {
            text += " | ";
            continue;
        }
        const char ch = input[i++];
        if (std::string_view(".,!?;:\n&+").find(ch) != std::string_view::npos) text += " | ";
        else text += ch;
    }
    return detail::normalize_intent_text(text);
}

inline bool verb(std::string_view w) {
    return detail::intent_in(w, {
        "включи", "включите", "дай", "вруби", "выруби", "выключи", "выключите", "отключи", "зажги", "погаси", "потуши",
        "открой", "закрой", "запусти", "зайди", "выйди", "перейди", "вернись", "нажми", "выбери",
        "переключи", "переключись", "пролистай", "прокрути", "введи", "найди", "поищи", "покажи",
        "поставь", "сделай", "настрой", "измени", "поменяй", "установи", "выстави", "перенеси",
        "позови", "убери", "назови", "отмени", "сними", "удали", "добавь", "создай", "напомни", "разбуди", "сохрани",
        "увеличь", "уменьши", "прибавь", "убавь", "подними", "опусти", "снизь", "приглуши",
        "сыграй", "воспроизведи", "приостанови", "продолжи", "возобнови", "останови", "пропусти",
        "перемотай", "лайкни", "проверь", "скажи", "расскажи", "прочитай", "передай", "отправь",
        "запомни", "выполни", "заблокируй", "подключи", "активируй", "перезагрузи",
        "turn", "switch", "open", "close", "launch", "start", "find", "search", "show", "press",
        "select", "click", "type", "scroll", "play", "pause", "resume", "stop", "skip", "mute",
        "unmute", "dim", "enable", "disable", "set", "change", "raise", "lower", "increase",
        "decrease", "cancel", "add", "remove", "create", "remind", "tell", "read", "send", "check"
    });
}

enum class Target { None, Lights, Media, TV, Timer, Alarm, Volume, Weather, Clock, Blinds };
inline Target target(std::string_view w) {
    if (detail::intent_in(w, {"свет", "освещение", "лампу", "люстру", "лампочки", "подсветку", "light", "lights"}))
        return Target::Lights;
    if (detail::intent_in(w, {"музыку", "музыка", "радио", "music", "radio"})) return Target::Media;
    if (detail::intent_in(w, {"телевизор", "тв", "экран", "кино", "кинопоиск", "ютуб", "ютюб", "tv", "youtube", "netflix"})) return Target::TV;
    if (detail::intent_in(w, {"таймер", "timer"})) return Target::Timer;
    if (detail::intent_in(w, {"будильник", "alarm"})) return Target::Alarm;
    if (detail::intent_in(w, {"громкость", "звук", "volume"})) return Target::Volume;
    if (detail::intent_in(w, {"погода", "погоду", "weather"})) return Target::Weather;
    if (detail::intent_in(w, {"время", "времени", "time"})) return Target::Clock;
    if (detail::intent_in(w, {"шторы", "жалюзи", "blinds", "curtains"})) return Target::Blinds;
    return Target::None;
}

inline bool separator(std::string_view w) {
    return detail::intent_in(w, {"|", "и", "а", "но", "потом", "затем", "заодно", "также", "плюс",
                                  "одновременно", "параллельно", "and", "then", "also", "plus"});
}
} // namespace compound_detail

// A hint for routing and response scheduling only. Never split the utterance,
// fabricate tool calls or grant permissions based on this classification.
inline bool compound_command(const std::string& request) {
    using namespace compound_detail;
    const auto text = words(request);
    std::vector<std::string_view> tokens;
    for (std::string_view rest(text); !rest.empty();) {
        const auto i = rest.find(' ');
        tokens.push_back(rest.substr(0, i));
        if (i == std::string_view::npos) break;
        rest.remove_prefix(i + 1);
    }
    bool previous_action = false;
    Target previous = Target::None;
    for (size_t i = 0; i < tokens.size();) {
        if (separator(tokens[i])) { ++i; continue; }
        Target object = Target::None;
        bool action = false, negated = false, question = false;
        size_t verb_at = tokens.size();
        for (; i < tokens.size() && !separator(tokens[i]); ++i) {
            const auto w = tokens[i];
            if (detail::intent_in(w, {"не","или","либо","or","not","don","never"})) negated = true;
            if (negated) continue;
            if (detail::intent_in(w, {"какая","какое","который","сколько","what","how"})) question = true;
            const auto t = target(w);
            if (question && !previous_action && (t == Target::Weather || t == Target::Clock || t == Target::Volume))
                action = true;
            // A bare volume setting is a complete action, including when
            // the recognizer omitted "and" on either side of the level.
            if (t == Target::Volume && i + 1 < tokens.size() && !separator(tokens[i+1])) {
                if (action && object != Target::None && object != Target::Volume &&
                    verb_at < i && i - verb_at > 1) return true;
                if (verb_at == tokens.size()) verb_at = i;
                action = true;
            }
            if (t != Target::None) object = t;
            if (verb(w) && !(w == "play" && i && tokens[i - 1] == "google")) {
                // Recognition may omit commas. Require an actual first object
                // before accepting a second verb without any conjunction.
                if (verb_at < i && i - verb_at > 1 && object != Target::None) return true;
                verb_at = i;
                action = true;
            }
            if (detail::intent_in(w, {"потише","тише","погромче","громче","пауза","стоп",
                                      "дальше","назад","следующий","следующую","предыдущий","предыдущую","louder","quieter","next","previous"}))
                action = true;
        }
        if (previous_action && (action || (object != Target::None && previous != Target::None && object != previous)))
            return true;
        if (action) {
            previous_action = true;
            previous = object;
        }
    }
    return false;
}
} // namespace openstation
