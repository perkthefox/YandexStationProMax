#include "hw/tv_power_policy.hpp"
#include <cassert>

using namespace openstation;
static std::string report(int time, const char* value, int src = 0) {
    return "    [R] time=2026-12-26 17:55:" + std::to_string(time) +
        " message=is rev3.75: false, opcode: 0x90 <Report Power Status>, src: " +
        std::to_string(src) + ", dst: 4, params: " + value + "\n";
}

static std::string route(const std::string& opcode, const char* bytes, int src = 0,
                         int dst = 15, const char* direction = "[R]") {
    return std::string("    ") + direction + " time=2026-12-26 18:07:03 message=is rev3.75: false, opcode: " +
           opcode + ", src: " + std::to_string(src) + ", dst: " + std::to_string(dst) + ", params: " + bytes + "\n";
}

int main() {
    for (auto v : {"00", "0x 00"," 0X00", "0x00\r"}) assert(cec_power_operand(report(10,v)) == 0);
    for (auto v : {"0x 0", "0x 04", "0x 010", "0x 00 01","0X ZZ",""})
        assert(cec_power_operand(report(11,v)) < 0);
    const std::string local = "mActiveSource: (invalid, invalid)\n mIsActiveSource: true\n";
    const std::string other = "mIsActiveSource: false\n";
    TvPowerPolicy tv;
    const auto state = [&](int t, bool sleep = false) { return tv.display(t,true,true,1,sleep); };
    assert(!tv_visible(tv.display(0,false,true,1,false)));
    assert(!tv_visible(tv.display(0,true,false,1,false)));
    assert(!tv_visible(tv.display(0,true,true,0,false)));
    assert(!tv_visible(tv.display(0,true,true,-1,false))); // HPD alone
    assert(!tv_visible(state(1,true)));
    assert(state(1) == TvDisplay::Signal);
    tv.observe(local + report(10,"0x 00"), 10, true);
    assert(!tv_visible(state(10))); // cached history before first query
    tv.observe(local + report(11,"0x 00"), 100);
    assert(state(101,true) == TvDisplay::On); // confirmed on live Max despite LED sleep
    assert(tv.active(100,true,true,1,false,true));
    assert(tv.display(100,true,true,0,false) == TvDisplay::NoSignal);
    assert(state(101,true) == TvDisplay::On);
    assert(!tv_visible(tv.display(101,false,true,1,false)));
    assert(!tv_visible(tv.display(101,true,false,1,false)));
    tv.observe(other + report(11,"0x 00"), 200);
    assert(state(200) == TvDisplay::OtherInput);
    assert(!tv.active(200,true,true,1,true));
    tv.observe(local + report(12,"0x 01") + report(13,"0x 00",5),300);
    assert(state(301) == TvDisplay::Standby); // powered soundbar, sleeping TV
    assert(!tv.active(301,true,true,1,false));
    tv.observe(local + report(14,"0x 02"), 400);
    assert(!tv_visible(state(401)));
    tv.observe(local + report(15,"0x 03"), 500);
    assert(!tv_visible(state(501)));
    tv.observe(local + report(16,"0x 00"), 600);
    assert(tv_visible(state(601)));
    tv.observe(local + report(16,"0x 00"), 25599);
    assert(state(25600) == TvDisplay::NoReply); // a cached answer cannot stay fresh
    tv.observe(local + report(17,"0x 00"),25700);
    assert(tv_visible(state(25700)));
    tv.observe(local + " [R] time=19 <Standby>, src: 0, dst: 15\n",25800);
    assert(!tv_visible(state(25800)));
    tv.on_hpd_lost();
    assert(!tv_visible(state(25801)));
    tv.observe(local + report(20,"0x 00"),26000);
    assert(!tv_visible(state(26000)));
    tv.observe(local + report(21,"0x 00"),30000);
    assert(tv_visible(state(30001)));
    TvPowerPolicy unknown;
    unknown.observe("[S] time=1 <Report Power Status>, src: 0, params: 0x 00\n"
                    "mPowerStatus: 0\n", 1);
    assert(!unknown.ever_saw_cec);
    assert(!tv_visible(unknown.display(1,true,true,-1,false)));
    TvPowerPolicy noCec;
    noCec.observe("mHdmiControlEnabled: false\n" + report(15,"0x 01"),1);
    assert(noCec.display(2,true,true,1,false) == TvDisplay::Signal);
    assert(tv_input("mHdmiControlEnabled: false\n" + other) == TvInput::Unknown);

    // The local fields mirror the Max. The routing events are synthetic:
    // the TV was not physically switched during this test.
    const std::string device =
        "  mDeviceInfo: CEC: logical_address: 0x04 device_type: 4 vendor_id: 0 physical_address: 0x1000\n"
        "  mActiveRoutingPath: 0x0000\n";
    const auto station = device + local;
    const auto away = route("0x80 <Routing Change>","0x 10 00 20 00");
    const auto back = route("0x86 <Set Stream Path>","0x 10 00");
    const auto internal = route("0x82 <Active Source>","0x 00 00");
    const auto external = route("0x82 <Active Source>","0x 30 00",8);
    const auto switchBack = route("0x81 <Routing Information>","0x10 0x00",5);
    TvPowerPolicy source;
    auto verify = [&](int t, TvDisplay expected) {
        assert(source.display(t,true,true,1,false) == expected);
        assert(source.active(t,true,true,1,false) == tv_visible(expected));
    };
    source.observe(station + away + report(1,"00"),0,true);
    source.observe(station + away + report(2,"00"),50);
    verify(51,TvDisplay::On); // pre-start history ignored
    source.observe(station + away + external + report(3,"00"),100);
    verify(101,TvDisplay::OtherInput);
    source.observe(station + external + report(4,"00"),150);
    verify(151,TvDisplay::OtherInput); // stale Android flag, fresh power
    source.observe(station + report(5,"00"),200);
    verify(201,TvDisplay::OtherInput); // short history rolled over
    source.observe(station + report(6,"00") + back,250);
    verify(251,TvDisplay::On);
    source.observe(station + back + internal + report(7,"00"),300);
    verify(301,TvDisplay::OtherInput);
    source.observe(device + other + internal + switchBack + report(8,"00"),350);
    verify(351,TvDisplay::On); // newer return signal outranks stale false
    source.observe(station + switchBack + report(9,"00"),400);
    verify(401,TvDisplay::On);
    source.observe(station + away + report(10,"00"),450);
    verify(451,TvDisplay::OtherInput);
    source.observe(device + other + away + report(11,"00"),500);
    source.observe(station + away + report(12,"00"),550);
    verify(551,TvDisplay::On); // fresh flag change beats old routing history

    // A monitor's signal is not proof of CEC support. A specific live route
    // event can still establish another input when power reports are absent.
    TvPowerPolicy noPower;
    noPower.observe(device + other,1,true);
    assert(noPower.display(2,true,true,1,false) == TvDisplay::Signal);
    noPower.observe(device + other + away,3);
    assert(noPower.display(4,true,true,1,false) == TvDisplay::OtherInput);
    assert(!noPower.active(4,true,true,1,true));
    noPower.on_hpd_lost();
    noPower.observe(station + away,5,true);
    assert(noPower.display(6,true,true,1,false) == TvDisplay::Signal);

    for (const auto& ignored : {
            route("0x82 <Active Source>", "0x 20 00", 4,15,"[S]"),
            route("0x85 <Request Active Source>", "0x 00 00"),
            route("0x82 <Active Source>", "0x 20 00",8,4),
            route("0x82 <Active Source>", "0x 00 00",5),
            route("0x86 <Set Stream Path>", "0x 20 00",8),
            route("0x86 <Set Stream Path>", "0x 20 00 01"),
            route("0x86 <Set Stream Path>", "0x 20 02"),
            route("0x80 <Routing Change>", "0x 00 ZZ 10 00"),
            route("0x80 <Routing Change>", "0x 20 00"),
            route("0x81 <Routing Information>", "0x FF FF")}) {
        assert(tv_route::selected(ignored,0x1000) == TvInput::Unknown);
    }
    assert(tv_route::selected(internal,-1) == TvInput::Unknown);
    assert(tv_route::selected(switchBack,0x1200) == TvInput::Unknown); // shared upstream AVR branch
    assert(tv_route::selected(route("0x80 <Routing Change>", "0x 11 00 12 00",5),0x1200) == TvInput::Station);
    assert(tv_route::selected(route("0x80 <Routing Change>", "0x 11 00 12 00",5),0x1100) == TvInput::Other);
    assert(tv_route::local_path("  mDeviceInfo: CEC: device_type: 4 physical_address: 0xffff") < 0);
    assert(tv_route::local_path("  mActiveRoutingPath: 0x0000") < 0);
}
