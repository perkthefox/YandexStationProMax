#pragma once
#include <string>

namespace openstation {
// `pm path` prints the base APK first and may also list split APKs.
inline std::string base_apk_path_from_pm(const std::string& output) {
    std::string first;
    size_t start = 0;
    while (start < output.size()) {
        size_t end = output.find('\n', start);
        if (end == std::string::npos) end = output.size();
        std::string line = output.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("package:/", 0) == 0) {
            std::string path = line.substr(8);
            if (first.empty()) first = path;
            if (path.size() >= 9 && path.compare(path.size() - 9, 9, "/base.apk") == 0)
                return path;
        }
        start = end + 1;
    }
    return first;
}

inline bool dumpsys_declares_component(const std::string& dumpsys_output,
                                       const std::string& component_suffix) {
    if (dumpsys_output.empty() || component_suffix.empty()) return false;
    return dumpsys_output.find(component_suffix) != std::string::npos;
}

inline constexpr const char* kOpenStationImePkg = "com.openstation.ime";
inline constexpr const char* kOpenStationImeId = "com.openstation.ime/.OpenStationImeService";

inline std::string trim_ascii_ws(const std::string& s) {
    size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    size_t e = s.size();
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
    return s.substr(b, e - b);
}

// Matches a newline- or colon-separated IME list (e.g. `ime list -a -s` or `enabled_input_methods`).
inline bool ime_list_contains(const std::string& list_output, const std::string& ime_id) {
    const std::string target = trim_ascii_ws(ime_id);
    if (target.empty() || list_output.empty()) return false;
    size_t start = 0;
    while (start < list_output.size()) {
        size_t end = list_output.find_first_of("\r\n:", start);
        if (end == std::string::npos) end = list_output.size();
        std::string item = trim_ascii_ws(list_output.substr(start, end - start));
        size_t semi = item.find(';');
        if (semi != std::string::npos) item.resize(semi);
        item = trim_ascii_ws(item);
        if (item == target) return true;
        if (end == list_output.size()) break;
        start = end + 1;
    }
    return false;
}

inline bool is_yaos_keyboard(const std::string& id) {
    return id == "com.yandex.tv.keyboard/.YaOSKeyboardService" ||
           id == "com.yandex.tv.keyboard/com.yandex.tv.keyboard.YaOSKeyboardService";
}

// A platform configuration refresh can reselect the factory IME after boot.
// Leave third-party choices and an explicitly disabled OpenStation IME alone.
inline bool restore_ime_after_cloud_sync(const std::string& current, const std::string& enabled) {
    return is_yaos_keyboard(trim_ascii_ws(current)) && ime_list_contains(enabled, kOpenStationImeId);
}

inline bool should_select_openstation_ime(const std::string& cur_default_ime,
                                          const std::string& all_imes_output) {
    const std::string cur = trim_ascii_ws(cur_default_ime);
    if (cur == kOpenStationImeId) return false;
    if (is_yaos_keyboard(cur)) return ime_list_contains(all_imes_output, kOpenStationImeId);
    if (cur.empty() || cur == "null") return true;
    // Disabled/removed Yandex stock keyboard leaves TV without a working IME
    if (cur.rfind("ru.yandex.androidkeyboard", 0) == 0) return true;
    // If another IME is set but is missing from the system IME registry, switch to OpenStationIME
    if (!all_imes_output.empty() && !ime_list_contains(all_imes_output, cur)) return true;
    return false;
}
}
