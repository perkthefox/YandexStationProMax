#pragma once
#include <cstdint>
#include <string>
#include <string_view>

namespace openstation {

enum class TvDisplay {
    Checking, Disconnected, NoSignal, Standby, OtherInput, NoReply, On, Signal
};
inline bool tv_visible(TvDisplay state) {
    return state == TvDisplay::On || state == TvDisplay::Signal;
}
inline const char* tv_display_reason(TvDisplay state) {
    switch (state) {
        case TvDisplay::Disconnected: return "disconnected";
        case TvDisplay::NoSignal: return "no_signal";
        case TvDisplay::Standby: return "standby";
        case TvDisplay::OtherInput: return "other_input";
        case TvDisplay::NoReply: return "no_reply";
        case TvDisplay::On: return "cec_on";
        case TvDisplay::Signal: return "signal";
        default: return "checking";
    }
}

// Input selection is separate from TV power. YaOS can report an invalid
// mActiveSource tuple while its playback device has mIsActiveSource=true.
enum class TvInput { Unknown, Station, Other };
inline TvInput tv_input(const std::string& dump) {
    if (dump.find("mHdmiControlEnabled: false") != std::string::npos) return TvInput::Unknown;
    if (dump.find("mIsActiveSource: true") != std::string::npos) return TvInput::Station;
    if (dump.find("mIsActiveSource: false") != std::string::npos) return TvInput::Other;
    return TvInput::Unknown;
}

namespace tv_route {
inline int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + c - 'a';
    if (c >= 'A' && c <= 'F') return 10 + c - 'A';
    return -1;
}

// Each device address is four nibbles. No path may continue after a zero.
inline bool valid_path(int address) {
    if (address < 0 || address >= 0xffff) return false;
    for (int shift = 12; shift > 0; shift -= 4)
        if (!(address & (15 << shift)) && (address & ((1 << shift)-1))) return false;
    return true;
}

inline int local_path(std::string_view line) {
    // On Max mActiveRoutingPath can be 0 even with the TV on our input.
    // Use only the playback device's own record, never another CEC device.
    constexpr std::string_view field = "physical_address: 0x";
    const auto tag = line.find(field);
    if (line.find("mDeviceInfo:") == line.npos || line.find("device_type: 4") == line.npos ||
        tag == line.npos) return -1;
    const auto path = line.substr(tag + field.size());
    if (path.size() < 4 || (path.size() > 4 && hex_digit(path[4]) >= 0)) return -1;
    int number = 0;
    for (char c : path.substr(0,4)) {
        const int n = hex_digit(c);
        if (n < 0) return -1;
        number = number * 16 + n;
    }
    return number && valid_path(number) ? number : -1;
}

inline TvInput selected(std::string_view line, int local) {
    if (local <= 0 || line.find("[R]") == line.npos || line.find("dst: 15,") == line.npos)
        return TvInput::Unknown;
    const auto src = line.find("src: ");
    if (src == line.npos) return TvInput::Unknown;
    const auto who = line.substr(src + 5, line.find(',',src) - (src + 5));
    if (who.empty() || who.size() > 2 || who.find_first_not_of("0123456789") != who.npos ||
        (who.size() == 2 && (who[0] != '1' || who[1] > '4'))) return TvInput::Unknown;
    const bool tv = who == "0";
    const bool avr = who == "5";
    const bool changed = line.find("<Routing Change>") != line.npos;
    const bool active = line.find("<Active Source>") != line.npos;
    if (changed || line.find("<Routing Information>") != line.npos) {
        if (!tv && !avr) return TvInput::Unknown;
    } else if (!active && (!tv || line.find("<Set Stream Path>") == line.npos)) return TvInput::Unknown;
    const auto param = line.find("params:");
    if (param == line.npos) return TvInput::Unknown;
    auto bytes = line.substr(param + 7);
    int target = 0;
    for (int i = 0; i < (changed ? 4 : 2); ++i) {
        while (!bytes.empty() && (bytes.front() == ' ' || bytes.front() == '\t')) bytes.remove_prefix(1);
        if (bytes.substr(0,2) == "0x" || bytes.substr(0,2) == "0X") {
            bytes.remove_prefix(2);
            while (!bytes.empty() && (bytes.front() == ' ' || bytes.front() == '\t')) bytes.remove_prefix(1);
        }
        if (bytes.size() < 2) return TvInput::Unknown;
        const int hi = hex_digit(bytes[0]), lo = hex_digit(bytes[1]);
        if (hi < 0 || lo < 0) return TvInput::Unknown;
        target = ((target << 8) | (hi << 4) | lo) & 0xffff;
        if (i == 1 && !valid_path(target)) return TvInput::Unknown;
        bytes.remove_prefix(2);
    }
    if (bytes.find_first_not_of(" \r\t\n") != bytes.npos || !valid_path(target)) return TvInput::Unknown;
    // A broadcast naming the TV itself (0.0.0.0) is positive evidence
    // of an internal TV source. Requests for the active source are not.
    if (target == 0) return tv ? TvInput::Other : TvInput::Unknown;
    if (target == local) return TvInput::Station;
    // A selected AVR branch alone doesn't specify which input behind it is live.
    for (unsigned mask : {0xf000u,0xff00u,0xfff0u})
        if ((unsigned(local) & mask) == unsigned(target)) return TvInput::Unknown;
    return TvInput::Other;
}
} // namespace tv_route

// CEC 0x90 has a single operand. Android 9 on Max prints "0x 00",
// other revisions print "00" or "0x00". Never accept a prefix of junk.
inline int cec_power_operand(std::string_view line) {
    constexpr std::string_view key = "params:";
    const auto at = line.find(key);
    if (at == line.npos) return -1;
    auto param = line.substr(at + key.size());
    const auto trim = [&] {
        while (!param.empty() && (param.front() == ' ' || param.front() == '\t')) param.remove_prefix(1);
    };
    trim();
    if (param.substr(0,2) == "0x" || param.substr(0,2) == "0X") {
        param.remove_prefix(2);
        trim();
    }
    if (param.size() < 2 || param[0] != '0' || param[1] < '0' || param[1] > '3' ||
        param.find_first_not_of(" \t\r\n", 2) != param.npos) return -1;
    return param[1] - '0';
}

// Android's hdmi_control dump contains the station's own mPowerStatus too.
// Observe incoming power reports and Standby broadcasts from both logical address 0 (TV)
// and logical address 5 (Audio System / AV Receiver), preserve CEC sink memory across
// standby HPD pass-through blips, and honor explicit station/CEC standby latches so an
// AV receiver re-asserting +5V/HPD in CEC standby never steals audio back to HDMI.
struct TvPowerPolicy {
    std::string previous_report;
    int64_t last_report_ms = -1;
    int64_t standby_latched_at_ms = -1;
    bool reported_on = false;
    bool ever_saw_cec = false;
    bool standby_latched = false;
    bool tv_known = false;
    bool baseline_report = false;
    bool receiver_seen = false;
    TvInput input = TvInput::Unknown;
    TvInput last_input_flag = TvInput::Unknown;
    std::string previous_route;
    bool explicit_route = false;

    void observe_input(const std::string& dump, bool baseline) {
        const auto flag = tv_input(dump);
        std::string_view rest(dump), latest;
        int local = -1;
        TvInput route = TvInput::Unknown;
        while (!rest.empty()) {
            const auto nl = rest.find('\n');
            const auto line = rest.substr(0,nl);
            if (local < 0) local = tv_route::local_path(line);
            const auto event = tv_route::selected(line,local);
            if (event != TvInput::Unknown) {
                latest = line;
                route = event;
            }
            if (nl == rest.npos) break;
            rest.remove_prefix(nl + 1);
        }
        if (baseline) {
            input = flag;
            previous_route = std::string(latest);
            explicit_route = false;
        } else if (!latest.empty() && latest != previous_route) {
            previous_route = std::string(latest);
            input = route;
            explicit_route = true;
        } else if (flag != TvInput::Unknown && (flag != last_input_flag || input == TvInput::Unknown)) {
            // A real flag transition supersedes old history. Repeated power
            // reports with a stale flag must not reverse a newer routing event.
            input = flag;
            explicit_route = false;
        }
        if (flag != TvInput::Unknown) last_input_flag = flag;
    }

    bool other_input() const {
        return input == TvInput::Other && (ever_saw_cec || explicit_route);
    }

    static bool is_tv_or_avr_src(const std::string& line) {
        return line.find("src: 0,") != std::string::npos ||
               line.find("src: 5,") != std::string::npos;
    }

    void latch_standby(int64_t now) {
        standby_latched = true;
        standby_latched_at_ms = now;
        reported_on = false;
        input = last_input_flag = TvInput::Unknown;
        explicit_route = false;
    }

    void clear_standby_latch() {
        standby_latched = false;
        standby_latched_at_ms = -1;
    }

    void on_hpd_lost() {
        // Keep ever_saw_cec, previous_report, and standby_latched intact across transient
        // AVR standby HPD drops so re-asserted standby HPD is not mistaken for a fresh CEC-less monitor.
        reported_on = false;
        input = last_input_flag = TvInput::Unknown;
        explicit_route = false;
        tv_known = false;
        baseline_report = false;
        receiver_seen = false;
    }

    void observe(const std::string& dump, int64_t now, bool baseline = false) {
        if (dump.empty()) return;
        if (dump.find("mHdmiControlEnabled: false") != std::string::npos) {
            input = last_input_flag = TvInput::Unknown;
            explicit_route = false;
            baseline_report = tv_known = ever_saw_cec = false;
            last_report_ms = -1;
            return;
        }
        observe_input(dump,baseline);
        // Prefer TV (logical 0) to a still-powered soundbar/receiver (5).
        // If a TV responds, do not let an AVR turn the picture back on.
        size_t end = dump.size();
        std::string avr;
        int avr_state = -1;
        while (end > 0) {
            const size_t pos = dump.rfind('\n', end - 1);
            const size_t begin = pos == std::string::npos ? 0 : pos + 1;
            const auto line = dump.substr(begin, end - begin);
            end = begin ? begin - 1 : 0;
            if (line.find("[R]") == std::string::npos || !is_tv_or_avr_src(line)) continue;

            const bool standby = line.find("<Standby>") != std::string::npos;
            if (!standby && line.find("<Report Power Status>") == std::string::npos) continue;
            const int state = standby ? 1 : cec_power_operand(line);
            if (state < 0) continue;
            if (line.find("src: 0,") != std::string::npos) {
                if (!baseline && line != previous_report) tv_known = true;
                observe_report(line, state, now, baseline);
                return;
            }
            if (avr.empty()) { avr = line; avr_state = state; }
        }
        if (!tv_known && !avr.empty()) observe_report(avr, avr_state, now, baseline);
    }

    void observe_report(const std::string& line, int state, int64_t now, bool baseline) {
        if (line == previous_report) return;
        if (baseline) {
            previous_report = line;
            baseline_report = true;
            return;
        }
        ever_saw_cec = true;
        last_report_ms = now;
        if (state == 0 && standby_latched && standby_latched_at_ms >= 0 &&
            now - standby_latched_at_ms < 3500) {
            // Re-evaluate the same report when the standby guard expires.
            reported_on = false;
            return;
        }
        previous_report = line;
        reported_on = state == 0;
        if (line.find("<Standby>") != std::string::npos) latch_standby(now);
        else if (reported_on) clear_standby_latch();
    }

    TvDisplay display(int64_t now, bool plugged, bool ready, int receiver, bool asleep) {
        if (!plugged) return TvDisplay::Disconnected;
        if (!ready) return TvDisplay::NoSignal;
        if (standby_latched) return TvDisplay::Standby;
        // RxSense starts out zero even with a working cable. Once a live
        // receiver was observed, its loss outranks a stale CEC power report.
        if (receiver == 1) receiver_seen = true;
        if (receiver_seen && receiver == 0) return TvDisplay::NoSignal;
        if (ever_saw_cec) {
            if (last_report_ms < 0 || now - last_report_ms >= 25000) return TvDisplay::NoReply;
            if (!reported_on) return TvDisplay::Standby;
            if (other_input()) return TvDisplay::OtherInput;
            // A receiver alone cannot prove that the attached TV is on.
            if (tv_known) return TvDisplay::On;
        } else if (baseline_report) {
            // Ignore the old history on startup until the sink actually replies.
            return TvDisplay::NoReply;
        }
        if (other_input()) return TvDisplay::OtherInput;
        if (asleep) return TvDisplay::Standby;
        if (receiver != 1) return TvDisplay::NoSignal;
        return TvDisplay::Signal;
    }

    bool active(int64_t now, bool plugged, bool ready, int receiver, bool boost_on,
                bool screen_asleep = false) const {
        if (!plugged || !ready) return false;
        if (standby_latched || other_input()) return false;
        if (last_report_ms >= 0 && now - last_report_ms < 25000) return reported_on;
        if (ever_saw_cec) {
            // A known CEC sink (TV or AV receiver) that stopped answering <Give Device Power Status>
            // is in deep standby (even if an AVR keeps HPD/RxSense high for HDMI standby pass-through).
            return false;
        }
        // An Android screen-off report survives even when the TV/receiver
        // leaves HPD asserted. Without a real CEC reply, HPD alone must not
        // pull audio off the speaker while the station is sleeping.
        if (screen_asleep) return false;
        if (boost_on) return true;
        if (receiver >= 0) return receiver == 1;
        // On a genuinely CEC-less computer monitor, HPD + ready are the only available signals.
        return last_report_ms < 0;
    }
};
} // namespace openstation
