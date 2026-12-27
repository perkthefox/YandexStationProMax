#include "assistant/native_alarm_sound.hpp"
#include "assistant/openai_realtime.hpp"
#include "assistant/tv_widget.hpp"
#include <cassert>

int main() {
    using namespace openstation;
    using json::Value;
    namespace tone = native_alarm_sound;

    const auto valid = [](const char* text) {
        Value v;
        assert(json::Parser::parse(text, v));
        return tone::valid_args(v);
    };
    assert(valid(R"({"action":"set","title":"шум моря"})"));
    assert(valid(R"({"action":"reset"})"));
    assert(!valid(R"({"title":"дождь"})"));
    assert(!valid(R"({"action":"set"})"));
    assert(!valid(R"({"action":"set","title":"  "})"));
    assert(!valid(R"({"action":"reset","title":"море"})"));
    assert(!valid(R"({"action":"reset","hour":14})"));
    assert(!valid(R"({"action":"set","title":"a\u0000b"})"));
    assert(!valid(R"({"action":"set","title":55})"));
    assert(!valid(R"({"action":"cancel"})"));
    assert(!valid(R"({"action":"reset","command":"other"})"));

    Value extensions = Value::make_arr();
    extensions.push(tone::declaration());
    extensions.push(tv_widget::declaration());
    extensions.push(tv_widget::station_declaration());
    extensions.push(tv_widget::hide_declaration());
    auto tools = openai_rt::convert_tool_decls(build_tool_decls(AssistantConfig{}, "openai", extensions));
    int native = 0, local = 0, cards = 0;
    for (const auto& t : tools.arr_val) {
        const auto name = t.get("name")->as_str();
        if (name == tv_widget::name) {
            const auto* props = t.get("parameters")->get("properties");
            assert(props->get("kind")->get("enum")->arr_val.size() == 6);
            const auto* rows = props->get("items")->get("items")->get("properties");
            assert(rows->get("number")->get("type")->as_str() == "number");
            assert(rows->get("icon")->get("enum")->arr_val.size() == 7);
            ++cards;
        }
        if (name == tv_widget::station || name == tv_widget::hide) ++cards;
        if (name == "set_alarm") ++local;
        if (name != tone::kName) continue;
        ++native;
        auto& params = *t.get("parameters");
        auto& props = *params.get("properties");
        assert(props.obj_val.size() == 2 && props.get("title")->get("type")->as_str() == "string");
        assert(props.get("action")->get("enum")->arr_val.size() == 2);
        assert(params.get("required")->arr_val.size() == 1);
        assert(params.get("required")->arr_val[0].as_str() == "action");
    }
    assert(native == 1 && local == 1 && cards == 3);
    assert(tone::has_confirmation("ALARM_SOUND_CONFIRMED\n"));
    assert(tone::has_confirmation("linker warning\nALARM_SOUND_CONFIRMED\r\nanother line"));
    assert(!tone::has_confirmation("never ALARM_SOUND_CONFIRMED\n"));
    assert(!tone::has_confirmation("ALARM_SOUND_CONFIRMED_NOT\n"));
    assert(!tone::has_confirmation(""));
    Value level = Value::make_obj();
    for (int n : {1, 5, 10, 55, 100}) {
        level["percent"] = Value::make_int(n);
        assert(tone::volume_percent(level) == n);
    }
    for (double n : {0., -10., 4.5, 101.}) {
        level["percent"] = Value::make_num(n);
        assert(tone::volume_percent(level) == -1);
    }
    auto success = tone::result(0, true);
    assert(success.get("ok")->as_bool() && success.get("confirmed")->as_bool());
    assert(!success.get("silent") && !success.get("error"));
    for (int code : {-1, 0, 2, 3, 4, 137}) {
        auto error = tone::result(code, code != 0);
        assert(!error.get("ok")->as_bool() && error.get("error") && !error.get("silent"));
    }
}
