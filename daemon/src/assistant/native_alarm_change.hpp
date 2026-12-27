#pragma once
#include "assistant/native_alarms.hpp"
#include "assistant/assistant_catalog.hpp"

namespace openstation::native_alarms {
using json::Value;
inline constexpr char name[] = "manage_native_alarms";
inline constexpr char instructions[] =
    "\nОбычные будильники этой колонки и приложения Яндекса веди через manage_native_alarms. "
    "Для «поставь на 10:15, 10:20 и 10:40» вызови один раз action=create с times=[\"10:15\",\"10:20\",\"10:40\"]. "
    "Это ближайшее наступление указанного времени по местным часам. "
    "Выключить или отменить — disable, снова включить — enable. "
    "Если имеется в виду конкретный будильник, сначала вызови manage_timer(action='list') и передай его время. "
    "Только явное «все будильники» разрешает all=true. Не предлагай приложение вместо доступного действия. "
    "Перед перечислением всегда заново вызови manage_timer(action='list'), назови активные, выключенные только по запросу. "
    "В weekdaysMon1 понедельник равен 1. При yandexScheduleAvailable=false сообщи, что штатный список недоступен. "
    "Не дублируй штатные записи локально. set_alarm оставь для явно локальных будильников, повторов и рассвета. "
    "Если часть действий не подтверждена, перечисли их и не повторяй запрос без разрешения. Подтверди результат кратко.\n";

inline Value declaration() {
    auto p = Value::make_obj();
    p["action"] = make_enum_prop("Create, turn off, or reactivate Yandex alarms", {"create","disable","enable"});
    p["times"] = make_prop("ARRAY","One to ten local times, all from one request, in HH:MM (24h).");
    p["times"]["items"] = make_prop("STRING","HH:MM");
    p["all"] = make_prop("BOOLEAN","Only to turn off or reactivate ALL alarms on explicit request. Omit times.");
    return make_func_decl(name,"Set one or several ordinary speaker alarms, enable or disable them in Yandex.",
                          std::move(p), {"action"}, false);
}

// Only the settled user turn may widen one change to an entire schedule.
inline bool explicit_all(const std::string& normalized, const std::string& action) {
    const std::string words = " " + normalized + " ";
    const auto has = [&](const char* phrase) { return words.find(phrase) != std::string::npos; };
    if (has(" не ") || has(" кроме ") || has(" только ") || has(" не все ") ||
        has(" except ") || has(" don't ") || has(" not ")) return false;
    if (has(" all alarms ") || has(" all my alarms ")) {
        if (action == "disable") return has(" disable ") || has(" turn off ") || has(" cancel ");
        if (action == "enable") return has(" enable ") || has(" turn on ");
        return false;
    }
    if (!has(" будильник") || !(has(" все ") || has(" всех "))) return false;
    if (action == "disable") return has(" выключи ") || has(" отключи ") || has(" отмени ") ||
        has(" выключить ") || has(" отключить ") || has(" выключите ") || has(" отключите ");
    if (action == "enable") return has(" включи ") || has(" включить ") || has(" включите ") ||
        has(" активируй ");
    return false;
}

inline bool valid_time(const std::string& t) {
    return t.size()==5 && t[2]==':' && t[0]>='0' && t[0]<='2' && t[1]>='0' &&
        t[1] <= (t[0]=='2' ? '3' : '9') && t[3]>='0' && t[3]<='5' && t[4]>='0' && t[4]<='9';
}
inline bool read_schedule(Value& out) {
    out = Value::make_arr();
    const auto now = std::time(nullptr);
    std::tm today{};
    return localtime_r(&now, &today) && append_file(out, today, path, true);
}

// A persisted CurrentlyPlaying flag is positive evidence when present.
inline int playing_minute(const Value& schedule) {
    int result = -1;
    for (const auto& entry : schedule.arr_val) {
        const auto* playing = entry.get("ringing");
        if (!playing || !playing->as_bool()) continue;
        const auto* clock = entry.get("time");
        if (result != -1 || !clock || !valid_time(clock->as_str())) return -1;
        const auto t = clock->as_str();
        result = ((t[0]-'0')*10 + t[1]-'0')*60 + (t[3]-'0')*10 + t[4]-'0';
    }
    return result;
}

inline std::string playing_clock(int minute) {
    if (minute < 0 || minute >= 1440) return {};
    char buf[6];
    std::snprintf(buf, sizeof buf, "%02d:%02d", minute/60, minute%60);
    return buf;
}

// On IO SDK 3.367.25 a one-shot alarm can remain enabled in alarms.dat
// without writing CurrentlyPlaying until it stops. Match only a new audio
// stream starting at the scheduled local time. Latch it through player loops.
inline int match_stream_start(const Value& schedule, const std::tm& now) {
    const int playing = playing_minute(schedule);
    if (playing >= 0) return playing;
    if (now.tm_sec > 10 || now.tm_sec < 0) return -1;
    const int minute = now.tm_hour * 60 + now.tm_min;
    const auto clock = playing_clock(minute);
    char today[16]{};
    if (!std::strftime(today, sizeof today, "%Y-%m-%d", &now)) return -1;
    int result = -1;
    for (const auto& entry : schedule.arr_val) {
        if (entry.get("ringing") && entry.get("ringing")->as_bool()) return -1;
        if (!entry.get("enabled") || !entry.get("enabled")->as_bool() ||
            !entry.get("time") || entry.get("time")->as_str() != clock) continue;
        bool due = false;
        if (const auto* dates = entry.get("dates"))
            for (const auto& d : dates->arr_val) due |= d.as_str() == today;
        if (const auto* days = entry.get("weekdaysMon1"))
            for (const auto& d : days->arr_val) due |= d.as_int() == (now.tm_wday == 0 ? 7 : now.tm_wday);
        if (!due) continue;
        if (result != -1) return -1;
        result = minute;
    }
    return result;
}

class RingMatch {
    bool active_ = false;
    int minute_ = -1;
public:
    int observe(bool stream, const Value& schedule, const std::tm& now) {
        if (!stream) minute_ = -1;
        else if (!active_) minute_ = match_stream_start(schedule, now);
        else if (minute_ < 0) minute_ = playing_minute(schedule);
        active_ = stream;
        return minute_;
    }
};

struct Change {
    std::string action, argument;
    std::vector<std::string> times;
    bool all = false;
    bool active() const { return action != "disable"; }

    bool prepare(const Value& args, const Value& before) {
        const auto* op = args.get("action");
        if (!op || !op->is_str() || !before.is_arr()) return false;
        action = op->as_str();
        if (action != "create" && action != "disable" && action != "enable") return false;
        const auto* every = args.get("all");
        if (every && !every->is_bool()) return false;
        all = every && every->as_bool();
        const auto* array = args.get("times");
        if (all) {
            if (action == "create" || (array && (!array->is_arr() || !array->arr_val.empty()))) return false;
            argument = "all";
            for (const auto& entry : before.arr_val)
                if (entry.get("enabled")->as_bool() != active()) times.push_back(entry.get("time")->as_str());
            return !times.empty();
        }
        if (!array || !array->is_arr() || array->arr_val.empty() || array->arr_val.size() > 10) return false;
        for (const auto& item : array->arr_val) {
            const auto time = item.as_str();
            if (!valid_time(time)) return false;
            if (std::find(times.begin(), times.end(), time) != times.end()) continue;
            int matches = 0;
            for (const auto& a : before.arr_val) {
                if (a.get("time")->as_str() != time) continue;
                if (action == "create" && a.get("enabled")->as_bool()) return false;
                if (a.get("enabled")->as_bool() != active()) ++matches;
            }
            if (action != "create" && matches != 1) return false;
            times.push_back(time);
            if (!argument.empty()) argument += ",";
            argument += time;
        }
        return !times.empty();
    }
    Value verify(const Value& after, bool accepted) const {
        auto done = Value::make_arr(), pending = Value::make_arr();
        for (const auto& time : times) {
            bool match = false, conflict = false;
            for (const auto& a : after.arr_val) {
                if (a.get("time")->as_str() != time) continue;
                if (a.get("enabled")->as_bool() == active()) match = true;
                else conflict = true;
            }
            (accepted && match && (!conflict || action=="create") ? done : pending).push(Value::make_str(time));
        }
        auto out = Value::make_obj();
        const bool ok = !times.empty() && pending.arr_val.empty();
        out["ok"] = Value::make_bool(ok);
        out["action"] = Value::make_str(action);
        out["confirmed"] = std::move(done);
        out["unconfirmed"] = std::move(pending);
        if (!ok) out["error"] = Value::make_str("Не всё подтверждено в штатном расписании. Не повторяй команду автоматически.");
        return out;
    }
};
} // namespace openstation::native_alarms
