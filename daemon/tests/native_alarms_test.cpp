#include "assistant/native_alarms.hpp"
#include <cassert>
#include <iostream>

using namespace openstation;
using json::Value;
using namespace std::string_literals;

static std::string field(int n, const std::string& payload) {
    assert(payload.size() < 128);
    return std::string{char(n * 8 + 2),char(payload.size())} + payload;
}
int main(int argc, char** argv) {
    std::tm today{};
    today.tm_year = 126; today.tm_mon = 11; today.tm_mday = 25;
    auto list = Value::make_arr();
    if (argc == 2) {
        assert(native_alarms::append_file(list, today, argv[1]));
        std::cout << list.dump(-1) << '\n';
        return 0;
    }
    const auto clock = field(1,"private-id") + field(2,"\x08\x0e") + field(7,field(1,"Europe/Moscow"));
    const auto date = field(5,field(2,"\x08\xea\x0f\x10\x0c\x18\x1a"));
    const auto alarm = field(3,clock + date + field(10,"private-title"));
    const auto disabled = field(3,clock + date + "\x48\x01");
    list.push(Value::make_str("local"));
    assert(native_alarms::append(alarm + disabled + field(4,"timer"), today, list));
    assert(list.arr_val.size() == 2 && list.arr_val[0].as_str() == "local");
    auto& a = list.arr_val[1];
    assert(a.get("time")->as_str() == "14:00" && a.get("timezone")->as_str() == "Europe/Moscow");
    assert(a.get("dates")->arr_val[0].as_str() == "2026-12-26");
    assert(a.get("source")->as_str() == "yandex" && a.get("enabled")->as_bool());
    assert(a.dump(-1).find("private") == std::string::npos);
    const auto morning = field(1,"unique") + field(2,"") + field(5,"\x08\x01") + field(5,"\x08\x07");
    assert(native_alarms::append(field(3,morning), today, list));
    assert(list.arr_val.back().get("weekdaysMon1")->dump(-1) == "[1,7]");
    assert(list.arr_val.back().get("time")->as_str() == "00:00");
    assert(native_alarms::append("", today, list));
    assert(!native_alarms::append_file(list, today, "/nonexistent/alarms.dat"));
    for (const auto& bad : {alarm + "\x1a\x77", field(3, clock + field(5,"\x08\x08")), "\xff\xff"s,
            field(3,clock + date + field(2,"\x08\x18")),field(3, ""), "\x0a\x01x"s,
            std::string(native_alarms::max_bytes+1,'\0')}) {
        assert(!native_alarms::append(bad, today, list));
        assert(list.arr_val.size() == 3);
    }
}
