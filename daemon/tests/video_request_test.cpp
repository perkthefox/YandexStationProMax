#include "assistant/video_request.hpp"
#include "assistant/quick_commands.hpp"

#include <cassert>
#include <cstdio>
#include <string>

using namespace openstation;

int main() {
    struct Case { const char *input, *query, *app, *action; };
    for (const auto& test : {
        Case{"включи видео АБВГД на ютубе", "АБВГД", "YouTube", "play"},
        Case{"найди в смарттубе северное сияние", "северное сияние", "SmartTube", "search"},
        Case{"покажи на ютубе Луну 4K", "Луну 4K", "YouTube", "play"},
        Case{"включи видео на YouTube спутник Земли", "спутник Земли", "YouTube", "play"},
        Case{"АЛИСА, включи, пожалуйста, «Фильм 2.0» в SmartTube!", "Фильм 2.0", "SmartTube", "play"},
        Case{"Покажи мне на YouTube видео про Юпитер", "про Юпитер", "YouTube", "play"},
        Case{"Пожалуйста, найди на Ютюбе видео Ёлки 2025.", "Ёлки 2025", "YouTube", "search"},
        Case{"Воспроизведи ролик Часть 1/2, пожалуйста!", "Часть 1/2", "", "play"},
        Case{"запусти видео GoPro HERO12: Тест-2 (2024)", "GoPro HERO12: Тест-2 (2024)", "", "play"},
        Case{"поищи видос Съёмка 4K 60fps в Смарт Тьюбе", "Съёмка 4K 60fps", "SmartTube", "search"},
        Case{"включи в Smart Tube видео 0012_Б", "0012_Б", "SmartTube", "play"},
        Case{"найди на You Tube Новое и старое", "Новое и старое", "YouTube", "search"},
        Case{"включи видео Старт ракеты", "Старт ракеты", "", "play"},
        Case{"найди видео C++ 17", "C++ 17", "", "search"},
        Case{"Включи радио маяк на youtube", "радио маяк", "YouTube", "play"},
        Case{"Включи https://youtu.be/AbC-12_dEf0?t=59", "https://youtu.be/AbC-12_dEf0?t=59",
             "YouTube", "play"},
        Case{"Включи в SmartTube https://www.youtube.com/watch?v=AbC-12_dEf0&t=42s",
             "https://www.youtube.com/watch?v=AbC-12_dEf0&t=42s", "SmartTube", "play"},
        Case{"включи видео https://m.youtube.com/watch?list=foo&v=AbC-12_dEf0",
             "https://m.youtube.com/watch?list=foo&v=AbC-12_dEf0", "YouTube", "play"},
        Case{"найди видео https://www.youtube.com/shorts/AbC-12_dEf0",
             "https://www.youtube.com/shorts/AbC-12_dEf0", "YouTube", "search"}
    }) {
        const auto request = parse_video_request(test.input);
        if (!request || request.query != test.query || request.app != test.app ||
            request.action != test.action) std::fprintf(stderr, "mismatch: %s\n", test.input);
        assert(request && request.query == test.query && request.app == test.app &&
               request.action == test.action && request.play() == (request.action == "play"));
        const auto args = video_request_args(request);
        assert(args.get("action") && args.get("action")->as_str() == test.action);
        assert(args.get("query") && args.get("query")->as_str() == test.query);
        assert((args.get("app") != nullptr) == request.explicit_app());
        if (request.explicit_app()) assert(args.get("app")->as_str() == test.app);
    }
    assert(parse_video_request("Эй, Станция, найди в смарттубе Роботы-2", "эй станция;дом").query ==
           "Роботы-2");
    assert(!parse_video_request("Станция, найди на ютубе роботов", "дом"));
    assert(!parse_video_request("Алиса, найди видео космос", ""));
    assert(!parse_video_request("Алиса, не включи видео про космос"));

    for (auto input : {
        "", "включи", "видео про лес", "включи музыку", "поставь трек Ели",
        "включи радио маяк", "найди погоду", "покажи мои приложения", "запусти сценарий Кино",
        "как включить видео на ютубе", "она сказала включи видео на ютубе про котов",
        "«Включи видео про природу»", "не включи видео на ютубе про горы",
        "найди на ютубе не надо", "включи видео коты не сейчас", "найди в SmartTube фильм, но не запускай",
        "поставь видео коты на ютубе, нет, отмени", "покажи видео про лес, когда вернусь",
        "включи видео коты через 5 минут", "включи видео, если попросит ребёнок",
        "включи видео коты и зажги свет", "включи на YouTube коты и закрой шторы",
        "включи видео коты и выключи лампу", "включи видео коты, затем поставь таймер",
        "найди на ютубе космос и включи", "включи видео коты\nвключи музыку",
        "включи видео коты?", "включи видео коты; выключи свет",
        "включи видео 5 минут назад", "покажи на ютубе главную", "покажи на ютубе историю",
        "поставь видео на паузу", "поставь на ютубе на паузу", "поставь на паузу видео на YouTube",
        "перемотай видео назад на 10 секунд", "поставь видео на 02:45", "включи видео сначала",
        "покажи следующее видео на ютубе", "включи предыдущий ролик в SmartTube",
        "включи видео погромче", "включи субтитры на YouTube", "покажи на YouTube подписки",
        "покажи настройки в SmartTube", "покажи первый на YouTube", "включи на YouTube второй результат",
        "открой youtube", "запусти ютуб", "включи смарттуб", "запусти приложение ютуб",
        "покажи на YouTube", "найди видео в SmartTube", "найди видео на You Tube",
        "включи видео", "найди на ютубе видео", "покажи в ютубе …", "включи видео «»",
        "найди в YouTube Music звуки природы", "включи видео Юпитер в Кинопоиске",
        "покажи видео Юпитер в BYLAMPA", "найди видео Юпитер в Лампе", "покажи видео Юпитер в Старте",
        "включи видео Юпитер на Рутюбе", "покажи видео Юпитер в Plex", "найди видео Юпитер в Wink",
        "покажи видео Юпитер на Яндекс Музыке", "включи видео Юпитер в Telegram",
        "покажи видео Юпитер на RuTube", "найди в YouTube Марс в SmartTube",
        "покажи видео Юпитер на YouTube Music", "включи видео в ВК",
        "включи видео https://example.com/watch?v=AbC-12_dEf0",
        "включи https://example.org/youtube.com/shorts/AbC-12_dEf0",
        "включи видео https://youtube.com/watch?v=AbC-12_dEf0&v=ABCd1234567",
        "включи видео https://youtu.be/short", "найди на ютубе https://www.youtube.com/",
    }) {
        const auto request = parse_video_request(input);
        if (request) std::fprintf(stderr, "unexpected activation: %s -> %s\n", input, request.query.c_str());
        assert(!request && !request.play() && !request.explicit_app());
        assert(video_request_args(request).obj_val.empty());
    }

    assert(parse_video_request("включи видео " + std::string(240, 'Z')).query.size() == 240);
    assert(!parse_video_request("включи видео " + std::string(241, 'Z')));
    assert(!parse_video_request("включи видео " + std::string("abc\0def", 7)));
    assert(!parse_video_request("найди видео \xff"));
    assert(!parse_video_request("включи видео " + std::string(1024, 'x')));

    const auto find = quick_command_from_transcript("найди в смарттубе Спутник 2");
    assert(find.command == QuickCommand::YouTubeSearch && find.query == "Спутник 2");
    const auto play = quick_command_from_transcript("включи видео АБВГД на ютубе");
    assert(play.command == QuickCommand::YouTube && play.query == "АБВГД");
    assert(quick_command_from_transcript("открой ютуб").command == QuickCommand::YouTube);
    assert(quick_command_from_transcript("открой ютуб").query.empty());
    assert(quick_command_from_transcript("поставь видео на паузу").command != QuickCommand::YouTube);
    assert(quick_command_from_transcript("следующее видео").command == QuickCommand::VideoNext);
    assert(quick_command_from_transcript("перемотай назад на 10 секунд").seconds == -10);
    std::puts("video request parsing and routing OK");
}
