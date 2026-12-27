#include "net/youtube_match.hpp"
#include <cassert>
#include <string>
#include <vector>

using namespace openstation::youtube;
namespace {
const std::string first = "ABCD1234567";
const std::string other = "xy_12345-Z0";

std::string page(const std::string& rows) {
    return R"(<html><script>var ytInitialData = {"contents":{"twoColumnSearchResultsRenderer":{"primaryContents":{"sectionListRenderer":{"contents":[{"itemSectionRenderer":{"contents":[)" +
        rows +
        R"(]}}]}},"secondaryContents":{"videoRenderer":{"videoId":"ZZZZ0000000","title":{"simpleText":"Как устроен телескоп"}}}}}};</script></html>)";
}
}

int main() {
    // Accept only YouTube hosts and complete video paths, not a random /watch
    // link, query parameter or renderer-looking string embedded in the request.
    for (const std::string prefix : {"https://www.youtube.com/watch?v=", "youtu.be/",
        "https://m.youtube.com/watch?list=foo&v=", "https://youtube.com/shorts/",
        "https://youtube.com/live/", "http://www.youtube.com/embed/", "https://www.youtube-nocookie.com/embed/"}) {
        assert(direct_video_id(prefix + other) == other);
    }
    assert(direct_video_id("Покажи «https://YOUTU.BE/" + first + "?si=example».") == first);
    assert(direct_video_id("https://www.youtube.com/watch?v=" + first + "&t=44") == first);
    for (const auto& bad : {
        "https://example.test/watch?v=" + first, "https://notyoutu.be/" + first,
        "https://www.youtube.com.example.test/watch?v=" + first,
        "https://example.test/?url=https://youtu.be/" + first,
        "https://youtube.com@elsewhere.test/shorts/" + first,
        "youtube.com/watch?v=" + first + "&v=" + other, "youtu.be/" + first + "x",
        "youtu.be/" + first + "/other", "youtu.be/" + first + " youtu.be/" + other,
        "https://youtube.com/watch?fakev=" + first, "/watch?v=" + first
    }) {
        assert(looks_like_url(bad));
        assert(direct_video_id(bad).empty());
    }
    assert(direct_video_id(R"({"videoRenderer":{"videoId":"ABCD1234567"}})").empty());
    assert(!looks_like_url("как устроен телескоп"));

    const std::vector<Candidate> telescope{
        {first, "Почемучка. Как устроен телескоп? Обучающий мультфильм для детей", "Почемучка"},
        {other, "Как устроен телескоп", "Научный канал"}
    };
    assert(choose("Покажи объяснение как устроен телескоп", telescope).id == other);
    assert(choose("Как устроен телескоп для детей", telescope).id == first);
    assert(choose("как устроен телескоп, Научный канал", telescope).id == other);
    assert(choose("научный канал", telescope).id.empty());
    assert(choose("Покажи фото Юпитера", telescope).id.empty());
    assert(choose("как устроен телескоп 2021", telescope).id.empty());
    assert(choose("телескоп", telescope).id.empty());
    assert(choose("ПОЛЁТ МАРСОХОДА", {
        {first,"How to get to Mars","Science"},
        {other,"Полет и посадка марсохода Curiosity на Марс","Космос"}
    }).id == other);
    assert(choose("Экспедиция марсохода", {{first, "Экспедиция марсоходов", ""}}).id == first);
    assert(choose("полёт марсохода 2", {{first,"Полет марсохода 20","Космос 2"}}).id.empty());
    assert(choose("Телескоп сезон 2 выпуск 3", {{other,"Телескоп сезон 3 выпуск 2",""}}).id.empty());
    assert(choose("полёт марсохода", {{first,"История марсохода","Марсоход"}}).id.empty());
    assert(choose("как устроен телескоп", {
        {first,"Как устроен телескоп Хаббл",""},
        {other,"Как устроен телескоп Уэбб",""}
    }).id.empty());
    assert(choose("Me at the zoo", {
        {first,"Me at the zoo was shot here | YouTube’s first video was shot here | whereabouts | jawed","Whereabouts"},
        {"jNQXAC9IVRw","Me at the zoo","jawed"}
    }).id == "jNQXAC9IVRw");
    assert(choose("как устроен телескоп", {
        {"invalid","Как устроен телескоп",""},
        {first,"Реклама: Как устроен телескоп",""},
        {other,"Sponsored Как устроен телескоп",""}
    }).id.empty());

    const std::string valid = R"({"videoRenderer": {"title":{"runs":[{"text":"Как устроен "},{"text":"телескоп \u0425аббл \"{NASA}\""}]},"videoId":"ABCD1234567","longBylineText":{"runs":[{"text":"Космос"}]}}})";
    const std::string ads = R"({"adSlotRenderer":{"videoRenderer":{"videoId":"xy_12345-Z0","title":{"simpleText":"Как устроен телескоп"}}}},
      {"videoRenderer":{"videoId":"xy_12345-Z0","title":{"simpleText":"Как устроен телескоп"},"badges":[{"metadataBadgeRenderer":{"label":"Реклама"}}]}},
      {"videoRenderer":{"videoId":"xy_12345-Z0","title":{"simpleText":"Как устроен телескоп"},"upcomingEventData":{}}},
      {"videoRenderer":{"videoId":"xy_12345-Z0","title":{"simpleText":"Как устроен телескоп"},"isPlayable":false}},
      {"videoRenderer":{"videoId":"xy_12345-Z0","title":{"simpleText":"Как устроен телескоп"},"navigationEndpoint":{"watchEndpoint":{"videoId":"ABCD1234567"}}}},
      {"videoRenderer":{"videoId":"xy_12345-Z0"}},
      {"compactVideoRenderer":{"videoId":"xy_12345-Z0","title":{"simpleText":"Как устроен телескоп"}}},
      {"shelfRenderer":{"videoRenderer":{"videoId":"xy_12345-Z0","title":{"simpleText":"Как устроен телескоп"}}}})";
    auto html = std::string(900000, ' ') + page(ads + "," + valid);
    auto candidates = search_candidates(html);
    assert(candidates.size() == 1 && candidates.front().id == first);
    assert(candidates[0].title == "Как устроен телескоп Хаббл \"{NASA}\"");
    assert(candidates[0].author == "Космос");
    assert(search_candidates(page(ads)).empty());
    assert(search_candidates(html.substr(0, 640 * 1024)).empty());
    assert(search_candidates(html.substr(0, html.size() - 34)).empty());
    assert(search_candidates("This is an unavailable page: /watch?v=ABCD1234567").empty());
    assert(search_candidates(page(valid) + std::string(max_page_bytes, 'x')).empty());
}
