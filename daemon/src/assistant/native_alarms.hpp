#pragma once

#include "utils/json_min.hpp"
#include <algorithm>
#include <array>
#include <ctime>
#include <fstream>
#include <string_view>

namespace openstation::native_alarms {

// Read-only view of IO SDK 3.367.25 AlarmStorage. Only the assistant sees this
// projection. Never copy native alarms into the local scheduler or web config.
inline constexpr char path[] = "/data/user/0/com.yandex.io.sdk/files/data/alarms.dat";
inline constexpr size_t max_bytes = 1024 * 1024;

struct Field {
    unsigned number = 0, wire = 0;
    uint64_t value = 0;
    std::string_view bytes;
};

inline bool varint(std::string_view& in, uint64_t& value) {
    value = 0;
    for (unsigned shift = 0; shift < 64 && !in.empty(); shift += 7) {
        const auto b = static_cast<unsigned char>(in.front());
        in.remove_prefix(1);
        if (shift == 63 && b > 1) return false;
        value |= uint64_t(b & 127) << shift;
        if (!(b & 128)) return true;
    }
    return false;
}

template<class Visit>
bool fields(std::string_view in, Visit visit) {
    while (!in.empty()) {
        Field f;
        uint64_t tag = 0, size = 0;
        if (!varint(in, tag) || tag < 8 || tag > UINT32_MAX) return false;
        f.number = unsigned(tag >> 3);
        f.wire = tag & 7;
        switch (f.wire) {
            case 0: if (!varint(in, f.value)) return false; break;
            case 1: size = 8; break;
            case 2: if (!varint(in, size)) return false; break;
            case 5: size = 4; break;
            default: return false;
        }
        if (size > in.size()) return false;
        f.bytes = in.substr(0, size);
        in.remove_prefix(size);
        if (!visit(f)) return false;
    }
    return true;
}

inline bool triple(std::string_view in, int& a, int& b, int& c) {
    return fields(in, [&](const Field& f) {
        if (f.number > 3) return true;
        if (f.wire != 0 || f.value > 9999) return false;
        (f.number == 1 ? a : f.number == 2 ? b : c) = int(f.value);
        return true;
    });
}

inline bool alarm(std::string_view in, const std::tm& now, json::Value& list, bool include_disabled) {
    using json::Value;
    int h = 0, m = 0, s = 0;
    bool dated = false, disabled = false, playing = false, has_time = false, has_id = false, repeated = false;
    std::array<bool, 7> days{};
    auto dates = Value::make_arr();
    std::string zone;
    if (!fields(in, [&](const Field& f) {
        switch (f.number) {
            case 1: has_id = f.wire == 2 && !f.bytes.empty(); return has_id;
            case 2: has_time = true; return f.wire == 2 && triple(f.bytes, h, m, s);
            case 3: playing = f.value != 0; return f.wire == 0;
            case 5:
                return f.wire == 2 && fields(f.bytes, [&](const Field& day) {
                    if (day.number == 1 && day.wire == 0 && day.value >= 1 && day.value <= 7) {
                        days[day.value - 1] = repeated = true;
                        return true;
                    }
                    int y = 0, month = 0, d = 0;
                    if (day.number != 2 || day.wire != 2 || !triple(day.bytes, y, month, d) ||
                        y < 1970 || month < 1 || month > 12 || d < 1 || d > 31 || dates.arr_val.size() >= 32)
                        return false;
                    dated = true;
                    const int today = (now.tm_year + 1900) * 10000 + (now.tm_mon + 1) * 100 + now.tm_mday;
                    if (y * 10000 + month * 100 + d >= today) {
                        char date[32];
                        std::snprintf(date, sizeof date, "%04d-%02d-%02d", y, month, d);
                        dates.push(Value::make_str(date));
                    }
                    return true;
                });
            case 7:
                return f.wire == 2 && fields(f.bytes, [&](const Field& tz) {
                    if (tz.number != 1) return true;
                    if (tz.wire != 2 || tz.bytes.size() > 80 ||
                        tz.bytes.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_+-/") != std::string_view::npos)
                        return false;
                    zone = std::string(tz.bytes);
                    return true;
                });
            case 9: disabled = f.value != 0; return f.wire == 0;
            default: return true; // Omit IDs, actions, titles, media and account information.
        }
    })) return false;
    if (!has_id || !has_time || h > 23 || m > 59 || s > 59) return false;
    if (disabled && !playing && !include_disabled) return true;
    if (!repeated && dates.arr_val.empty() && !playing && !disabled) return dated;
    auto item = Value::make_obj();
    char time[32];
    std::snprintf(time, sizeof time, "%02d:%02d", h, m);
    item["source"] = Value::make_str("yandex");
    item["time"] = Value::make_str(time);
    item["enabled"] = Value::make_bool(!disabled);
    if (!zone.empty()) item["timezone"] = Value::make_str(zone);
    if (playing) item["ringing"] = Value::make_bool(true);
    if (repeated) {
        auto weekdays = Value::make_arr();
        for (int i = 0; i < 7; ++i) if (days[i]) weekdays.push(Value::make_int(i + 1));
        item["weekdaysMon1"] = std::move(weekdays);
    }
    if (!dates.arr_val.empty()) item["dates"] = std::move(dates);
    list.push(std::move(item));
    return true;
}

inline bool append(std::string_view storage, const std::tm& now, json::Value& alarms, bool include_disabled = false) {
    auto parsed = json::Value::make_arr();
    if (storage.size() > max_bytes || !fields(storage, [&](const Field& f) {
        if (f.number == 4) return f.wire == 2; // Native timers have a separate schema.
        return f.number == 3 && f.wire == 2 && parsed.arr_val.size() < 64 && alarm(f.bytes, now, parsed, include_disabled);
    })) return false;
    for (auto& a : parsed.arr_val) alarms.push(std::move(a));
    return true;
}

inline bool append_file(json::Value& alarms, const std::tm& now, const char* filename = path, bool include_disabled = false) {
    std::ifstream in(filename, std::ios::binary | std::ios::ate);
    const auto size = in.tellg();
    if (!in || size < 0 || size > std::streamoff(max_bytes)) return false;
    std::string data(static_cast<size_t>(size), '\0');
    in.seekg(0);
    if (!in.read(data.data(), data.size()) || in.peek() != EOF) return false;
    return append(data, now, alarms, include_disabled);
}

} // namespace openstation::native_alarms
