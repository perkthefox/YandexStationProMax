#pragma once
#include "net/yandex_iot.hpp"
#include "assistant/assistant_voices.hpp"
#include <cstdio>

namespace openstation::native_home {
using namespace yandex_iot_detail;

inline std::string trimmed(std::string s) {
    auto first=s.find_first_not_of(" \n\t\r");
    if (first==s.npos) return {};
    s.erase(0,first);
    s.erase(s.find_last_not_of(" \n\t\r.!")+1);
    return s;
}
inline std::string title(std::string s) {
    if (s.empty()) return s;
    if (s[0]>='a' && s[0]<='z') s[0]-=32;
    else if (s.size()>=2) {
        const auto c=static_cast<unsigned char>(s[0]), d=static_cast<unsigned char>(s[1]);
        if (c==0xd0 && d>=0xb0 && d<=0xbf) s[1]=char(d-32);
        if (c==0xd1 && d>=0x80 && d<=0x8f) { s[0]=char(0xd0); s[1]=char(d+32); }
        if (c==0xd1 && d==0x91) { s[0]=char(0xd0); s[1]=char(0x81); }
    }
    return s;
}
// A stable local key, not a Yandex device ID or a service credential.
inline std::string key(const char* type, const std::string& value) {
    uint64_t n=14695981039346656037ULL;
    for (unsigned char c : value) { n^=c; n*=1099511628211ULL; }
    char s[32];
    std::snprintf(s,sizeof(s),"n_%s_%016llx",type,static_cast<unsigned long long>(n));
    return s;
}
inline bool suffix(const std::string& s, const std::string& end) {
    return s.size()>=end.size() && s.compare(s.size()-end.size(),end.size(),end)==0;
}

struct Reading {
    std::string target, room;
    bool on=false;
};
inline bool parse_reading(std::string text, Reading& r) {
    text=trimmed(voices_detail::lower_ascii_ru(text));
    if (text.find_first_of("?!:;\"\\\r\n,") != text.npos || text.find(" не ")!=text.npos ||
        text.find(" или ")!=text.npos || text.find(" и ")!=text.npos) return false;
    bool matched=false;
    for (auto ending : {" включен"," включён"," включена"," включено"," включены",
                         " выключен"," выключён"," выключена"," выключено"," выключены"}) {
        if (!suffix(text,ending)) continue;
        r.on=std::string(ending).rfind(" включ",0)==0;
        text.resize(text.size()-std::string(ending).size());
        matched=true;
        break;
    }
    if (!matched) return false;
    const std::string prefix="осветительный прибор ";
    const bool named_light = text.rfind(prefix,0)==0;
    if (named_light) text.erase(0,prefix.size());
    const std::string socket_prefix="переключатель ";
    if (text.rfind(socket_prefix,0)==0) text.erase(0,socket_prefix.size());
    const auto at=text.rfind(" в "), on=text.rfind(" на ");
    const auto pos=at==text.npos ? on : on==text.npos ? at : std::max(at,on);
    r.target=trimmed(text);
    if (pos!=text.npos) {
        auto room=text.substr(pos+1);
        auto name=trimmed(text.substr(0,pos));
        if (room.size()<=80 && !name.empty()) {
            r.room=title(room);
            // Yandex sometimes repeats the room when it is part of the name.
            if (suffix(name," "+room) || name.rfind("выключатель ",0)==0 ||
                (named_light && name.find(' ')!=name.npos && on==text.npos))
                r.target=name;
        }
    }
    if (r.target.size()<3 || r.target.size()>180 || !plain(r.target)) return false;
    return true;
}


// The SDK can publish the list and telemetry, but this Max reports unknown
// device types and no writable endpoints. Only join an action to a unique,
// exact native name also observed in an independent power-state reply.
inline void merge_scheme(Value& out, const Value& scheme) {
    const auto& devices=field(scheme,"devices").arr_val;
    if (devices.empty()) return;
    auto all=Value::make_arr(), rooms=Value::make_arr();
    std::map<std::string,size_t> counts;
    auto canonical = [](const Value& item) { return voices_detail::lower_ascii_ru(trimmed(str_field(item,"name"))); };
    for (const auto& device : devices) ++counts[canonical(device)];
    std::set<std::string> seen;
    for (const auto& d : devices) {
        const auto id=str_field(d,"id");
        const auto name=canonical(d);
        if (!is_safe_id(id) || !plain(name) || !seen.insert(id).second) continue;
        auto item=Value::make_obj();
        const auto state=str_field(d,"state");
        const auto room=str_field(d,"room");
        const auto room_id=room.empty() ? "" : key("room",room);
        if (!room_id.empty() && !find(rooms,room_id)) {
            auto r=Value::make_obj();
            r["id"]=Value::make_str(room_id);
            r["name"]=Value::make_str(room);
            rooms.push(std::move(r));
        }
        item["type"]=Value::make_str("devices.types.other");
        item["readOnly"]=Value::make_bool(true);
        item["capabilities"]=Value::make_arr();
        if (counts[name]==1) {
            for (const auto& known : field(out,"devices").arr_val) {
                if (canonical(known)!=name || field(known,"readOnly").as_bool()) continue;
                item["type"]=field(known,"type");
                item["capabilities"]=field(known,"capabilities");
                item["readOnly"]=Value::make_bool(state=="offline");
                break;
            }
        }
        item["id"]=Value::make_str("sdk_"+id);
        item["name"]=field(d,"name");
        item["room"]=Value::make_str(room);
        item["roomId"]=Value::make_str(room_id);
        item["state"]=Value::make_str(state=="offline" || state=="online" ? state : "unknown");
        item["properties"]=Value::make_arr();
        for (const auto& prop : field(d,"properties").arr_val) {
            const auto instance=str_field(prop,"instance");
            if (!is_safe_id(instance) || !number(field(prop,"value"))) continue;
            auto p=Value::make_obj();
            p["type"]=Value::make_str("devices.properties.float");
            p["instance"]=Value::make_str(instance);
            p["value"]=field(prop,"value");
            copy_text(p,"unit",prop,"unit");
            item["properties"].push(std::move(p));
        }
        summarize(item);
        all.push(std::move(item));
    }
    if (all.arr_val.empty()) return;
    out["devices"]=std::move(all);
    out["rooms"]=std::move(rooms);
    out["inventory"]=Value::make_str("station");
}

inline YandexIotResult inventory(const Value& result) {
    auto out=Value::make_obj();
    out["ok"]=Value::make_bool(true);
    out["source"]=Value::make_str("native");
    for (auto section : {"rooms","devices","groups","scenarios"}) out[section]=Value::make_arr();
    std::set<std::string> seen;
    std::map<std::string,int> names;
    for (const std::string category : {"lights","climate","sockets","purifier"}) {
        const bool light=category=="lights";
        auto text=str_field(result,category.c_str());
        if (text.size()>8192) continue;
        size_t start=0;
        while (start<text.size()) {
            auto end=text.find(',',start);
            auto segment=text.substr(start,end-start);
            start=end==text.npos ? text.size() : end+1;
            Reading r;
            if (!parse_reading(segment,r)) continue;
            const auto id=key(category.c_str(),r.target+"\n"+r.room);
            ++names[r.target];
            if (!seen.insert(id).second) continue;
            Value item=Value::make_obj();
            item["id"]=Value::make_str(id);
            item["name"]=Value::make_str(title(r.target));
            item["room"]=Value::make_str(r.room);
            const auto room_id=r.room.empty() ? "" : key("room",r.room);
            item["roomId"]=Value::make_str(room_id);
            if (!room_id.empty() && !find(out["rooms"],room_id)) {
                auto room=Value::make_obj();
                room["id"]=Value::make_str(room_id);
                room["name"]=Value::make_str(r.room);
                out["rooms"].push(std::move(room));
            }
            item["type"]=Value::make_str(light ? "devices.types.light" : category=="sockets" ?
                "devices.types.socket" : category=="purifier" ? "devices.types.purifier" : "devices.types.thermostat.ac");
            item["state"]=Value::make_str("unknown");
            auto power=Value::make_obj();
            power["type"]=Value::make_str("devices.capabilities.on_off");
            power["instance"]=Value::make_str("on");
            power["value"]=Value::make_bool(r.on);
            item["capabilities"].push(std::move(power));
            item["properties"]=Value::make_arr();
            summarize(item);
            out["devices"].push(std::move(item));
        }
    }
    for (auto& d : out["devices"].arr_val) {
        const auto target=voices_detail::lower_ascii_ru(str_field(d,"name"));
        if (names[target]!=1 || target=="свет" || target=="лампочки" || target=="все" ||
            target=="освещение" || target=="весь свет" || target=="всё" ||
            target.find("все ")==0 || target.find("весь ")==0) {
            d["readOnly"]=Value::make_bool(true);
            d["supportsOnOff"]=Value::make_bool(false);
        }
    }
    merge_scheme(out,field(result,"scheme"));
    if (out["devices"].arr_val.empty())
        return error(502,"Станция не получила список света и климата. Проверь вход в Яндекс и обнови дом.");
    return {200,std::move(out)};
}

inline Value read_output(const std::string& output) {
    constexpr std::string_view prefix="HOME_RESULT=";
    const auto pos=output.find(prefix);
    Value data;
    if (pos!=output.npos && (pos==0 || output[pos-1]=='\n')) {
        const size_t start=pos+prefix.size();
        if (json::Parser::parse(output.substr(start,output.find('\n',start)-start),data) && data.is_obj()) return data;
    }
    return {};
}

class Bridge {
    std::mutex mu_;
    Value cached_;
    using Clock=std::chrono::steady_clock;
    Clock::time_point expires_{};
    template<class Invoke>
    YandexIotResult snapshot(Invoke& invoke, bool refresh) {
        if (!refresh && Clock::now()<expires_) return {200,cached_};
        auto request=Value::make_obj();
        request["kind"]=Value::make_str("list");
        auto data=invoke(request);
        if (!data.is_obj()) return error(503,"Штатная служба занята или недоступна. Повтори позже.");
        auto r=inventory(data);
        if (r.ok()) {
            cached_=r.body;
            expires_=Clock::now()+std::chrono::seconds(30);
        }
        return r;
    }
public:
    void clear() {
        std::lock_guard<std::mutex> guard(mu_);
        cached_={};
        expires_={};
    }
    template<class Invoke>
    YandexIotResult info(Invoke invoke, bool refresh) {
        std::lock_guard<std::mutex> guard(mu_);
        return snapshot(invoke,refresh);
    }
    // This is a one-off reading. Never add requests per device to inventory
    // or advertise a writable range based on a conversational reply.
    template<class Invoke>
    YandexIotResult read_parameter(Invoke invoke, const std::string& id, const std::string& instance) {
        std::lock_guard<std::mutex> guard(mu_);
        const bool brightness=instance=="brightness";
        if (!is_safe_id(id) || (!brightness && instance!="temperature"))
            return error(400,"Укажи устройство и параметр для чтения.");
        auto current=snapshot(invoke,false);
        if (!current.ok()) return current;
        const auto& devices=field(cached_,"devices");
        const auto* d=find(devices,id);
        if (!d || field(*d,"readOnly").as_bool() || !field(*d,"hasOn").as_bool() ||
            str_field(*d,"state")=="offline")
            return error(409,"Станция не подтвердила доступность устройства. Обнови список.");
        if (str_field(*d,"type")!=(brightness ? "devices.types.light" : "devices.types.thermostat.ac"))
            return error(400,"Для этого устройства такой параметр недоступен.");
        auto canonical=[](const Value& item) { return voices_detail::lower_ascii_ru(trimmed(str_field(item,"name"))); };
        const auto name=canonical(*d);
        if (!plain(name) || std::count_if(devices.arr_val.begin(),devices.arr_val.end(),
                [&](const Value& item){ return canonical(item)==name; })!=1)
            return error(409,"Не удалось однозначно определить устройство.");

        auto request=Value::make_obj();
        request["kind"]=Value::make_str(instance);
        request["target"]=Value::make_str(name);
        const auto reply=invoke(request);
        const auto& value=field(reply,"parameter");
        if (!number(value) || value.num_val>100.0 || value.num_val<(brightness ? 0.0 : -100.0))
            return error(502,"Станция не подтвердила одно значение запрошенного параметра.");
        auto out=Value::make_obj();
        out["ok"]=Value::make_bool(true);
        out["deviceId"]=Value::make_str(id);
        out["instance"]=Value::make_str(instance);
        out["value"]=value;
        out["unit"]=Value::make_str(brightness ? "unit.percent" : "unit.temperature.celsius");
        return {200,std::move(out)};
    }
    template<class Invoke>
    YandexIotResult act(Invoke invoke, const Value& action) {
        std::lock_guard<std::mutex> guard(mu_);
        if (action.get("scenarioId") || action.get("groupId") ||
            str_field(action,"type")!="devices.capabilities.on_off" || str_field(action,"instance")!="on" ||
            !field(action,"value").is_bool())
            return error(400,"Такое действие не доступно через текущий список станции.");
        std::set<std::string> ids;
        if (action.get("deviceIds")) {
            if (action.get("deviceId")) return error(400,"Уточни устройство.");
            for (const auto& id : field(action,"deviceIds").arr_val) ids.insert(id.as_str());
        } else ids.insert(str_field(action,"deviceId"));
        if (ids.empty() || ids.size()>32) return error(400,"Уточни устройства.");
        auto r=snapshot(invoke,false);
        if (!r.ok()) return r;
        for (const auto& id : ids) {
            const auto* d=find(field(cached_,"devices"),id);
            if (!d || field(*d,"readOnly").as_bool()) return error(409,"Цель изменилась или неоднозначна. Обнови список.");
        }
        const bool on=field(action,"value").as_bool();
        auto done=Value::make_arr(), failed=Value::make_arr();
        bool uncertain=false;
        for (auto& d : cached_["devices"].arr_val) {
            const auto id=str_field(d,"id");
            if (!ids.count(id)) continue;
            auto request=Value::make_obj();
            request["kind"]=Value::make_str(on?"on":"off");
            const auto name=voices_detail::lower_ascii_ru(str_field(d,"name"));
            request["target"]=Value::make_str(name);
            const auto answer=invoke(request);
            Reading state;
            const bool known=parse_reading(str_field(answer,"state"),state) && state.target==name;
            if (known) {
                d["on"]=Value::make_bool(state.on);
                d["capabilities"].arr_val.front()["value"]=d["on"];
            } else uncertain=true;
            (known && state.on==on ? done : failed).push(field(d,"id"));
        }
        if (uncertain) expires_={};
        const bool ok=failed.arr_val.empty();
        auto out=Value::make_obj();
        out["ok"]=Value::make_bool(ok);
        out["partial"]=Value::make_bool(!ok && !done.arr_val.empty());
        out["confirmed"]=std::move(done);
        out["unconfirmed"]=std::move(failed);
        if (!ok) out["error"]=Value::make_str("Станция не подтвердила состояние всех выбранных устройств. Не повторяй команду автоматически.");
        return {ok ? 200 : 409,std::move(out)};
    }
};
} // namespace openstation::native_home
