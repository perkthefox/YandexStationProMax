#pragma once

#include "config.hpp"
#include "net/http_client.hpp"
#include "net/yandex_iot_catalog.hpp"
#include <chrono>
#include <mutex>
#include <set>

namespace openstation {
struct YandexIotResult {
    int http_status = 200;
    json::Value body;
    bool ok() const { return body.get("ok") && body.get("ok")->as_bool(); }
};

namespace yandex_iot_detail {
inline YandexIotResult error(int status, const char* message) {
    auto out = Value::make_obj();
    out["ok"] = Value::make_bool(false);
    out["error"] = Value::make_str(message);
    return {status, std::move(out)};
}
inline bool valid_token(const std::string& token) {
    return !token.empty() && token.size() <= 2048 &&
        std::all_of(token.begin(),token.end(),[](unsigned char c){ return c>32 && c<127; });
}
inline YandexIotResult disconnected() {
    auto r = error(400,"Дом Яндекса не подключён. Подключи его в настройках панели станции.");
    r.body["configured"] = Value::make_bool(false);
    return r;
}

// There is no generic API proxy here. Only the paths below, TLS and no
// redirects. Never echo requests, raw server errors or credentials to clients.
template<class Http>
YandexIotResult request(const YandexIotConfig& cfg, Http& http, const std::string& path, bool write,
                        const Value& payload, const std::atomic<bool>* abort) {
    if (!cfg.enabled || !valid_token(cfg.token)) return disconnected();
    if (abort && abort->load()) return error(409,"Команда отменена.");
    HttpClientRequest req;
    req.method = write ? "POST" : "GET";
    req.url = "https://api.iot.yandex.net/v1.0/" + path;
    req.headers["Authorization"] = "Bearer " + cfg.token;
    req.headers["Accept"] = "application/json";
    if (payload.is_obj()) {
        req.headers["Content-Type"] = "application/json";
        req.body = payload.dump(-1);
    }
    req.timeout_ms = write ? 5000 : 4500;
    req.max_redirects = 0;
    req.max_body_bytes = 2 * 1024 * 1024;
    req.verify_tls = true;
    req.abort_req = abort;
    const auto resp = http(req);
    if (resp.status_code == 401) return error(401,"Истёк или недействителен токен Яндекса. Подключи дом заново.");
    if (resp.status_code == 403) return error(403,write ? "Нет разрешения iot:control для управления домом." :
                                                          "Нет разрешения iot:view для просмотра дома.");
    if (resp.status_code == 429) return error(429,"Яндекс временно ограничил запросы. Подожди немного.");
    if (!resp.ok || resp.truncated || resp.status_code != 200)
        return error(502,write ? "Яндекс не подтвердил действие. Проверь состояние перед повтором." :
                                 "Не удалось получить данные дома от Яндекса.");
    Value data;
    if (!json::Parser::parse(resp.body,data) || str_field(data,"status")!="ok")
        return error(502,"Яндекс вернул ошибку или неполный ответ.");
    return {200,std::move(data)};
}

inline YandexIotResult validate(const Value& device, const std::string& type, const std::string& instance,
                                const Value& value) {
    if (str_field(device,"state")=="offline") return error(409,"Устройство не в сети.");
    const auto* cap = capability(device,type,instance);
    if (!cap) return error(400,"Устройство не поддерживает запрошенное действие.");
    bool valid = false;
    if (type=="devices.capabilities.on_off" || type=="devices.capabilities.toggle") {
        valid = value.is_bool();
    } else if (type=="devices.capabilities.range" ||
               (type=="devices.capabilities.color_setting" && instance=="temperature_k")) {
        if (!field(*cap,"randomAccess").as_bool(true))
            return error(400,"Для этого устройства нельзя задать абсолютное значение.");
        const bool brightness = instance=="brightness";
        if (!brightness && (!number(field(*cap,"min")) || !number(field(*cap,"max"))))
            return error(400,"Яндекс не сообщил допустимый диапазон.");
        const auto min = field(*cap,"min").as_double(1);
        const auto max = field(*cap,"max").as_double(100);
        const auto step = field(*cap,"precision").as_double(0);
        const double n = value.as_double();
        valid = number(value) && n>=min && n<=max && (!brightness || (n>=1 && n<=100));
        if (valid && step>0) {
            const double steps = (n-min)/step;
            valid = std::isfinite(steps) && std::abs(std::round(steps)-steps)<1e-6;
        }
    } else if (type=="devices.capabilities.color_setting" && instance=="rgb") {
        valid = number(value) && value.as_int()==value.num_val && value.num_val>=0 && value.num_val<=0xffffff;
    } else if (type=="devices.capabilities.mode" ||
               (type=="devices.capabilities.color_setting" && instance=="scene")) {
        for (const auto& mode : field(*cap,"modes").arr_val)
            if (value.is_str() && value.str_val==mode.as_str()) valid=true;
    }
    if (!valid) return error(400,"Проверь значение, шаг и доступные режимы устройства.");
    return {};
}

// A 200 only acknowledges the envelope. Each requested member must return
// its own DONE for the right capability and instance. Do not retry writes.
inline YandexIotResult verify(const Value& reply, const std::set<std::string>& expected,
                              const std::string& type, const std::string& instance) {
    auto done=Value::make_arr(), failed=Value::make_arr();
    const auto& devices = field(reply,"devices");
    for (const auto& id : expected) {
        const auto* d = find(devices,id);
        int matched=0;
        bool ok=false;
        if (d) for (const auto& cap : field(*d,"capabilities").arr_val) {
            const auto& state = field(cap,"state");
            if (str_field(cap,"type")!=type || str_field(state,"instance")!=instance) continue;
            ++matched;
            ok = str_field(field(state,"action_result"),"status") == "DONE";
        }
        (matched==1 && ok ? done : failed).push(Value::make_str(id));
    }
    const bool success = !expected.empty() && failed.arr_val.empty() && devices.arr_val.size()==expected.size();
    auto out=Value::make_obj();
    out["ok"]=Value::make_bool(success);
    out["partial"]=Value::make_bool(!success && !done.arr_val.empty());
    out["confirmed"]=std::move(done);
    out["unconfirmed"]=std::move(failed);
    if (!success) out["error"]=Value::make_str(out["partial"].as_bool() ?
        "Часть устройств не подтвердила команду. Проверь их состояние." :
        "Устройства не подтвердили команду. Проверь их состояние.");
    return {success ? 200 : 409,std::move(out)};
}

template<class Http>
YandexIotResult dispatch(const YandexIotConfig& cfg, Http& http, const Value& inventory,
                        const Value& action, const std::atomic<bool>* abort) {
    const auto device=str_field(action,"deviceId"), group=str_field(action,"groupId"),
               scenario=str_field(action,"scenarioId");
    const auto& many = field(action,"deviceIds");
    const int targets = int(!device.empty())+int(!group.empty())+int(!scenario.empty())+int(action.get("deviceIds")!=nullptr);
    if (targets!=1) return error(400,"Укажи одно устройство, список, группу или сценарий.");
    if (!scenario.empty()) {
        if (!is_safe_id(scenario) || !find(field(inventory,"scenarios"),scenario) ||
            action.get("type") || action.get("instance") || action.get("value"))
            return error(400,"Активный сценарий не найден или переданы лишние параметры.");
        auto r=request(cfg,http,"scenarios/"+scenario+"/actions",true,{},abort);
        if (r.http_status!=200) return r;
        auto out=Value::make_obj();
        out["ok"]=Value::make_bool(true);
        out["started"]=Value::make_bool(true);
        return {200,std::move(out)};
    }
    const auto type=str_field(action,"type"), instance=str_field(action,"instance");
    const auto& value=field(action,"value");
    Value state=Value::make_obj();
    state["instance"]=Value::make_str(instance);
    state["value"]=value;
    Value op=Value::make_obj();
    op["type"]=Value::make_str(type);
    op["state"]=std::move(state);
    auto payload=Value::make_obj();
    std::set<std::string> ids;
    std::string path="devices/actions";
    if (!group.empty()) {
        const auto* item=find(field(inventory,"groups"),group);
        if (!item || !is_safe_id(group)) return error(400,"Группа не найдена.");
        auto valid=validate(*item,type,instance,value);
        if (valid.http_status!=200) return valid;
        for (const auto& id : field(*item,"deviceIds").arr_val) {
            if (!is_safe_id(id.as_str())) return error(400,"Не удалось проверить состав группы.");
            ids.insert(id.as_str());
        }
        if (ids.empty()) return error(400,"В группе нет устройств.");
        path="groups/"+group+"/actions";
        payload["actions"].push(op);
    } else {
        if (!device.empty()) ids.insert(device);
        else {
            if (!many.is_arr() || many.arr_val.empty() || many.arr_val.size()>32)
                return error(400,"Передай от одного до 32 устройств.");
            for (const auto& id : many.arr_val) ids.insert(id.as_str());
        }
        for (const auto& id : ids) {
            const auto* d=find(field(inventory,"devices"),id);
            if (!d || !is_safe_id(id)) return error(400,"Устройство не найдено в доме.");
            auto valid=validate(*d,type,instance,value);
            if (valid.http_status!=200) return valid;
            auto item=Value::make_obj();
            item["id"]=Value::make_str(id);
            item["actions"].push(op);
            payload["devices"].push(std::move(item));
        }
    }
    auto r=request(cfg,http,path,true,payload,abort);
    if (r.http_status!=200) return r;
    return verify(r.body,ids,type,instance);
}
} // namespace yandex_iot_detail

template<class Http>
YandexIotResult yandex_iot_fetch_info_with(const YandexIotConfig& cfg, Http http, const std::atomic<bool>* abort=nullptr) {
    using namespace yandex_iot_detail;
    auto r=request(cfg,http,"user/info",false,{},abort);
    if (r.http_status!=200) return r;
    if (!field(r.body,"devices").is_arr() || !field(r.body,"rooms").is_arr() ||
        !field(r.body,"groups").is_arr() || !field(r.body,"scenarios").is_arr())
        return error(502,"Ответ Яндекса не содержит полного списка устройств.");
    return {200,normalize_user_info(r.body)};
}

// One short-lived inventory per account shared by HOME, web UI and Realtime.
// Serialize mutations, invalidate even after an uncertain result and never
// hold the daemon configuration lock while waiting for the cloud.
class YandexIotBridge {
    using Clock=std::chrono::steady_clock;
    std::mutex mu_;
    std::string token_;
    json::Value cache_;
    Clock::time_point until_{};

    template<class Http>
    YandexIotResult read(const YandexIotConfig& cfg, Http& http, const std::atomic<bool>* abort, bool refresh) {
        if (!cfg.enabled || cfg.token.empty()) return yandex_iot_detail::disconnected();
        if (!refresh && token_==cfg.token && Clock::now()<until_) return {200,cache_};
        until_={};
        auto r=yandex_iot_fetch_info_with(cfg,http,abort);
        if (r.ok()) {
            token_=cfg.token;
            cache_=r.body;
            until_=Clock::now()+std::chrono::seconds(12);
        }
        return r;
    }
public:
    void clear() {
        std::lock_guard<std::mutex> guard(mu_);
        token_.clear();
        cache_={};
        until_={};
    }
    template<class Http>
    YandexIotResult info(const YandexIotConfig& cfg, Http http, const std::atomic<bool>* abort, bool refresh=false) {
        std::lock_guard<std::mutex> guard(mu_);
        return read(cfg,http,abort,refresh);
    }
    template<class Http>
    YandexIotResult act(const YandexIotConfig& cfg, Http http, const json::Value& action, const std::atomic<bool>* abort) {
        std::lock_guard<std::mutex> guard(mu_);
        auto inventory=read(cfg,http,abort,false);
        if (!inventory.ok()) return inventory;
        auto r=yandex_iot_detail::dispatch(cfg,http,inventory.body,action,abort);
        until_={};
        return r;
    }
};
} // namespace openstation
