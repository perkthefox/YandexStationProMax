#pragma once
#include "net/external_media_session.hpp"
#include "net/youtube_match.hpp"
#include "system/tv_app_policy.hpp"
#include "utils/text.hpp"
#include <atomic>
#include <functional>
#include <string_view>

namespace openstation::tv_video {
using json::Value;
using youtube::Candidate;
inline constexpr const char* players[] = {
    "org.smarttube.stable", "org.smarttube.beta", "com.liskovsoft.smartyoutubetv2.tv",
    "com.liskovsoft.smarttubetv", "com.liskovsoft.smarttubetv.beta",
    "com.google.android.youtube.tv", "com.google.android.youtube"
};
inline bool smart(const std::string& pkg) {
    return pkg.rfind("org.smarttube.",0)==0 || pkg.rfind("com.liskovsoft.",0)==0;
}
inline bool known(const std::string& pkg) {
    return std::find(std::begin(players),std::end(players),pkg)!=std::end(players);
}
inline std::string app_alias(const std::string& app) {
    const auto id=tvapp::alias(tvapp::app_query(tvapp::normalize(app)));
    if (id=="ютубтв" || id=="youtubetv") return "youtube";
    if (id=="смарттуб" || id=="смарттюб" || id=="смарттубе" || id=="смарттюбе" ||
        id=="smarttubetv") return "smarttube";
    return id;
}
inline bool target(const std::string& app) {
    return app.empty() || known(app) || app_alias(app)=="smarttube" || app_alias(app)=="youtube";
}
inline bool accepts(const std::string& pkg, const std::string& app) {
    if (!known(pkg)) return false;
    if (known(app)) return app==pkg;
    return app.empty() || app_alias(app)=="youtube" || (smart(pkg) && app_alias(app)=="smarttube");
}
inline std::string select(const Value& apps, const std::string& app) {
    for (const auto* p : players) if (accepts(p,app)) {
        for (const auto& a : apps.arr_val)
            if (a.get("package") && a.get("package")->as_str()==p) return p;
    }
    return {};
}

// Android's content client prints one row per suggestion. Only use a
// YouTube thumbnail's canonical 11-character video ID, never the provider's
// session-local numeric row ID or any executable/search intent in a response.
inline std::string thumbnail_id(std::string_view uri) {
    constexpr std::string_view hosts[] = {"https://i.ytimg.com/", "https://i1.ytimg.com/",
        "https://i2.ytimg.com/","https://i3.ytimg.com/","https://i4.ytimg.com/","https://img.youtube.com/"};
    for (auto h:hosts) {
        if (uri.substr(0,h.size())!=h) continue;
        uri.remove_prefix(h.size());
        const auto sep=uri.find('/');
        const auto folder=uri.substr(0,sep);
        if (sep==uri.npos || (folder!="vi" && folder!="vi_webp")) return {};
        uri.remove_prefix(sep+1);
        const auto end=uri.find('/');
        if (end!=11 || !youtube::valid_video_id(uri.substr(0,end))) return {};
        return std::string(uri.substr(0,end));
    }
    return {};
}

inline std::vector<Candidate> suggestions(std::string_view dump) {
    std::vector<Candidate> results;
    while (!dump.empty() && results.size()<25) {
        const auto eol=dump.find('\n');
        auto row=dump.substr(0,eol);
        dump.remove_prefix(eol==dump.npos?dump.size():eol+1);
        if (row.substr(0,5)!="Row: " || row.size()>8192) continue;
        auto get=[&](std::string_view tag,std::string_view next) {
            const size_t pos=row.find(tag);
            if (pos==row.npos || row.find(tag,pos+1)!=row.npos) return std::string_view{};
            const auto start=pos+tag.size();
            const auto end=row.find(next,start);
            return end==row.npos ? std::string_view{} : row.substr(start,end-start);
        };
        auto title=get(", suggest_text_1=",", suggest_text_2=");
        auto author=get(", suggest_text_2=",", suggest_result_card_image=");
        auto image=get(", suggest_result_card_image=",", suggest_content_type=");
        auto id=thumbnail_id(image);
        if (id.empty() || title.empty() || title=="NULL" || title.size()>480 || author.size()>512 ||
            !utf8_is_valid(std::string(title)) || !utf8_is_valid(std::string(author))) continue;
        author=author.substr(0,author.find(" • "));
        results.push_back({id,std::string(title),author=="NULL" ? "" : std::string(author)});
    }
    return results;
}

inline bool verified(const ExternalMediaSession& current, const std::string& pkg, const Candidate& requested,
                     const std::string& stream_id = {}) {
    if (!current.playing || current.package!=pkg || !youtube::valid_video_id(requested.id)) return false;
    if (!stream_id.empty()) return smart(pkg) && stream_id==requested.id;
    if (requested.title.empty() || current.title.empty()) return false;
    if (tvapp::normalize(current.title)==tvapp::normalize(requested.title)) return true;
    // The Android description parser separates metadata on ", " even
    // when the title itself contains a comma.
    return !current.artist.empty() && tvapp::normalize(current.title+", "+current.artist)==tvapp::normalize(requested.title);
}
inline bool media_action(const std::string& action) {
    return action=="media_status" || action=="pause" || action=="resume" || action=="stop" ||
           action=="next" || action=="previous" || action=="seek";
}
inline bool reached(const std::string& action, const ExternalMediaSession& before,
                    const ExternalMediaSession& after, int64_t seek_ms=-1) {
    if (after.package!=before.package || before.package.empty()) return false;
    if (action=="pause") return after.paused;
    if (action=="resume") return after.playing;
    if (action=="stop") return !after.playing && !after.buffering;
    if (action=="next" || action=="previous")
        return after.playing && !after.title.empty() && !before.title.empty() && after.title!=before.title;
    if (action=="seek") return seek_ms>=0 && std::llabs(after.position_ms-seek_ms)<=1800 &&
        before.title==after.title && (after.playing || after.paused);
    return false;
}

using Transport = std::function<bool(const std::string&,const std::string&,const std::string&)>;
Value control(const Value& args, const Value& apps, const std::atomic<bool>* abort, const Transport& dispatch);
Value launch(const std::string& query, bool play, const std::string& app, const Value& apps,
             const std::atomic<bool>* abort, const std::function<void(bool)>& prepare_tv);
} // namespace openstation::tv_video
