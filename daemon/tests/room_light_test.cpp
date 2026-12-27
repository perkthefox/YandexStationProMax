#include "assistant/room_light.hpp"
#include <cassert>
#include <string>
using namespace openstation::native_home;

int main() {
    for (const auto* name : {"алиса", "▁а ли са @алиса"}) {
        for (const auto* text : {"Алиса, включи свет!", "Включи свет, пожалуйста.", "пожалуйста включи свет"})
            assert(room_light_intent(text, name) == true);
        for (const auto* text : {"Алиса, выключи свет.", "выключи свет", "Алиса, пожалуйста, выключи свет!"})
            assert(room_light_intent(text, name) == false);
        for (const auto* text : {"выключи", "свет", "не включи свет", "включи свет на кухне",
                "выключи свет и включи телевизор", "Алиса, включи свет через минуту", "включи свет 30%",
                "«включи свет»", "“выключи свет”", "включи свет?", "макс выключи свет",
                "включи свет tv", "включи свет 2", "Алиса", "скажи выключи свет", "включи весь свет"})
            assert(!room_light_intent(text, name).has_value());
    }
    assert(room_light_intent("Яндекс, выключи свет", "яндекс") == false);
    assert(room_light_intent("Алис, выключи свет", "▁а ли са @алиса\nАлис") == false);
    for (bool on : {true,false}) {
        for (int freshness : {0,1,2,3}) {
            int writes=0, reads=0;
            const auto response=room_light(on,[&](const Value& input) {
                assert(str_field(input,"target")=="свет в этой комнате");
                const auto kind=str_field(input,"kind");
                if (kind=="read") {
                    assert(writes==1 && reads==0);
                    ++reads;
                } else {
                    assert(kind==(on?"on":"off") && !reads && !writes);
                    ++writes;
                }
                if (freshness==3) return Value{};
                Value reply=Value::make_obj();
                const bool fresh=freshness==0 || (freshness==1 && reads==1);
                const std::string target="Свет на кухне";
                reply["state"]=Value::make_str(target+((fresh==on)?" включён":" выключен"));
                return reply;
            });
            assert(writes==1);
            assert(reads==(freshness==1 || freshness==2 ? 1 : 0));
            assert(response==(freshness<2 ? LightResult::Confirmed :
                              freshness==2 ? LightResult::Unconfirmed : LightResult::Unavailable));
        }
    }
    int calls=0;
    assert(room_light(false, [&](const Value&) {
        ++calls;
        Value result=Value::make_obj();
        result["state"]=Value::make_str("Все лампы выключены");
        return result;
    })==LightResult::Unconfirmed);
    assert(calls==2);
}
