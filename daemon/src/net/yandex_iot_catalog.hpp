#pragma once

#include "utils/json_min.hpp"
#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <vector>

namespace openstation::yandex_iot_detail {
using json::Value;
inline const Value& field(const Value& o, const char* key) {
    static const Value empty;
    const auto* v = o.get(key);
    return v ? *v : empty;
}
inline std::string str_field(const Value& o, const char* key) {
    return field(o,key).as_str();
}
inline bool number(const Value& v) { return v.is_num() && std::isfinite(v.num_val); }
inline bool is_safe_id(const std::string& id) {
    if (id.empty() || id == "." || id == ".." || id.size() > 128) return false;
    for (unsigned char c : id)
        if (!(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') &&
            !(c >= '0' && c <= '9') && c != '-' && c != '_' && c != '.') return false;
    return true;
}
inline bool plain(const std::string& s) {
    return !s.empty() && s.size() <= 256 && std::none_of(s.begin(),s.end(),[](unsigned char c){ return c<32 || c==127; });
}
inline void copy_text(Value& dst, const char* key, const Value& src, const char* from) {
    const auto& v = field(src,from);
    if (v.is_str() && plain(v.str_val)) dst[key] = v;
}
inline void copy_value(Value& dst, const Value& src) {
    const auto& v = field(src,"value");
    if (v.is_bool() || number(v) || (v.is_str() && plain(v.str_val))) dst["value"] = v;
}
inline Value strings(const Value& items, const char* prop = nullptr) {
    auto out = Value::make_arr();
    for (const auto& item : items.arr_val) {
        const auto& v = prop ? field(item, prop) : item;
        if (v.is_str() && plain(v.str_val)) out.push(v);
    }
    return out;
}
inline const Value* find(const Value& entries, const std::string& id) {
    for (const auto& entry : entries.arr_val)
        if (str_field(entry,"id") == id) return &entry;
    return nullptr;
}

inline void range(Value& cap, const Value& limits) {
    const auto& lo = field(limits,"min");
    const auto& hi = field(limits,"max");
    if (number(lo) && number(hi) && lo.num_val <= hi.num_val) {
        cap["min"] = lo;
        cap["max"] = hi;
    }
    const auto& step = field(limits,"precision");
    if (number(step) && step.num_val > 0) cap["precision"] = step;
}

inline void capabilities(Value& out, const Value& raw) {
    for (const auto& c : raw.arr_val) {
        const auto type = str_field(c,"type");
        if (type.rfind("devices.capabilities.",0) != 0 || !plain(type)) continue;
        const auto& state = field(c,"state");
        const auto& params = field(c,"parameters");
        auto instance = str_field(params,"instance");
        if (instance.empty()) instance = str_field(state,"instance");
        if (type == "devices.capabilities.on_off") instance = "on";

        auto make = [&](const std::string& key) {
            auto cap = Value::make_obj();
            cap["type"] = Value::make_str(type);
            cap["instance"] = Value::make_str(key);
            if (str_field(state,"instance") == key) copy_value(cap,state);
            copy_text(cap,"unit",params,"unit");
            return cap;
        };
        // One color_setting can advertise several mutually exclusive modes.
        if (type == "devices.capabilities.color_setting") {
            if (str_field(params,"color_model") == "rgb" || instance == "rgb")
                out.push(make("rgb"));
            const auto& kelvin = field(params,"temperature_k");
            if (kelvin.is_obj() || instance == "temperature_k") {
                auto cap = make("temperature_k");
                range(cap,kelvin);
                out.push(std::move(cap));
            }
            const auto& scenes = field(field(params,"color_scene"),"scenes");
            if (!scenes.arr_val.empty()) {
                auto cap = make("scene");
                cap["modes"] = strings(scenes,"id");
                out.push(std::move(cap));
            }
            continue;
        }
        if (!plain(instance)) continue;
        auto cap = make(instance);
        if (type == "devices.capabilities.range") {
            range(cap,field(params,"range"));
            if (field(params,"random_access").is_bool())
                cap["randomAccess"] = field(params,"random_access");
        }
        if (type == "devices.capabilities.mode") cap["modes"] = strings(field(params,"modes"),"value");
        out.push(std::move(cap));
    }
}

inline const Value* capability(const Value& entry, const std::string& type, const std::string& instance) {
    for (const auto& cap : field(entry,"capabilities").arr_val) {
        if (str_field(cap,"type")==type && str_field(cap,"instance")==instance) return &cap;
    }
    return nullptr;
}

inline void summarize(Value& item) {
    const auto* power = capability(item,"devices.capabilities.on_off","on");
    const auto* bright = capability(item,"devices.capabilities.range","brightness");
    const auto* temp = capability(item,"devices.capabilities.range","temperature");
    item["supportsOnOff"] = Value::make_bool(power != nullptr);
    const bool known = power && field(*power,"value").is_bool();
    item["hasOn"] = Value::make_bool(known);
    if (known) item["on"] = field(*power,"value");
    item["supportsBrightness"] = Value::make_bool(bright != nullptr);
    if (bright && number(field(*bright,"value"))) item["brightness"] = field(*bright,"value");
    item["supportsTemp"] = Value::make_bool(temp != nullptr);
    if (temp) {
        if (number(field(*temp,"value"))) item["targetTemp"] = field(*temp,"value");
        if (number(field(*temp,"min"))) item["tempMin"] = field(*temp,"min");
        if (number(field(*temp,"max"))) item["tempMax"] = field(*temp,"max");
    }
}

inline void intersect_ranges(Value& group, const Value& devices) {
    for (auto& cap : group["capabilities"].arr_val) {
        if (str_field(cap,"type")!="devices.capabilities.range" || field(group,"deviceIds").arr_val.empty()) continue;
        double lo = field(cap,"min").as_double(-1e9), hi = field(cap,"max").as_double(1e9);
        bool complete = true;
        for (const auto& id : field(group,"deviceIds").arr_val) {
            const auto* d = find(devices,id.as_str());
            const auto* c = d ? capability(*d,str_field(cap,"type"),str_field(cap,"instance")) : nullptr;
            if (!c || !number(field(*c,"min")) || !number(field(*c,"max"))) { complete=false; break; }
            lo = std::max(lo, field(*c,"min").num_val);
            hi = std::min(hi, field(*c,"max").num_val);
        }
        if (complete && lo <= hi) {
            cap["min"] = Value::make_num(lo);
            cap["max"] = Value::make_num(hi);
        } else if (lo>hi) cap["randomAccess"] = Value::make_bool(false);
    }
}

inline Value normalize_user_info(const Value& raw) {
    auto out = Value::make_obj();
    out["ok"] = Value::make_bool(true);
    out["configured"] = Value::make_bool(true);
    // Project only UI and assistant fields. Never expose provider credentials,
    // service metadata or the original untrusted response.
    for (const std::string list : {"households","rooms","devices","groups","scenarios"}) {
        auto& entries = out[list];
        entries = Value::make_arr();
        for (const auto& d : field(raw,list.c_str()).arr_val) {
            const auto id = str_field(d,"id");
            if (!is_safe_id(id) || !plain(str_field(d,"name"))) continue;
            if (list == "scenarios" && !field(d,"is_active").as_bool(true)) continue;
            Value item = Value::make_obj();
            item["id"] = Value::make_str(id);
            item["name"] = field(d,"name");
            copy_text(item,"householdId",d,"household_id");
            if (const auto* h = find(field(out,"households"),str_field(d,"household_id")))
                item["household"] = field(*h,"name");
            if (list=="devices" || list=="groups") {
                auto room = str_field(d,"room");
                copy_text(item,"type",d,"type");
                item["aliases"] = strings(field(d,"aliases"));
                const auto availability = str_field(d,"state");
                item["state"] = Value::make_str(availability=="online" || availability=="offline" ? availability : "unknown");
                item["capabilities"] = Value::make_arr();
                capabilities(item["capabilities"],field(d,"capabilities"));
                item["properties"] = Value::make_arr();
                for (const auto& pr : field(d,"properties").arr_val) {
                    const auto& st = field(pr,"state");
                    const auto& params = field(pr,"parameters");
                    auto prop = Value::make_obj();
                    copy_text(prop,"type",pr,"type");
                    copy_text(prop,"instance",params,"instance");
                    copy_text(prop,"instance",st,"instance");
                    copy_text(prop,"unit",params,"unit");
                    copy_value(prop,st);
                    if (prop.get("instance")) item["properties"].push(std::move(prop));
                }
                if (list=="groups") {
                    item["deviceIds"] = strings(field(d,"devices"));
                    intersect_ranges(item,out["devices"]);
                    bool first = true;
                    for (const auto& did : item["deviceIds"].arr_val) {
                        auto* device = find(out["devices"],did.as_str());
                        if (!device || (!first && room != str_field(*device,"roomId"))) { room.clear(); break; }
                        room = str_field(*device,"roomId");
                        first = false;
                    }
                }
                item["roomId"] = Value::make_str(room);
                auto* r = find(out["rooms"],room);
                item["room"] = Value::make_str(r ? str_field(*r,"name") : "");
                summarize(item);
            }
            entries.push(std::move(item));
        }
    }
    return out;
}
} // namespace openstation::yandex_iot_detail
