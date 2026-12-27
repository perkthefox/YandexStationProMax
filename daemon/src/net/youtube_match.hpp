#pragma once

#include "assistant/assistant_intents.hpp"
#include "utils/json_min.hpp"

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
#include <vector>

namespace openstation::youtube {

// Shared by the HTML search path and the installed TV search provider.
// A result must have its own title, never a title borrowed from a neighbour.
struct Candidate {
    std::string id;
    std::string title;
    std::string author;
};

inline bool valid_video_id(std::string_view id) {
    return id.size() == 11 && std::all_of(id.begin(), id.end(), [](unsigned char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
               (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
    });
}

inline std::string lowercase_ascii(std::string_view in) {
    std::string lower(in);
    for (auto& ch : lower) if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    return lower;
}

inline bool looks_like_url(std::string_view text) {
    const auto s = lowercase_ascii(text);
    for (auto part : {"://", "www.", "youtu.be/", "youtube.com/", "youtube-nocookie.com/", "watch?v="})
        if (s.find(part) != std::string::npos) return true;
    return false;
}

inline std::string id_from_url(std::string_view url) {
    if (url.find_first_of("\\\r\n\t") != url.npos) return {};
    const auto scheme = url.find("://");
    if (scheme != url.npos) {
        const auto protocol = lowercase_ascii(url.substr(0, scheme));
        if (protocol != "https" && protocol != "http") return {};
        url.remove_prefix(scheme + 3);
    }
    const auto slash = url.find('/');
    if (slash == url.npos) return {};
    const auto host = lowercase_ascii(url.substr(0, slash));
    auto path = url.substr(slash + 1);
    path = path.substr(0, path.find('#'));
    auto segment = path.substr(0, path.find('?'));
    if (!segment.empty() && segment.back() == '/') segment.remove_suffix(1);
    auto valid = [](std::string_view id) { return valid_video_id(id) ? std::string(id) : std::string(); };
    if (host == "youtu.be" || host == "www.youtu.be") return valid(segment);
    const bool embed_only = host == "www.youtube-nocookie.com" || host == "youtube-nocookie.com";
    if (!embed_only && host != "youtube.com" && host != "www.youtube.com" &&
        host != "m.youtube.com" && host != "music.youtube.com") return {};
    if (segment.substr(0, 6) == "embed/") return valid(segment.substr(6));
    if (embed_only) return {};
    if (segment.substr(0, 7) == "shorts/") return valid(segment.substr(7));
    if (segment.substr(0, 5) == "live/") return valid(segment.substr(5));
    const auto question = path.find('?');
    if (segment != "watch" || question == path.npos) return {};
    auto params = path.substr(question + 1);
    std::string id;
    while (!params.empty()) {
        const auto end = params.find('&');
        const auto param = params.substr(0, end);
        if (param.substr(0, 2) == "v=") {
            if (!id.empty() || !valid_video_id(param.substr(2))) return {};
            id = std::string(param.substr(2));
        }
        if (end == params.npos) break;
        params.remove_prefix(end + 1);
    }
    return id;
}

inline std::string direct_video_id(std::string_view text) {
    if (text.empty() || text.size() > 4096 || !looks_like_url(text)) return {};
    // Split only at word boundaries. Never follow a redirect URL, parse HTML
    // as a user link, or accept an identifier on an unrelated domain.
    std::string id;
    while (!text.empty()) {
        const auto end = text.find_first_of(" \t\r\n");
        auto token = text.substr(0, end);
        if (looks_like_url(token)) {
            while (!token.empty() && std::string_view("('\"[<").find(token.front()) != token.npos) token.remove_prefix(1);
            if (token.substr(0, 2) == "«") token.remove_prefix(2);
            while (!token.empty() && std::string_view(")'\"]>.,!;").find(token.back()) != token.npos) token.remove_suffix(1);
            if (token.size() >= 2 && token.substr(token.size()-2) == "»") token.remove_suffix(2);
            const auto candidate = id_from_url(token);
            if (candidate.empty() || (!id.empty() && candidate != id)) return {};
            id = candidate;
        }
        if (end == text.npos) break;
        text.remove_prefix(end + 1);
    }
    return id;
}

namespace match_detail {
using Words = std::vector<std::string>;

inline Words words(std::string_view text, bool request = false) {
    const std::string lower = detail::normalize_intent_text(text);
    Words out;
    std::string token;
    auto flush = [&] {
        if (token.empty()) return;
        // Generic launch instructions are not title words. Keep episode numbers,
        // years, names and descriptive qualifiers, including short ones.
        if (!detail::intent_in(token, {"и","а","в","во","с","со","к","о","об","на","из","для","про","по","от",
                                       "называется","ютуб","ютубе","ютюб","ютюбе","youtube","the","of","on","a","and"}) &&
            !(request && out.empty() && detail::intent_in(token, {
                "включи","включить","поставь","найди","открой","запусти","покажи","посмотри","пожалуйста",
                "видео","видеоролик","ролик","ролики","объяснение","объясни","video","play","find","watch","please"})))
            out.push_back(token);
        token.clear();
    };
    for (size_t i = 0; i < lower.size();) {
        const auto ch = static_cast<unsigned char>(lower[i]);
        if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')) token += lower[i++];
        else if ((ch == 0xd0 || ch == 0xd1) && i + 1 < lower.size()) {
            token.append(lower, i, 2);
            i += 2;
        } else {
            flush();
            ++i;
        }
    }
    flush();
    return out;
}

// Conservative case matching only for Cyrillic words with a substantial stem.
inline std::string_view stem(std::string_view s) {
    if (s.size() < 10 || static_cast<unsigned char>(s.front()) < 128) return s;
    for (std::string_view suffix : {"ами","ями","ого","его","ому","ему","ом","ем","ах","ях","ов","ев","ам","ям",
                                    "ой","ей","ую","ая","ый","ые","ое","ых","их","а","е","у","ы","и","я","ю"}) {
        if (s.size() >= 8 + suffix.size() && s.substr(s.size() - suffix.size()) == suffix)
            return s.substr(0, s.size() - suffix.size());
    }
    return s;
}

inline int score(const Words& query, const Words& title, const Words& author) {
    if (query.empty() || title.empty() || detail::intent_in(title.front(), {"реклама","sponsored","advertisement","рекламное"}))
        return 0;
    if (title == query) return 10000;
    // Do not autoplay the first loosely related result for an artist, channel
    // name or a single topic. Two terms or a matching full title are needed.
    if (query.size() == 1) return 0;
    std::vector<bool> used(title.size() + author.size());
    int title_hits = 0, exact = 0, adjacent = 0;
    size_t previous = title.size(), previous_number = title.size();
    for (const auto& q : query) {
        auto find = [&](const Words& in, size_t offset) {
            size_t similar = in.size();
            for (size_t i = 0; i < in.size(); ++i) {
                if (used[offset+i]) continue;
                if (in[i] == q) return i;
                if (similar == in.size() && stem(in[i]) == stem(q)) similar = i;
            }
            return similar;
        };
        auto pos = find(title, 0);
        if (pos < title.size()) {
            // Preserve a multi-number request's order (season 2 episode 3
            // must not play season 3 episode 2).
            if (q.find_first_of("0123456789") != std::string::npos) {
                if (previous_number != title.size() && pos <= previous_number) return 0;
                previous_number = pos;
            }
            used[pos] = true;
            ++title_hits;
            if (q == title[pos]) ++exact;
            if (previous < title.size() && pos == previous + 1) ++adjacent;
            previous = pos;
        } else {
            // A missing year, episode or other number must never match by
            // accident through digits in a channel name.
            if (q.find_first_of("0123456789") != std::string::npos) return 0;
            pos = find(author, title.size());
            if (pos >= author.size()) return 0;
            used[title.size()+pos] = true;
        }
    }
    if (title_hits == 0 || 2 * title_hits < int(query.size())) return 0;
    return 1000 + title_hits * 60 + exact * 16 + adjacent * 12 - std::min<int>(title.size()-title_hits, 80);
}
} // namespace match_detail

inline Candidate choose(std::string_view query, const std::vector<Candidate>& candidates) {
    if (query.empty() || query.size() > 2048 || looks_like_url(query)) return {};
    const auto terms = match_detail::words(query, true);
    if (terms.empty() || terms.size() > 48) return {};
    Candidate best;
    int high = 0;
    bool tied = false;
    match_detail::Words best_title;
    for (const auto& item : candidates) {
        if (!valid_video_id(item.id) || item.title.empty() || item.title.size() > 1024 ||
            item.author.size() > 512 || item.title.find_first_of("\r\n\t") != std::string::npos) continue;
        const auto title = match_detail::words(item.title);
        const auto score = match_detail::score(terms, title, match_detail::words(item.author));
        if (score > high) {
            high = score;
            best = item;
            best_title = title;
            tied = false;
        } else if (high && score == high && best.id != item.id && best_title != title) {
            tied = true;
        }
    }
    return tied ? Candidate{} : best;
}

namespace match_detail {
inline const json::Value* child(const json::Value* parent, const char* field) {
    return parent ? parent->get(field) : nullptr;
}

inline std::string rendered_text(const json::Value* field) {
    if (const auto* simple = child(field, "simpleText"); simple && simple->is_str()) return simple->str_val;
    std::string text;
    if (const auto* runs = child(field, "runs"); runs && runs->is_arr()) {
        for (const auto& run : runs->arr_val) {
            if (const auto* part = run.get("text"); part && part->is_str()) text += part->str_val;
            if (text.size() > 1024) return {};
        }
    }
    return text;
}

inline bool promoted(const json::Value& row) {
    if (row.get("adSlotRenderer") || row.get("adInfoRenderer") || row.get("promotedVideoRenderer") ||
        row.get("adRenderer") || row.get("searchPyvRenderer")) return true;
    if (const auto* badges = row.get("badges"); badges && badges->is_arr()) {
        for (const auto& badge : badges->arr_val) {
            if (badge.get("adBadgeRenderer")) return true;
            const auto* meta = badge.get("metadataBadgeRenderer");
            for (auto k : {"label","style"}) {
                const auto* v = child(meta, k);
                if (!v || !v->is_str()) continue;
                if (detail::intent_in(detail::normalize_intent_text(v->str_val), {
                    "реклама","ad","sponsored","promoted","badge style type ad","badge style type sponsored"}))
                    return true;
            }
        }
    }
    return false;
}

// Extract just the bounded data object. Braces inside titles or escaped
// strings cannot move the end of the JSON object. No JavaScript is evaluated.
inline std::string_view initial_data(std::string_view html) {
    const auto marker = html.find("ytInitialData");
    if (marker == html.npos) return {};
    html.remove_prefix(marker + std::string_view("ytInitialData").size());
    if (html.substr(0, 2) == "\"]" || html.substr(0, 2) == "']") html.remove_prefix(2);
    auto trim = [&] {
        while (!html.empty() && std::isspace(static_cast<unsigned char>(html.front()))) html.remove_prefix(1);
    };
    trim();
    if (html.empty() || html.front() != '=') return {};
    html.remove_prefix(1);
    trim();
    if (html.empty() || html.front() != '{') return {};
    bool quoted = false;
    int depth = 0;
    for (size_t i = 0; i < html.size(); ++i) {
        const auto c = html[i];
        if (quoted && c == '\\') ++i;
        else if (c == '"') quoted = !quoted;
        else if (!quoted && c == '{') ++depth;
        else if (!quoted && c == '}' && --depth == 0) return html.substr(0, i+1);
    }
    return {};
}
} // namespace match_detail

inline constexpr size_t max_page_bytes = 3 * 1024 * 1024;

inline std::vector<Candidate> search_candidates(std::string_view html) {
    using namespace match_detail;
    if (html.empty() || html.size() > max_page_bytes) return {};
    const auto raw = initial_data(html);
    json::Value data;
    if (raw.empty() || !json::Parser::parse(std::string(raw), data)) return {};
    // Descend only through the primary search results, not through the whole
    // tree. Ads, unrelated shelves, Playlists and sidebars may embed video IDs.
    const auto* contents = data.get("contents");
    const auto* primary = child(child(contents, "twoColumnSearchResultsRenderer"), "primaryContents");
    const auto* sections = child(child(primary, "sectionListRenderer"), "contents");
    if (!sections) sections = child(child(contents, "sectionListRenderer"), "contents");
    if (!sections || !sections->is_arr()) return {};
    std::vector<Candidate> candidates;
    for (const auto& section : sections->arr_val) {
        const auto* rows = child(section.get("itemSectionRenderer"), "contents");
        if (!rows || !rows->is_arr()) continue;
        for (const auto& row : rows->arr_val) {
            const auto* video = row.get("videoRenderer");
            if (!video || !video->is_obj() || promoted(row) || promoted(*video)) continue;
            if (video->get("upcomingEventData") || video->get("unplayableText")) continue;
            if (const auto* playable = video->get("isPlayable"); playable && !playable->as_bool()) continue;
            const auto* id = video->get("videoId");
            if (!id || !id->is_str() || !valid_video_id(id->str_val)) continue;
            const auto* endpoint = child(video->get("navigationEndpoint"), "watchEndpoint");
            if (const auto* actual = child(endpoint, "videoId"); actual && actual->as_str() != id->str_val) continue;
            auto title = rendered_text(video->get("title"));
            if (title.empty()) continue;
            auto author = rendered_text(video->get("ownerText"));
            if (author.empty()) author = rendered_text(video->get("longBylineText"));
            candidates.push_back({id->str_val, std::move(title), std::move(author)});
            if (candidates.size() == 50) return candidates;
        }
    }
    return candidates;
}

} // namespace openstation::youtube
