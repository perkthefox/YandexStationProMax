#pragma once

#include "net/timezone_db.hpp"
#include "utils/json_min.hpp"
#include "utils/text.hpp"
#include <algorithm>
#include <array>
#include <ctime>
#include <string_view>

namespace openstation::tv_glance {
using json::Value;
namespace detail {
inline const Value& field(const Value& v, const char* key) {
    static const Value empty;
    const auto* p = v.get(key);
    return p ? *p : empty;
}

inline int digits(std::string_view text) {
    int n = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return -1;
        n = n * 10 + c - '0';
    }
    return n;
}

// Test both sides of a DST fold. Reject normalized invalid dates and missing
// wall-clock minutes instead of advertising a different time.
inline time_t occurrence(std::tm day, int h, int m, time_t now) {
    time_t best = 0;
    for (int dst : {0, 1}) {
        auto t = day;
        t.tm_hour = h; t.tm_min = m; t.tm_sec = 0; t.tm_isdst = dst;
        const time_t at = std::mktime(&t);
        if (at <= now || (best && at >= best)) continue;
        if (t.tm_year == day.tm_year && t.tm_mon == day.tm_mon && t.tm_mday == day.tm_mday &&
            t.tm_hour == h && t.tm_min == m && t.tm_sec == 0) best = at;
    }
    return best;
}

inline time_t next_alarm(const Value& local, const Value& native, time_t now, bool available) {
    std::tm today{};
    if (now < 1700000000 || !localtime_r(&now, &today)) return 0; // scheduler's clock-sync guard
    auto zone = current_timezone_name();
#ifndef __ANDROID__
    if (zone.empty()) if (auto* env = std::getenv("TZ")) zone = env;
#endif
    time_t best = 0;
    auto consider = [&](time_t at) { if (at && (!best || at < best)) best = at; };
    auto visit = [&](const Value& a, bool stock) {
        if (!field(a,"enabled").bool_val || field(a,"ringing").bool_val) return;
        const std::string_view clock = field(a,"time").str_val;
        if (clock.size()!=5 || clock[2]!=':') return;
        int h = digits(clock.substr(0,2)), m = digits(clock.substr(3));
        if (h<0 || h>23 || m<0 || m>59) return;
        std::array<bool,7> days{};
        if (stock) {
            // The station schedules in local civil time. Do not silently
            // reinterpret a schedule explicitly assigned to another zone.
            if (auto* tz=a.get("timezone"); tz && (!tz->is_str() || tz->str_val!=zone)) return;
            for (const auto& date : field(a,"dates").arr_val) {
                const std::string_view s = date.str_val;
                if (s.size()!=10 || s[4]!='-' || s[7]!='-') continue;
                std::tm day{};
                day.tm_year = digits(s.substr(0,4))-1900;
                day.tm_mon = digits(s.substr(5,2))-1;
                day.tm_mday = digits(s.substr(8));
                if (day.tm_year >= today.tm_year && day.tm_mon>=0 && day.tm_mon<12 &&
                    day.tm_mday>0 && day.tm_mday<=31) consider(occurrence(day,h,m,now));
            }
            for (const auto& w : field(a,"weekdaysMon1").arr_val) {
                const int n = w.as_int();
                if (n>=1 && n<=7 && n==w.num_val) days[n-1] = true;
            }
        } else {
            const auto& mask = field(a,"days").arr_val;
            if (mask.size()!=7) return;
            for (size_t i=0; i<7; ++i) {
                if (!mask[i].is_bool()) return;
                days[i] = mask[i].bool_val;
            }
            // An enabled local one-shot is disabled by the scheduler on fire.
            if (std::none_of(days.begin(),days.end(),[](bool d){ return d; })) days.fill(true);
        }
        if (std::none_of(days.begin(),days.end(),[](bool d){ return d; })) return;
        // Calendar arithmetic keeps local time across short/long days. A
        // skipped weekly minute may require the following week's occurrence.
        auto day = today;
        for (int i=0; i<=14; ++i) {
            if (days[(day.tm_wday+6)%7]) {
                if (auto at=occurrence(day,h,m,now)) { consider(at); break; }
            }
            ++day.tm_mday;
            day.tm_hour=12; day.tm_min=day.tm_sec=0; day.tm_isdst=-1;
            if (std::mktime(&day)==-1) break;
        }
    };
    for (const auto& a : local.arr_val) visit(a,false);
    if (available) for (const auto& a : native.arr_val) visit(a,true);
    return best;
}
// sourceLabel may include a playlist name or the user's search query.
inline const char* provider(std::string_view type) {
    if (type=="spotify") return "Spotify";
    if (type=="soundcloud") return "SoundCloud";
    if (type=="tidal") return "Tidal";
    if (type=="qobuz") return "Qobuz";
    if (type=="radio") return "Радио";
    if (type=="local") return "Музыка на станции";
    for (auto s : {"ym","yandex","yandex_music","yandex-music","my_wave","recent_then_wave",
                   "search","playlist","likes","album","artist","chart"})
        if (type==s) return "Яндекс Музыка";
    return "Плеер";
}

inline std::string track_text(const Value& music, const char* key) {
    const auto& text = field(music,key).str_val;
    if (text.empty() || text.size()>4096 || text.find("://")!=text.npos ||
        text.find_first_not_of(' ')==text.npos || !utf8_is_valid(text) ||
        std::any_of(text.begin(),text.end(),[](unsigned char c){ return c<32 || c==127; })) return {};
    for (auto id : {"trackId","userLogin","externalPackage","streamUrl","permalinkUrl"})
        if (text==field(music,id).str_val) return {};
    return utf8_prefix(text,256);
}
} // namespace detail

inline Value build(const Value& local, const Value& native, const Value& timers,
                   const Value& music, time_t now, bool native_available) {
    using detail::field;
    auto out = Value::make_obj();
    out["ok"] = Value::make_bool(true);
    if (auto at=detail::next_alarm(local,native,now,native_available))
        out["alarmEpoch"] = Value::make_int(at);

    int seconds = 0;
    for (const auto& timer : timers.arr_val) {
        if (field(timer,"mode").str_val!="alert") continue;
        const auto& left = field(timer,"remainingSec");
        const int n = left.as_int();
        if (n>0 && n<=86400 && n==left.num_val && (!seconds || n<seconds)) seconds=n;
    }
    if (seconds) out["timerSeconds"] = Value::make_int(seconds);

    const auto& playing = field(music,"playing");
    const auto& paused = field(music,"paused");
    const auto& type = field(music,"sourceType").str_val;
    if (!playing.is_bool() || !paused.is_bool() || playing.bool_val==paused.bool_val ||
        field(music,"buffering").as_bool() || type=="idle" ||
        field(music,"isVideo").as_bool(type=="external")) return out;
    auto title = detail::track_text(music,"title");
    if (title.empty()) return out;
    auto& track = out["music"];
    track["playing"] = playing;
    track["paused"] = paused;
    track["title"] = Value::make_str(std::move(title));
    track["artist"] = Value::make_str(detail::track_text(music,"artist"));
    track["source"] = Value::make_str(detail::provider(type));
    return out;
}
} // namespace openstation::tv_glance
