#pragma once

#include "utils/json_min.hpp"
#include "utils/text.hpp"
#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>

namespace openstation::live_v3 {
using json::Value;

namespace catalogue {

inline const Value& get(const Value& v, const char* key) {
    static const Value missing;
    const auto* p = v.get(key);
    return p ? *p : missing;
}

inline bool integer(const Value& v,int lo,int hi) {
    return v.is_num() && v.num_val >= lo && v.num_val <= hi && v.num_val == std::floor(v.num_val);
}

// The city is a geocoding hint. Do not accept coordinates, URLs or options.
inline bool city(const std::string& s) {
    if (s.empty()) return true;
    if (s.size()>128 || !utf8_is_valid(s)) return false;
    bool letter=false;
    size_t chars=0;
    for (size_t i=0;i<s.size();++i) {
        if (++chars>64) return false;
        const unsigned char c=s[i];
        if ((c>='a'&&c<='z')||(c>='A'&&c<='Z')) letter=true;
        else if (c==0xd0 || c==0xd1) {
            const unsigned char t=s[++i]; // valid two-byte sequence
            if (c==0xd0 ? (t<0x90 && t!=0x81) : (t>0x8f && t!=0x91)) return false;
            letter=true;
        } else if (c!=' '&&c!='-'&&c!='\'') return false;
    }
    return letter;
}

struct Facade {
    const char *source, *name, *description;
    const char *source_action = nullptr;
};

inline constexpr Facade entries[] = {
    {"get_device_status","station_time","Узнать местное время, дату и часовой пояс станции."},
    {"get_weather","station_weather","Получить погоду и прогноз на 1–5 дней. Для города станции параметры можно опустить."},
    {"music_control","station_music","Узнать состояние проигрывателя и название текущего трека.","status"},
    {"manage_timer","manage_timer","Только чтение таймеров и будильников. При неполном расписании сообщи об этом.","list"},
    {"manage_apps","manage_apps","Только список названий установленных приложений.","list"},
};

inline bool present(const Value& declarations,const Facade& f) {
    const Value* match=nullptr;
    for (const auto& decl: declarations.arr_val) {
        if (get(decl,"name").str_val!=f.source) continue;
        if (match) return false; // ambiguous plugin collision
        match=&decl;
    }
    if (!match || get(*match,"type").str_val!="function") return false;
    const auto& schema=get(*match,"parameters");
    const auto& props=get(schema,"properties");
    if (get(schema,"type").str_val!="object" || !props.is_obj()) return false;
    if (f.source_action) {
        const auto& choices=get(get(props,"action"),"enum").arr_val;
        return std::any_of(choices.begin(),choices.end(),[&](const Value& v){
            return v.is_str() && v.str_val==f.source_action;
        });
    }
    if (std::string_view(f.name)=="station_weather")
        return get(get(props,"city"),"type").str_val=="string" && get(get(props,"days"),"type").str_val=="integer";
    return true;
}

inline Value schema(const std::string& name) {
    auto out=Value::make_obj();
    out["type"]=Value::make_str("object");
    out["additionalProperties"]=Value::make_bool(false);
    auto& p=out["properties"];
    p=Value::make_obj();
    if (name=="manage_timer" || name=="manage_apps") {
        p["action"]["type"]=Value::make_str("string");
        p["action"]["enum"].push(Value::make_str("list"));
        out["required"].push(Value::make_str("action"));
    } else if (name=="station_weather") {
        p["city"]["type"]=Value::make_str("string");
        p["city"]["maxLength"]=Value::make_int(64);
        p["city"]["description"]=Value::make_str("Название города на русском или английском.");
        p["days"]["type"]=Value::make_str("integer");
        p["days"]["minimum"]=Value::make_int(1);
        p["days"]["maximum"]=Value::make_int(5);
    }
    return out;
}

inline bool visible(const std::string& s, size_t limit=128) {
    if (s.empty() || s.size()>limit || !utf8_is_valid(s) || s.find_first_not_of(' ')==s.npos ||
        s.find_first_of("/\\@=?<>")!=s.npos) return false;
    for (unsigned char c:s) if (c<32 || c==127) return false;
    const auto t=ascii_and_ru_lower(s);
    for (auto block: {"bearer ","oauth ","token:","sk-","ek_","y0_","y0-","y0a","www."})
        if (t.find(block)!=t.npos) return false;
    return true;
}
inline int decimal(std::string_view s) {
    if (s.empty()||s.size()>4) return -1;
    int n=0;
    for(char c:s) {
        if (c<'0'||c>'9') return -1;
        n=n*10+c-'0';
    }
    return n;
}
inline bool date(std::string_view s) {
    if(s.size()!=10 || s[4]!='-' || s[7]!='-') return false;
    int y=decimal(s.substr(0,4)),m=decimal(s.substr(5,2)),d=decimal(s.substr(8,2));
    constexpr int lengths[]={0,31,28,31,30,31,30,31,31,30,31,30,31};
    return y>=1970 && m>=1 && m<=12 && d>=1 &&
        d<=lengths[m]+(m==2 && y%4==0 && (y%100!=0 || y%400==0));
}
inline bool clock(std::string_view s) {
    if(s.size()!=5 || s[2]!=':') return false;
    int h=decimal(s.substr(0,2)),m=decimal(s.substr(3));
    return h>=0 && h<24 && m>=0 && m<60;
}
inline bool zone(const std::string& s) {
    return !s.empty() && s.size()<=64 && s.front()!='/' &&
        s.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_+/-:")==s.npos;
}
inline bool schedule(const Value& in, Value& out) {
    const auto& timers=get(in,"timers");
    const auto& alarms=get(in,"alarms");
    if (!timers.is_arr() || !alarms.is_arr() || timers.arr_val.size()>64 || alarms.arr_val.size()>64) return false;
    const auto& available=get(in,"yandexScheduleAvailable");
    const bool complete=available.is_bool()&&available.bool_val;
    out["yandexScheduleAvailable"]=Value::make_bool(complete);
    if (!complete) out["warning"]=Value::make_str("Видно только локальное расписание. Наличие будильников Яндекса неизвестно.");
    out["timers"]=Value::make_arr();
    for (const auto& t:timers.arr_val) {
        const auto& mode=get(t,"mode").str_val;
        const auto& left=get(t,"remainingSec");
        if (!integer(left,0,86400) || (mode!="alert"&&mode!="sleep"&&mode!="stop_music"&&mode!="plugin_action")) return false;
        Value item=Value::make_obj();
        item["mode"]=Value::make_str(mode);
        item["remainingSec"]=left;
        out["timers"].push(std::move(item));
    }
    out["alarms"]=Value::make_arr();
    for (const auto& a:alarms.arr_val) {
        const auto& src=get(a,"source").str_val;
        const auto& time=get(a,"time").str_val;
        const auto& enabled=get(a,"enabled");
        if (!enabled.is_bool()||!clock(time)||(src!="yandex"&&src!="openstation"&&!src.empty())) return false;
        if (src=="yandex"&&!complete) continue;
        Value item=Value::make_obj();
        item["source"]=Value::make_str(src=="yandex"?"yandex":"openstation");
        item["enabled"]=enabled;
        item["time"]=Value::make_str(time);
        if (get(a,"ringing").is_bool()) item["ringing"]=get(a,"ringing");
        const auto& tz=get(a,"timezone").str_val;
        if(zone(tz)) item["timezone"]=Value::make_str(tz);
        if (src=="yandex") {
            for (auto k:{"weekdaysMon1","dates"}) {
                const auto* values=a.get(k);
                if (!values) continue;
                if (!values->is_arr() || values->arr_val.size()>32) return false;
                for (const auto& v:values->arr_val) {
                    if (k==std::string_view("dates") ? !date(v.str_val) : !integer(v,1,7)) return false;
                    item[k].push(v);
                }
            }
        } else if(const auto* days=a.get("days")) {
            if (!days->is_arr()||days->arr_val.size()!=7) return false;
            for (size_t i=0;i<7;++i) {
                if(!days->arr_val[i].is_bool()) return false;
                if(days->arr_val[i].bool_val) item["weekdaysMon1"].push(Value::make_int(i+1));
            }
            if (!item.get("weekdaysMon1")) item["oneShot"]=Value::make_bool(true);
        }
        out["alarms"].push(std::move(item));
    }
    return true;
}

} // namespace catalogue

// Preserve upstream filtering but never expose its open-ended parameter
// schemas, provider-specific descriptions or plugin metadata to Live.
inline json::Value tools(const json::Value& declarations) {
    auto out=Value::make_arr();
    if (!declarations.is_arr()) return out;
    for (const auto& f : catalogue::entries) {
        if (!catalogue::present(declarations,f)) continue;
        Value item=Value::make_obj();
        item["name"]=Value::make_str(f.name);
        item["description"]=Value::make_str(f.description);
        item["inputSchema"]=catalogue::schema(f.name);
        out.push(std::move(item));
    }
    return out;
}

// Also check membership in this session's advertised catalogue. Dispatch
// the same parsed object checked here, never a re-parsed or amended payload.
inline bool allowed(const std::string& name, const json::Value& args) {
    if (!args.is_obj()) return false;
    if (name=="station_time" || name=="station_music") return args.obj_val.empty();
    if (name=="manage_timer" || name=="manage_apps") {
        const auto& action=catalogue::get(args,"action");
        return args.obj_val.size()==1 && action.is_str() && action.str_val=="list";
    }
    if (name!="station_weather") return false;
    for (const auto& [key,v] : args.obj_val) {
        if (key=="days" && catalogue::integer(v,1,5)) continue;
        if (key=="city" && v.is_str() && catalogue::city(v.str_val)) continue;
        return false;
    }
    return true;
}

namespace catalogue {
inline bool weather(const Value& v,Value& out) {
    const auto& current=get(v,"current");
    const auto& temp=get(current,"tempNum");
    if (!temp.is_num() || !(temp.num_val>=-100 && temp.num_val<=75)) return false;
    const auto& location=get(v,"city").str_val;
    if (!location.empty() && city(location)) out["city"]=Value::make_str(location);
    auto& safe=out["current"];
    safe["tempNum"]=temp;
    auto condition=[](Value& dst,const Value& src,const char* key){
        const auto& s=get(src,key).str_val;
        if (visible(s)) dst[key]=Value::make_str(s);
    };
    condition(safe,current,"condition");
    const auto& feels=get(current,"feelsLikeNum");
    if (feels.is_num() && feels.num_val>=-120 && feels.num_val<=90) safe["feelsLikeNum"]=feels;
    const auto& wind=get(current,"windMs");
    if (wind.is_num() && wind.num_val>=0 && wind.num_val<=150) safe["windMs"]=wind;
    const auto& humidity=get(current,"humidityPct");
    if (integer(humidity,0,100)) safe["humidityPct"]=humidity;
    else if (const auto n=decimal(humidity.str_val); n>=0 && n<=100)
        safe["humidityPct"]=Value::make_int(n);
    auto degrees=[](const Value& x) {
        if (x.is_num()) return integer(x,-100,75);
        auto s=std::string_view(x.str_val);
        const bool minus=!s.empty() && s.front()=='-';
        if (minus) s.remove_prefix(1);
        const int n=decimal(s);
        return n>=0 && n<=(minus?100:75);
    };
    for (const auto& day:get(v,"forecast").arr_val) {
        if (get(out,"forecast").arr_val.size()>=5) break;
        if (!date(get(day,"date").str_val) || !degrees(get(day,"minC")) || !degrees(get(day,"maxC"))) continue;
        auto item=Value::make_obj();
        for (auto k:{"date","minC","maxC"}) item[k]=get(day,k);
        condition(item,day,"dayCondition");
        out["forecast"].push(std::move(item));
    }
    return true;
}

inline bool music(const Value& v,Value& out) {
    const auto& playing=get(v,"playing");
    const auto& paused=get(v,"paused");
    const auto& buffering=get(v,"buffering");
    const auto& video=get(v,"isVideo");
    if (!playing.is_bool() || !paused.is_bool() || (playing.bool_val && paused.bool_val) ||
        (v.get("buffering") && !buffering.is_bool()) ||
        (v.get("isVideo") && (!video.is_bool() || video.bool_val))) return false;
    out["playing"]=playing;
    out["paused"]=paused;
    if (buffering.is_bool()) out["buffering"]=buffering;
    if ((!playing.bool_val && !paused.bool_val) || buffering.bool_val ||
        (get(v,"sourceType").str_val=="external" && !video.is_bool())) return true;
    for (auto k:{"title","artist"}) {
        const auto& s=get(v,k).str_val;
        if (!visible(s,192)) continue;
        bool private_value=false;
        for (auto secret:{"userLogin","trackId","streamUrl","permalinkUrl","coverUrl","externalPackage","sourceLabel"})
            if (s==get(v,secret).str_val) private_value=true;
        if (!private_value) out[k]=Value::make_str(s);
    }
    return true;
}

inline bool apps(const Value& v,Value& out) {
    const auto& rows=get(v,"apps");
    if (!rows.is_arr()) return false;
    auto& labels=out["apps"];
    labels=Value::make_arr();
    for(const auto& row:rows.arr_val) {
        const auto& s=get(row,"label").str_val;
        if (labels.arr_val.size()>=64) {out["partial"]=Value::make_bool(true);break;}
        if (!visible(s,96) || s==get(row,"package").str_val) {
            out["partial"]=Value::make_bool(true);
            continue;
        }
        labels.push(Value::make_str(s));
    }
    return rows.arr_val.empty() || !labels.arr_val.empty();
}
} // namespace catalogue

// Reconstruct from explicit scalar fields. Never forward a raw tool reply,
// labels on alarms, login metadata, URLs or provider errors to the model.
inline json::Value result(const std::string& name,const json::Value& v) {
    using catalogue::get;
    auto failure=[] {
        auto error=Value::make_obj();
        error["ok"]=Value::make_bool(false);
        error["error"]=Value::make_str("Не удалось получить достоверные данные станции.");
        return error;
    };
    const auto& ok=get(v,"ok");
    if (!v.is_obj() || (v.get("ok") && (!ok.is_bool() || !ok.bool_val))) return failure();
    auto out=Value::make_obj();
    out["ok"]=Value::make_bool(true);
    if (name=="station_time") {
        const auto time=std::string_view(get(v,"localTime").str_val);
        const auto& tz=get(v,"timezone").str_val;
        if (time.size()!=19 || time[10]!=' ' || time[16]!=':' || !catalogue::date(time.substr(0,10)) ||
            !catalogue::clock(time.substr(11,5)) || catalogue::decimal(time.substr(17))<0 ||
            catalogue::decimal(time.substr(17))>59 || !catalogue::zone(tz)) return failure();
        out["localTime"]=get(v,"localTime");
        out["timezone"]=get(v,"timezone");
    } else if (name=="station_music") {
        if (!catalogue::music(v,out)) return failure();
    } else if (!ok.is_bool()) return failure();
    else if (name=="station_weather") {
        if (!catalogue::weather(v,out)) return failure();
    } else if (name=="manage_apps") {
        if (!catalogue::apps(v,out)) return failure();
    } else if (name=="manage_timer") {
        if (!catalogue::schedule(v,out)) return failure();
    } else return failure();
    return out.dump(-1).size()<=16*1024 ? out : failure();
}

} // namespace openstation::live_v3
