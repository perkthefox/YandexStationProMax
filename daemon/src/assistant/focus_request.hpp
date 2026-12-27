#pragma once
#include "assistant/compound_command.hpp"
#include "utils/json_min.hpp"
#include <sstream>

namespace openstation::screen_focus {

// A landmark ("left of Market") is not a request to launch that app.
// Quoted titles are opaque. Preserve explicit multi-step requests such as
// "open widgets and highlight calendar" or "highlight it, then press OK".
inline bool only(std::string_view request) {
    using detail::intent_in;
    std::istringstream input(compound_detail::words(request));
    bool focus=false, navigate=false, movement=false, negative=false, activation=false;
    std::string prev;
    for (std::string word; input >> word; prev=word) {
        const bool negated=prev=="не" || prev=="без" || prev=="don't";
        if (!negated && intent_in(word,{"выдели","выделите","выделить","подсвети","подсветите",
            "сфокусируйся","сфокусируй","наведи","наведите","highlight","focus"})) focus=true;
        if (intent_in(word,{"выделение","фокус","курсор"})) navigate=true;
        if (intent_in(word,{"передвинь","сдвинь","перенеси","переведи","перемести","поставь","смести"})) movement=true;
        if (intent_in(word,{"открой","открыть","открывай","открытия","зайди","запусти","запустить",
            "запускай","запуска","включи","включай","нажми","нажимай","нажатия","активируй",
            "open","launch","press","click","play"})) {
            if (negated) negative=true;
            else activation=true;
        }
    }
    return !activation && (focus || (navigate && movement) || (negative && navigate));
}

// Normalize a model-proposed action before dispatch, including on subsequent
// tool calls for the same request. Never fabricate a target from the landmark.
inline bool constrain(std::string& name, json::Value& args) {
    using json::Value;
    if (!args.is_obj() || args.get("__over_budget") || args.get("__invalid_args")) return false;
    auto get=[&](const char* k){return args.get(k)?args.get(k)->as_str():std::string();};
    const auto action=get("action");
    if (name=="manage_apps") {
        if (action=="list" || action=="media_status") return false;
        args.obj_val.erase("app");
        if (action=="focus" || action=="inspect") return false;
        if (action=="select" && (args.get("element") || !get("query").empty())) {
            args["action"]=Value::make_str("focus");
            return true;
        }
        if (action=="key" && detail::intent_in(get("key"),{"left","right","up","down"})) return false;
    } else if (name=="remote_control") {
        if (detail::intent_in(action,{"left","right","up","down"})) {
            name="manage_apps";
            args=Value::make_obj();
            args["action"]=Value::make_str("key");
            args["key"]=Value::make_str(action);
            return true;
        }
    } else if (name!="play_video" && name!="music_control" && name!="media_control") return false;
    name="manage_apps";
    args=Value::make_obj();
    args["action"]=Value::make_str("inspect");
    return true;
}

} // namespace openstation::screen_focus
