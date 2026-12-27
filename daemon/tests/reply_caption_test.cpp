#include "system/reply_caption.hpp"
#include <cassert>
#include "utils/text.hpp"
using namespace openstation;

int main() {
    using V=json::Value;
    using Screen=ReplyCaption::Surface;
    ReplyCaption captions;
    int64_t now=100;
    auto observe=[&](const char* state, const char* kind, const char* role, const std::string& text){
        auto e=V::make_obj();
        e["state"]=V::make_str(state);
        e["kind"]=V::make_str(kind);
        e["role"]=V::make_str(role);
        e["text"]=V::make_str(text);
        if (std::string(role)=="model") e["liveModel"]=V::make_str(text);
        e["lastModel"]=V::make_str("не отображать историю");
        captions.observe(e,now);
    };
    auto frame=[&](Screen screen,const char* state="speaking"){
        auto e=V::make_obj();
        e["state"]=V::make_str(state);
        captions.fill(e,now,screen);
        return e;
    };
    observe("listening","transcript_delta","user","личное");
    auto a=frame(Screen::Home,"listening");
    assert(!a.get("liveModel") && !a["captions"].as_bool());
    observe("thinking","tool_call","tool","get_weather");
    observe("speaking","transcript_delta","model","Сейчас");
    auto b=frame(Screen::Home);
    assert(b["expanded"].as_bool() && b["liveModel"].as_str()=="Сейчас" && b["title"].as_str()=="Погода");
    assert(b["seq"].as_i64()>a["seq"].as_i64());
    assert(!frame(Screen::Home).get("liveModel"));
    captions.weather(-2,"snow");
    assert(frame(Screen::Home)["title"].as_str()=="Сейчас   -2°   ·   Снег");
    now+=800;
    assert(frame(Screen::Home)["liveModel"].as_str()=="Сейчас");
    observe("speaking","message","model","Сейчас снег.");
    auto c=frame(Screen::Compact);
    assert(!c["expanded"].as_bool() && c["liveModel"].as_str()=="Сейчас снег.");
    assert(c["turn"].as_i64()==b["turn"].as_i64());
    auto hidden=frame(Screen::None);
    assert(!hidden["captions"].as_bool() && !hidden.get("liveModel"));
    observe("listening","state","","");
    assert(frame(Screen::Home)["liveModel"].as_str().empty());
    std::string long_text;
    for (int i=0;i<5000;i++) long_text+="вау ";
    observe("speaking","transcript_delta","model",long_text);
    auto d=frame(Screen::Home);
    assert(d["turn"].as_i64()>c["turn"].as_i64());
    assert(utf8_is_valid(d["liveModel"].as_str()) && d["liveModel"].as_str().size()<=6500);
    observe("listening","state","","");
    observe("speaking","transcript_delta","model","Так, проверю.");
    auto pre=frame(Screen::Home);
    auto tool=V::make_obj();
    tool["kind"]=V::make_str("tool_call");
    tool["text"]=V::make_str("get_weather");
    tool["liveModel"]=V::make_str("Так, проверю.");
    captions.observe(tool,now);
    observe("thinking","transcript_delta","model","Так, проверю. Сейчас снег.");
    assert(!frame(Screen::Home,"thinking").get("liveModel"));
    auto response=frame(Screen::Home);
    assert(response["turn"].as_i64()>pre["turn"].as_i64());
    assert(response["liveModel"].as_str()=="Сейчас снег.");
    captions.clear();
    assert(frame(Screen::Home)["liveModel"].as_str().empty());
}
