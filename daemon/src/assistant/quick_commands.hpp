#pragma once

#include "assistant/video_request.hpp"
#include "system/alert_request.hpp"
#include <charconv>
#include <string>
#include <string_view>

namespace openstation {

enum class QuickCommand { None, Louder, Quieter, Next, Previous, Play, Pause, Stop, AlarmStop, VideoNext, VideoPrevious, VideoStop, Seek, Home, YouTube, YouTubeSearch, RadioPlay, RadioNext, RadioPrev, RadioStop };

struct QuickAction {
    QuickCommand command = QuickCommand::None;
    int seconds = 0;
    std::string query;
    AlarmTarget alarm_target = AlarmTarget::Any;
};

struct QuickPhrase {
    std::string_view text;
    QuickCommand command;
    AlarmTarget alarm_target = AlarmTarget::Any;
};

inline constexpr QuickPhrase kQuickPhrases[] = {
    {"громче", QuickCommand::Louder},
    {"сделай громче", QuickCommand::Louder},
    {"тише", QuickCommand::Quieter},
    {"сделай тише", QuickCommand::Quieter},
    {"потише", QuickCommand::Quieter},
    {"сделай потише", QuickCommand::Quieter},
    {"погромче", QuickCommand::Louder},
    {"сделай погромче", QuickCommand::Louder},
    {"прибавь громкость", QuickCommand::Louder},
    {"увеличь громкость", QuickCommand::Louder},
    {"прибавь звук", QuickCommand::Louder},
    {"сделай музыку громче", QuickCommand::Louder},
    {"убавь громкость", QuickCommand::Quieter},
    {"уменьши громкость", QuickCommand::Quieter},
    {"убавь звук", QuickCommand::Quieter},
    {"сделай музыку тише", QuickCommand::Quieter},
    {"дальше", QuickCommand::Next},
    {"следующий трек", QuickCommand::Next},
    {"следующая", QuickCommand::Next},
    {"следующее", QuickCommand::Next},
    {"следующий", QuickCommand::Next},
    {"следующая песня", QuickCommand::Next},
    {"следующую песню", QuickCommand::Next},
    {"включи следующую песню", QuickCommand::Next},
    {"включи следующий трек", QuickCommand::Next},
    {"переключи трек", QuickCommand::Next},
    {"следующее видео", QuickCommand::VideoNext},
    {"назад", QuickCommand::Previous},
    {"предыдущий трек", QuickCommand::Previous},
    {"предыдущая песня", QuickCommand::Previous},
    {"предыдущую песню", QuickCommand::Previous},
    {"включи предыдущую песню", QuickCommand::Previous},
    {"включи предыдущий трек", QuickCommand::Previous},
    {"предыдущее видео", QuickCommand::VideoPrevious},
    {"играй", QuickCommand::Play},
    {"продолжай", QuickCommand::Play},
    {"продолжи", QuickCommand::Play},
    {"продолжить", QuickCommand::Play},
    {"возобнови", QuickCommand::Play},
    {"сними с паузы", QuickCommand::Play},
    {"продолжи воспроизведение", QuickCommand::Play},
    {"возобнови воспроизведение", QuickCommand::Play},
    {"продолжи музыку", QuickCommand::Play},
    {"пауза", QuickCommand::Pause},
    {"на паузу", QuickCommand::Pause},
    {"поставь на паузу", QuickCommand::Pause},
    {"поставь музыку на паузу", QuickCommand::Pause},
    {"останови музыку", QuickCommand::Stop},
    {"поставь трек на паузу", QuickCommand::Pause},
    {"поставь на паузу музыку", QuickCommand::Pause},
    {"музыку на паузу", QuickCommand::Pause},
    {"выключи музыку", QuickCommand::Stop},
    {"останови воспроизведение", QuickCommand::Stop},
    {"стоп", QuickCommand::Stop},  // Stops a ringing alarm first, otherwise playback.
    {"хватит", QuickCommand::Stop},
    {"выключи", QuickCommand::AlarmStop},
    {"отбой", QuickCommand::AlarmStop},
    {"выключи таймер", QuickCommand::AlarmStop, AlarmTarget::Timer},
    {"отключи таймер", QuickCommand::AlarmStop, AlarmTarget::Timer},
    {"останови таймер", QuickCommand::AlarmStop, AlarmTarget::Timer},
    {"стоп таймер", QuickCommand::AlarmStop, AlarmTarget::Timer},
    {"сбрось таймер", QuickCommand::AlarmStop, AlarmTarget::Timer},
    {"убери таймер", QuickCommand::AlarmStop, AlarmTarget::Timer},
    {"выруби таймер", QuickCommand::AlarmStop, AlarmTarget::Timer},
    {"выключи будильник", QuickCommand::AlarmStop, AlarmTarget::Alarm},
    {"отключи будильник", QuickCommand::AlarmStop, AlarmTarget::Alarm},
    {"останови будильник", QuickCommand::AlarmStop, AlarmTarget::Alarm},
    {"стоп будильник", QuickCommand::AlarmStop, AlarmTarget::Alarm},
    {"останови видео", QuickCommand::VideoStop},
    {"домой", QuickCommand::Home},
    {"на главный экран", QuickCommand::Home},
    {"открой ютуб", QuickCommand::YouTube},
    {"открой youtube", QuickCommand::YouTube},
    {"открой смарттуб", QuickCommand::YouTube},
    {"включи радио", QuickCommand::RadioPlay},
    {"поставь радио", QuickCommand::RadioPlay},
    {"вруби радио", QuickCommand::RadioPlay},
    {"следующая радиостанция", QuickCommand::RadioNext},
    {"следующая станция", QuickCommand::RadioNext},
    {"предыдущая радиостанция", QuickCommand::RadioPrev},
    {"предыдущая станция", QuickCommand::RadioPrev},
    {"выключи радио", QuickCommand::RadioStop},
    {"останови радио", QuickCommand::RadioStop},
};

inline bool take_prefix(std::string_view& text, std::string_view prefix) {
    if (text.substr(0, prefix.size()) != prefix) return false;
    text.remove_prefix(prefix.size());
    return true;
}

inline bool take_suffix(std::string_view& text, std::string_view suffix) {
    if (text.size() < suffix.size() || text.substr(text.size() - suffix.size()) != suffix) return false;
    text.remove_suffix(suffix.size());
    return true;
}

inline int quick_duration_number(std::string_view text) {
    if (text.empty()) return 0;
    int value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec == std::errc{} && result.ptr == text.data() + text.size()) return value;
    constexpr std::string_view units[] = {
        "", "один", "два", "три", "четыре", "пять", "шесть", "семь", "восемь", "девять",
        "десять", "одиннадцать", "двенадцать", "тринадцать", "четырнадцать",
        "пятнадцать", "шестнадцать", "семнадцать", "восемнадцать", "девятнадцать",
    };
    if (text == "одну" || text == "одна") return 1;
    if (text == "сто") return 100;
    if (text == "две") return 2;
    for (int i = 1; i < 20; ++i) if (text == units[i]) return i;
    constexpr std::string_view tens[] = {"двадцать", "тридцать", "сорок", "пятьдесят",
                                         "шестьдесят", "семьдесят", "восемьдесят", "девяносто"};
    for (int i = 0; i < 8; ++i) {
        if (text == tens[i]) return (i + 2) * 10;
        auto rest = text;
        if (!take_prefix(rest, tens[i]) || !take_prefix(rest, " ")) continue;
        if (rest == "одну" || rest == "одна") return (i + 2) * 10 + 1;
        if (rest == "две") return (i + 2) * 10 + 2;
        for (int unit = 1; unit < 10; ++unit) if (rest == units[unit]) return (i + 2) * 10 + unit;
    }
    return 0;
}

// Consume a whole duration. Reject duplicate or ascending units, incomplete
// tails and out-of-range values before multiplying an untrusted ASR number.
inline int quick_duration_seconds(std::string_view text, int limit) {
    if (limit <= 0) return 0;
    int total = 0, previous = 86400;
    size_t start = 0;
    while (start < text.size()) {
        const auto end = text.find(' ', start);
        auto word = text.substr(start, end - start);
        const bool comma = take_suffix(word, ",");
        // ASR can join a number and its unit ("5мин", "1,5ч"). Don't
        // discard a separate prefix, as in "не 5мин" or "1 5мин".
        std::string_view compact;
        if (start == 0 && !word.empty() && word.front() >= '0' && word.front() <= '9') {
            const auto split = word.find_first_not_of("0123456789.,");
            if (split != word.npos) {
                compact = word.substr(0, split);
                word.remove_prefix(split);
            }
        }
        int unit = 0;
        if (word == "час" || word == "часа" || word == "часов" || word == "полчаса" ||
            word == "ч" || word == "ч.") unit = 3600;
        else if (word == "минут" || word == "минуты" || word == "минуту" ||
                 word == "минута" || word == "полминуты" || word == "мин" || word == "мин.") unit = 60;
        else if (word == "секунд" || word == "секунды" || word == "секунду" || word == "секунда" ||
                 word == "сек" || word == "сек.") unit = 1;
        if (!unit) {
            if (comma || end == text.npos || word.empty()) return 0;
            start = end + 1;
            continue;
        }
        if (unit >= previous) return 0;
        auto amount = compact.empty() ? text.substr(0, start ? start-1 : 0) : compact;
        // Accept both "два с половиной часа" and "два часа с половиной".
        // A trailing fraction must finish the request, never hide another clause.
        const bool post_half = !comma && unit > 1 && end != text.npos &&
                               text.substr(end+1) == "с половиной";
        int part = 0;
        if (word == "полчаса" || word == "полминуты") {
            if (!amount.empty() || post_half) return 0;
            part = unit / 2;
        } else if (amount.empty()) {
            if (word != "час" && word != "минуту" && word != "минута" &&
                word != "секунду" && word != "секунда") return 0;
            part = unit + (post_half ? unit/2 : 0);
        } else if (unit > 1 && (amount == "полтора" || amount == "полторы")) {
            if (post_half) return 0;
            part = unit + unit/2;
        } else if (amount == "четверть" && word == "часа") {
            if (post_half) return 0;
            part = 900;
        } else {
            const bool spoken_half = unit > 1 && take_suffix(amount, " с половиной");
            const bool decimal_half = unit > 1 && !spoken_half &&
                                      (take_suffix(amount, ",5") || take_suffix(amount, ".5"));
            if (decimal_half && amount.find_first_not_of("0123456789") != amount.npos) return 0;
            if (post_half && (spoken_half || decimal_half)) return 0;
            const int extra = (spoken_half || decimal_half || post_half) ? unit/2 : 0;
            const int n = quick_duration_number(amount);
            if ((n <= 0 && !(decimal_half && amount == "0")) ||
                extra > limit-total || n > (limit-total-extra)/unit) return 0;
            part = n * unit + extra;
        }
        if (part > limit - total || (total && part >= previous)) return 0;
        total += part;
        if (post_half) return total;
        if (end == text.npos) return comma ? 0 : total;
        text.remove_prefix(end+1);
        take_prefix(text, "и ");
        previous = unit;
        start = 0;
    }
    return 0;
}

inline int quick_seek_seconds(std::string_view text) {
    if (!take_prefix(text, "перемотай ") && !take_prefix(text, "прокрути ")) return 0;
    int direction = 0;
    if (take_prefix(text, "назад ")) direction = -1;
    else if (take_prefix(text, "вперед ") || take_prefix(text, "вперёд ")) direction = 1;
    else if (take_suffix(text, " назад")) direction = -1;
    else if (take_suffix(text, " вперед") || take_suffix(text, " вперёд")) direction = 1;
    if (direction == 0) return 0;
    take_prefix(text, "на ");
    return direction * quick_duration_seconds(text, 600);
}

// Strip only a standalone polite introduction or ending. Keep the rest of the
// utterance intact so "не включай" and trailing clauses cannot become commands.
inline std::string_view quick_request(std::string_view s) {
    if (!take_prefix(s, "пожалуйста, ")) take_prefix(s, "пожалуйста ");
    if (!take_suffix(s, ", пожалуйста")) take_suffix(s, " пожалуйста");
    return s;
}

inline bool quick_single_target(std::string_view query, size_t max_bytes) {
    if (query.empty() || query.size() > max_bytes || query.find_first_of("\r\n") != query.npos ||
        query.find_first_not_of(" ,\t.?!") == query.npos) return false;
    for (auto clause : {"если ", "когда ", "не надо", "не включай", "не сейчас", "не нужно",
                        "и выключи ", "и включи ", "и поставь ", "и сделай ", "и запусти "}) {
        auto pos = query.find(clause);
        if (pos == 0 || (pos != query.npos && query[pos-1] == ' ')) return false;
    }
    return true;
}

inline QuickAction quick_command_from_transcript(std::string_view transcript) {
    while (!transcript.empty() && transcript.front() == ' ') transcript.remove_prefix(1);
    while (!transcript.empty() &&
           (transcript.back() == ' ' || transcript.back() == '.' || transcript.back() == '!')) {
        transcript.remove_suffix(1);
    }
    transcript = quick_request(transcript);
    for (const auto& phrase : kQuickPhrases) {
        if (transcript == phrase.text) return {phrase.command, 0, {}, phrase.alarm_target};
    }
    if (const int seconds = quick_seek_seconds(transcript); seconds != 0)
        return {QuickCommand::Seek, seconds, {}};
    if (auto video = parse_video_request(transcript, ""); video) {
        return {video.play() ? QuickCommand::YouTube : QuickCommand::YouTubeSearch,
                0, std::move(video.query)};
    }
    auto query = transcript;
    if ((take_prefix(query, "включи радио ") || take_prefix(query, "поставь радио ") ||
         take_prefix(query, "вруби радио ")) && quick_single_target(query, 120)) {
        return {QuickCommand::RadioPlay, 0, std::string(query)};
    }
    return {};
}

} // namespace openstation
