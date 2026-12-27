#include "assistant/native_home.hpp"
#include "assistant/iot_voice.hpp"
#include <cassert>

using namespace openstation;
using namespace openstation::yandex_iot_detail;

static Value json_value(const char* body) {
    Value value;
    assert(json::Parser::parse(body,value));
    return value;
}

int main() {
    YandexIotConfig cfg;
    cfg.enabled=true;
    cfg.token="test-only";
    int calls=0;
    auto input=json_value(R"({
        "status":"ok","households":[{"id":"h","name":"Дом"}],
        "rooms":[{"id":"r","name":"Комната","household_id":"h"}],
        "devices":[
            {"id":"a","room":"r","name":"Бра","type":"devices.types.light","state":"online",
             "external_id":"secret-field","aliases":["Лампа"],"capabilities":[
                {"type":"devices.capabilities.on_off","state":{"instance":"on","value":false}},
                {"type":"devices.capabilities.range","parameters":{"instance":"brightness","range":{"min":1,"max":100,"precision":1}}},
                {"type":"devices.capabilities.color_setting","parameters":{"color_model":"rgb","temperature_k":{"min":2000,"max":4200}}}],
             "properties":[{"type":"devices.properties.float","state":{"instance":"temperature","value":23.5},"parameters":{"unit":"unit.temperature.celsius"}}]},
            {"id":"b","name":"Торшер","room":"r","capabilities":[{"type":"devices.capabilities.on_off","state":null}]},
            {"id":"c","name":"Климат","capabilities":[
                {"type":"devices.capabilities.range","parameters":{"instance":"temperature","range":{"min":16,"max":30,"precision":0.5}}},
                {"type":"devices.capabilities.mode","parameters":{"instance":"thermostat","modes":[{"value":"cool"}]}}]}
        ],
        "groups":[{"id":"g","name":"Свет","devices":["a","b"],"capabilities":[{"type":"devices.capabilities.on_off","state":null}]}],
        "scenarios":[{"id":"s","name":"Вечер","is_active":true},{"id":"no","name":"Утро","is_active":false}]
    })");
    auto device_reply=json_value(R"({"status":"ok","devices":[{"id":"a","capabilities":[{"type":"devices.capabilities.on_off",
        "state":{"instance":"on","action_result":{"status":"DONE"}}}]}]})");
    std::string last;
    int writes=0;
    auto mock=[&](const HttpClientRequest& req) {
        ++calls;
        assert(req.verify_tls && req.max_redirects==0);
        assert(req.headers.at("Authorization")=="Bearer test-only");
        HttpClientResponse resp;
        resp.status_code=200; resp.ok=true;
        if (req.method=="GET") resp.body=input.dump(-1);
        else {
            ++writes;
            last=req.url;
            assert(req.method=="POST");
            if (last.find("/groups/")!=std::string::npos) {
                auto p=json_value(req.body.c_str());
                assert(p.get("actions") && !p.get("devices"));
            }
            resp.body=device_reply.dump(-1);
        }
        return resp;
    };
    YandexIotBridge bridge;
    auto r=bridge.info(cfg,mock,nullptr);
    assert(r.ok() && r.body.dump().find("secret-field")==std::string::npos);
    assert(r.body["devices"].arr_val.size()==3 && r.body["scenarios"].arr_val.size()==1);
    auto& a=r.body["devices"].arr_val.front();
    assert(a["hasOn"].as_bool() && !a["on"].as_bool());
    assert(!a.get("brightness") && a["supportsBrightness"].as_bool());
    assert(a["room"].as_str()=="Комната" && a["aliases"].arr_val.size()==1);
    assert(!r.body["groups"].arr_val.front()["hasOn"].as_bool());
    assert(!r.body["devices"].arr_val[1].get("on"));
    assert(bridge.info(cfg,mock,nullptr).ok() && calls==1);
    auto action=[](const char* args) { return iot_voice::to_action(json_value(args)); };
    assert(!action(R"({"device_id":"a","group_id":"g","command":"on"})").is_obj());
    assert(!action(R"({"device_id":"a","command":"brightness"})").is_obj());
    assert(!action(R"({"device_id":"a","command":"color","setting":"red"})").is_obj());
    assert(action(R"({"device_id":"a","command":"color","setting":"#ff0022"})")["value"].as_int()==0xff0022);
    const auto& ac=r.body["devices"].arr_val.back();
    assert(validate(ac,"devices.capabilities.range","temperature",Value::make_num(25.5)).http_status==200);
    assert(validate(ac,"devices.capabilities.range","temperature",Value::make_num(25.1)).http_status==400);
    assert(validate(ac,"devices.capabilities.mode","thermostat",Value::make_str("cool")).http_status==200);
    assert(validate(ac,"devices.capabilities.mode","thermostat",Value::make_str("heat")).http_status==400);
    assert(!bridge.act(cfg,mock,action(R"({"device_id":"z","command":"on"})"),nullptr).ok() && writes==0);
    auto turn_on=action(R"({"device_id":"a","command":"on"})");
    assert(bridge.act(cfg,mock,turn_on,nullptr).ok() && writes==1);
    auto other=device_reply["devices"].arr_val.front();
    other["id"]=Value::make_str("b");
    other["capabilities"].arr_val.front()["state"]["action_result"]["status"]=Value::make_str("ERROR");
    device_reply["devices"].push(other);
    auto partial=bridge.act(cfg,mock,action(R"({"group_id":"g","command":"off"})"),nullptr);
    assert(!partial.ok() && partial.body["partial"].as_bool() && last.find("groups/g/actions")!=std::string::npos);
    assert(partial.body["unconfirmed"].arr_val.front().as_str()=="b");
    device_reply=json_value(R"({"status":"ok"})");
    assert(!bridge.act(cfg,mock,turn_on,nullptr).ok());
    assert(bridge.act(cfg,mock,action(R"({"scenario_id":"s"})"),nullptr).ok());
    assert(!bridge.act(cfg,mock,action(R"({"scenario_id":"no"})"),nullptr).ok());
    device_reply=json_value(R"({"status":"error"})");
    assert(!bridge.act(cfg,mock,turn_on,nullptr).ok());
    cfg.token="bad\nheader";
    const auto prior=calls;
    assert(!bridge.info(cfg,mock,nullptr).ok() && calls==prior);

    using namespace openstation::native_home;
    auto reply=read_output("notice\nHOME_RESULT={\"lights\":\"Осветительный прибор выключатель ванная в ванной выключен, свет в студии в студии включён\",\"climate\":\"Кондиционер выключен\"}\n");
    Reading named;
    assert(parse_reading("Осветительный прибор полоска за диваном в гостиной включена",named));
    assert(named.target=="полоска за диваном" && named.on);
    assert(parse_reading("Переключатель розетка на чайник выключен",named));
    assert(named.target=="розетка на чайник" && !named.on);
    auto parsed=inventory(reply);
    assert(parsed.ok() && parsed.body["devices"].arr_val.size()==3 && parsed.body["rooms"].arr_val.size()==2);
    assert(parsed.body["devices"].arr_val.front()["name"].as_str()=="Выключатель ванная");
    assert(parsed.body["devices"].arr_val[1]["name"].as_str()=="Свет в студии");
    assert(!inventory(json_value(R"({"lights":"Не нашла подходящих устройств."})")).ok());
    auto duplicate=inventory(json_value(R"({"lights":"Лампа включена, лампа выключена"})"));
    assert(duplicate.body["devices"].arr_val.front()["readOnly"].as_bool());
    int sent=0;
    bool different=false;
    auto invoke=[&](const Value& body) {
        if (str_field(body,"kind")=="list") return reply;
        assert(str_field(body,"target")=="выключатель ванная");
        ++sent;
        return different ? json_value(R"({"state":"Торшер включен"})") :
                           json_value(R"({"state":"Осветительный прибор выключатель ванная включен"})");
    };
    Value sdk=reply;
    sdk["scheme"]=json_value(R"({"devices":[
        {"id":"a","name":"Выключатель Ванная","state":"online","room":"Ванная"},
        {"id":"b","name":"Свет в студии","state":"offline","room":"Студия"},
        {"id":"c","name":"Датчик","room":"Студия","properties":[{"instance":"temperature","value":-2.5,"unit":"unit.temperature.celsius"}]},
        {"id":"d","name":"Датчик","room":"Кухня"}]})");
    auto joined=inventory(sdk);
    assert(joined.ok() && joined.body["devices"].arr_val.size()==4);
    assert(joined.body["rooms"].arr_val.size()==3);
    const auto& merged=joined.body["devices"].arr_val;
    assert(!field(merged[0],"readOnly").as_bool() && field(merged[0],"hasOn").as_bool());
    assert(field(merged[1],"readOnly").as_bool() && field(merged[2],"readOnly").as_bool());
    assert(field(merged[2],"properties").arr_val.front().get("value")->as_double()==-2.5);
    sdk["scheme"]["devices"].arr_val[1]["name"]=Value::make_str("Выключатель ванная");
    auto ambiguous=inventory(sdk);
    assert(ambiguous.body["devices"].arr_val[0]["readOnly"].as_bool());
    assert(ambiguous.body["devices"].arr_val[1]["readOnly"].as_bool());
    Bridge local;
    auto current=local.info(invoke,true);
    auto light=current.body["devices"].arr_val.front();
    turn_on["deviceId"]=light["id"];
    assert(local.act(invoke,turn_on).ok() && sent==1);
    different=true;
    assert(!local.act(invoke,turn_on).ok() && sent==2);
    turn_on["deviceId"]=Value::make_str("все");
    assert(!local.act(invoke,turn_on).ok() && sent==2);
    assert(!local.act(invoke,json_value(R"({"scenarioId":"s"})")).ok());

    Bridge parameters;
    auto parameterList=json_value(R"({"lights":"Светильник в студии включён, Лампа включена, Бра выключено",
        "climate":"Кондиционер выключен","scheme":{"devices":[
        {"id":"lamp","name":"Светильник в студии","state":"online"},
        {"id":"ac","name":"Кондиционер","state":"unknown"},
        {"id":"offline","name":"Лампа","state":"offline"},
        {"id":"d1","name":"Бра","state":"online"},{"id":"d2","name":"бра","state":"online"},
        {"id":"other","name":"Другая лампа","state":"online"}]}})");
    int lists=0, reads=0;
    auto lightReading=json_value(R"({"parameter":100})");
    auto read=[&](const Value& body) {
        const auto kind=str_field(body,"kind");
        if (kind=="list") { ++lists; return parameterList; }
        ++reads;
        if (kind=="brightness") {
            assert(str_field(body,"target")=="светильник в студии");
            return lightReading;
        }
        assert(kind=="temperature" && str_field(body,"target")=="кондиционер");
        return json_value(R"({"parameter":21.5})");
    };
    assert(!parameters.read_parameter(read,"sdk_lamp","on").ok());
    assert(!parameters.read_parameter(read,"bad id","brightness").ok() && lists==0 && reads==0);
    assert(parameters.info(read,true).ok() && lists==1 && reads==0);
    for (const auto* id : {"sdk_offline","sdk_d1","sdk_d2","sdk_missing","sdk_other","sdk_ac"})
        assert(!parameters.read_parameter(read,id,"brightness").ok());
    assert(!parameters.read_parameter(read,"sdk_lamp","temperature").ok() && reads==0);
    auto lum=parameters.read_parameter(read,"sdk_lamp","brightness");
    assert(lum.ok() && lum.body["value"].as_double()==100 && lum.body["unit"].as_str()=="unit.percent");
    assert(lum.body["instance"].as_str()=="brightness" && lum.body["deviceId"].as_str()=="sdk_lamp");
    auto temp=parameters.read_parameter(read,"sdk_ac","temperature");
    assert(temp.ok() && temp.body["value"].as_double()==21.5 && temp.body["unit"].as_str()=="unit.temperature.celsius");
    assert(temp.body["instance"].as_str()=="temperature" && !temp.body.get("setpoint"));
    assert(lists==1 && reads==2);
    for (auto raw : {R"({})",R"({"parameter":"45"})",R"({"parameter":101})",R"({"parameter":-1})"}) {
        lightReading=json_value(raw);
        assert(!parameters.read_parameter(read,"sdk_lamp","brightness").ok());
    }
    assert(reads==6 && lists==1);
    parameters.clear();
    parameterList["scheme"]["devices"].arr_val[0]["name"]=Value::make_str("Переименовано");
    assert(!parameters.read_parameter(read,"sdk_lamp","brightness").ok());
    assert(reads==6 && lists==2);
}
