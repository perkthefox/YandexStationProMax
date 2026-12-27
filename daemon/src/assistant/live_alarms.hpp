#pragma once

#include "assistant/native_alarm_change.hpp"
#include "assistant/native_alarm_sound.hpp"
#include "assistant/quick_commands.hpp"
#include "assistant/wake_recovery_policy.hpp"
#include "assistant/volume_command.hpp"
#include "utils/text.hpp"
#include <algorithm>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>

namespace openstation::live_v3 {

struct AlarmCommand {
    std::string tool;
    json::Value args;
};

namespace alarm_detail {
using json::Value;
using View = std::string_view;

inline bool one_of(View word, std::initializer_list<View> words) {
    return std::find(words.begin(), words.end(), word) != words.end();
}

// Keep the entire utterance, including numerals and clause boundaries. The
// acoustic tokenizer drops numbers, so use it only to identify the wake name.
inline std::string words(const std::string& raw, const std::string& names) {
    if (raw.empty() || raw.size()>768 || !utf8_is_valid(raw)) return {};
    std::string s;
    for (unsigned char c:ascii_and_ru_lower(raw)) {
        if (c<32 || c==127 || c=='?' || c=='"' || c=='\'' || c==';') return {};
        if (c==' ' && (s.empty() || s.back()==' ')) continue;
        s.push_back(static_cast<char>(c));
    }
    if (!s.empty() && s.back()==' ') s.pop_back();
    if (!s.empty() && (s.back()=='.' || s.back()=='!')) s.pop_back();
    if (s.empty()) return {};
    View phrase=s;
    const auto wake=recovery_wake_prefix(s,names);
    if (!wake.empty() && phrase.size()>wake.size() && phrase.substr(0,wake.size())==wake &&
        (phrase[wake.size()]==' ' || phrase[wake.size()]==',')) {
        phrase.remove_prefix(wake.size());
        take_prefix(phrase,",");
        take_prefix(phrase," ");
    }
    if (!take_prefix(phrase,"пожалуйста, ")) take_prefix(phrase,"пожалуйста ");
    if (!take_suffix(phrase,", пожалуйста")) take_suffix(phrase," пожалуйста");
    return std::string(phrase);
}

inline View token(View& s) {
    const auto at=s.find(' ');
    const auto first=s.substr(0,at);
    s.remove_prefix(at==View::npos ? s.size() : at+1);
    return first;
}

// No relative dates or repeat rules: the native backend accepts the next
// occurrence of a local HH:MM and cannot express a calendar-specific action.
inline std::string clock(View text, bool single) {
    if (text.empty()) return {};
    if (text=="полдень") return "12:00";
    if (text=="полночь") return "00:00";
    const bool am=single && take_suffix(text," утра");
    const bool pm=single && !am && take_suffix(text," вечера");
    int h=-1,m=0;
    if (text.find(':')!=View::npos) {
        auto t=std::string(text);
        if(t.size()==4 && t[1]==':') t.insert(t.begin(),'0');
        if(!native_alarms::valid_time(t)) return {};
        h=(t[0]-'0')*10+t[1]-'0';
        m=(t[3]-'0')*10+t[4]-'0';
    } else {
        const auto sep=text.find(" час");
        if (sep==View::npos && !am && !pm) return {};
        auto hour=text.substr(0,sep);
        if (hour.empty() || hour.front()=='-' || hour.front()=='+') return {};
        h=quick_duration_number(hour);
        if (!h && hour!="0" && hour!="00" && hour!="ноль") return {};
        if (sep!=View::npos) {
            text.remove_prefix(sep+1);
            if (!one_of(token(text),{"час","часа","часов"})) return {};
            if (!text.empty()) {
                auto i=text.rfind(' ');
                if (i==View::npos || !one_of(text.substr(i+1),{"минута","минуты","минут"})) return {};
                m=quick_duration_number(text.substr(0,i));
                if (m<=0 || m>=60) return {};
            }
        }
    }
    if (h<0 || h>23 || ((am||pm) && (h==0 || h>=12))) return {};
    if (pm) h+=12;
    return native_alarms::playing_clock(60*h+m);
}

inline Value times(View list) {
    auto out=Value::make_arr();
    for (int count=0; count<10; ++count) {
        if (count && !take_prefix(list,"на ")) take_prefix(list,"в ");
        // Some final transcripts omit commas between complete clock tokens.
        auto pos=std::min(list.find(','),list.find(" и "));
        const auto space=list.find(' ');
        const bool adjacent=space<pos && (space==4 || space==5) &&
            list[space-3]==':' && list.find(':',space+1)<pos;
        if(adjacent) pos=space;
        auto t=clock(list.substr(0,pos),!count && pos==View::npos);
        if (t.empty()) return {};
        if (std::none_of(out.arr_val.begin(),out.arr_val.end(),[&](const Value& v){return v.str_val==t;}))
            out.push(Value::make_str(t));
        if (pos==View::npos) return out;
        list.remove_prefix(pos);
        if (adjacent) list.remove_prefix(1);
        else if (take_prefix(list,",")) {
            take_prefix(list," ");
            take_prefix(list,"и ");
        } else take_prefix(list," и ");
    }
    return {};
}

inline std::optional<AlarmCommand> sound(View verb,View phrase) {
    auto args=Value::make_obj();
    if ((verb=="сбрось" && one_of(phrase,{"мелодию будильника","звук будильника"})) ||
        (one_of(verb,{"верни","восстанови","поставь","установи"}) &&
        one_of(phrase,{"стандартную мелодию будильника","стандартный звук будильника",
                       "мелодию будильника по умолчанию","звук будильника по умолчанию",
                       "стандартную мелодию на будильник"}))) {
        args["action"]=Value::make_str("reset");
    } else {
        if (!one_of(verb,{"поставь","установи","замени","поменяй","измени","смени"})) return {};
        if (!take_prefix(phrase,"мелодию будильника на ") &&
            !take_prefix(phrase,"звук будильника на ") &&
            !take_prefix(phrase,"на будильник ") && !take_suffix(phrase," на будильник")) return {};
        if (phrase=="«шум моря»") phrase="шум моря";
        if (phrase=="«пение птиц»") phrase="пение птиц";
        if (!one_of(phrase,{"шум моря","пение птиц"})) return {};
        args["action"]=Value::make_str("set");
        args["title"]=Value::make_str(std::string(phrase));
    }
    return AlarmCommand{native_alarm_sound::kName,std::move(args)};
}
} // namespace alarm_detail

// Call only on the settled final user transcript. No model-supplied argument
// or raw command is used. Empty means no write was authorized.
inline std::optional<AlarmCommand> alarm_command(const std::string& final, const std::string& names) {
    using namespace alarm_detail;
    const auto text=words(final,names);
    if (text.empty()) return {};
    View phrase=text;
    auto verb=token(phrase);
    if (take_suffix(verb,",")) {
        if (!take_prefix(phrase,"пожалуйста, ") && !take_prefix(phrase,"пожалуйста ")) return {};
    } else if (!take_prefix(phrase,"пожалуйста, ")) take_prefix(phrase,"пожалуйста ");
    take_prefix(phrase,"мне ");
    const bool create=one_of(verb,{"поставь","поставьте","установи","установите","заведи","заведите","создай","добавь"});
    const bool enable=one_of(verb,{"включи","включите","активируй"});
    const bool disable=one_of(verb,{"выключи","выключите","отключи","отключите","отмени","отмените"});
    const bool wake=verb=="разбуди" && take_prefix(phrase,"меня ");
    auto args=Value::make_obj();
    if (verb=="таймер" || ((create||enable||verb=="запусти") && take_prefix(phrase,"таймер "))) {
        take_prefix(phrase,"на ");
        const int seconds=quick_duration_seconds(phrase,86400);
        if (seconds<1) return {};
        args["action"]=Value::make_str("set");
        args["seconds"]=Value::make_int(seconds);
        args["mode"]=Value::make_str("alert");
        return AlarmCommand{"manage_timer",std::move(args)};
    }
    if (auto melody=sound(verb,phrase)) return melody;
    if (!create && !enable && !disable && !wake) return {};
    const std::string action=enable?"enable":disable?"disable":"create";
    args["action"]=Value::make_str(action);
    if ((enable||disable) && one_of(phrase,{"все будильники","все мои будильники","мои все будильники"})) {
        if(!native_alarms::explicit_all(normalize_volume_phrase(text),action)) return {};
        args["all"]=Value::make_bool(true);
    } else {
        if (!wake && !take_prefix(phrase,"будильник ") && !take_prefix(phrase,"будильники ") &&
            !take_prefix(phrase,"будильник, пожалуйста, ") && !take_prefix(phrase,"будильники, пожалуйста, ")) return {};
        if (!take_prefix(phrase,"на ") && !take_prefix(phrase,"в ")) return {};
        auto list=times(phrase);
        if (!list.is_arr() || list.arr_val.empty()) return {};
        args["times"]=std::move(list);
    }
    return AlarmCommand{native_alarms::name,std::move(args)};
}

// Preserve only the proof returned by the existing dispatcher. In particular,
// no alarm title, timer label, Android output or native schedule is exported.
inline json::Value alarm_receipt(const std::string& tool,const json::Value& raw) {
    using namespace alarm_detail;
    auto out=Value::make_obj();
    out["ok"]=Value::make_bool(false);
    out["status"]=Value::make_str("unconfirmed");
    out["error"]=Value::make_str("Изменение не подтверждено. Не повторяй запрос автоматически.");
    auto verified=[] {
        auto result=Value::make_obj();
        result["ok"]=Value::make_bool(true);
        result["status"]=Value::make_str("confirmed");
        return result;
    };
    auto field=[](const Value& v,const char* key)->const Value& {
        static const Value empty;
        const auto* p=v.get(key);
        return p ? *p : empty;
    };
    const auto& ok=field(raw,"ok");
    if (!ok.is_bool()) return out;
    if (tool==native_alarms::name) {
        const auto& op=field(raw,"action");
        const auto& done=field(raw,"confirmed");
        const auto& pending=field(raw,"unconfirmed");
        if (!op.is_str() || !one_of(op.str_val,{"create","disable","enable"}) ||
            !done.is_arr() || !pending.is_arr() || done.arr_val.size()>64 || pending.arr_val.size()>64 ||
            (done.arr_val.empty() && pending.arr_val.empty()) || ok.bool_val!=pending.arr_val.empty()) return out;
        for (const auto* group:{&done,&pending}) {
            for (const auto& t:group->arr_val) {
                if (!t.is_str() || !native_alarms::valid_time(t.str_val)) return out;
                if (group==&done && std::any_of(pending.arr_val.begin(),pending.arr_val.end(),
                    [&](const Value& p){return p.str_val==t.str_val;})) return out;
            }
        }
        if (ok.bool_val) out=verified();
        else if (!done.arr_val.empty()) {
            out["status"]=Value::make_str("partial");
            out["error"]=Value::make_str("Изменение подтверждено частично. Назови неподтверждённое время. Не повторяй команду.");
        }
        out["action"]=op;
        out["confirmed"]=done;
        out["unconfirmed"]=pending;
        return out;
    }
    if (!ok.bool_val) return out;
    if (tool==native_alarm_sound::kName) {
        const auto& confirmed=field(raw,"confirmed");
        const auto& scope=field(raw,"scope");
        if (!confirmed.is_bool() || !confirmed.bool_val || raw.get("volumePercent") ||
            !scope.is_str() || scope.str_val!="all_yandex_alarms_on_this_speaker") return out;
        out=verified();
        out["scope"]=scope;
        return out;
    }
    if (tool=="manage_timer") {
        const auto& id=field(raw,"id");
        const auto& sec=field(raw,"seconds");
        const auto& active=field(raw,"activeTimers");
        const auto n=sec.as_int();
        if (!id.is_num() || id.num_val<1 || id.num_val!=id.as_int() || !sec.is_num() ||
            n<1 || n>86400 || sec.num_val!=n || field(raw,"mode").as_str()!="alert" || !active.is_arr()) return out;
        int matches=0;
        for (const auto& timer:active.arr_val) {
            const auto& key=field(timer,"id");
            if (!key.is_num() || key.num_val!=id.num_val) continue;
            const auto& total=field(timer,"totalSec");
            const auto& left=field(timer,"remainingSec");
            if (++matches>1 || field(timer,"mode").as_str()!="alert" ||
                !total.is_num() || total.num_val!=n || !left.is_num() ||
                left.num_val<1 || left.num_val>n || left.num_val!=left.as_int()) return out;
        }
        if (matches!=1) return out;
        out=verified();
        out["seconds"]=sec;
        out["mode"]=Value::make_str("alert");
    }
    return out;
}

} // namespace openstation::live_v3
