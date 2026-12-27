#pragma once

#include "utils/json_min.hpp"

#include <algorithm>
#include <cctype>
#include <string>

namespace openstation {

inline constexpr const char* kVirtualMarketPkg = "com.openstation.market";
inline constexpr const char* kVirtualMarketLabel = "Маркет приложений (OPENSTATION APPS)";
inline constexpr const char* kVirtualMusicPkg = "com.openstation.music";
inline constexpr const char* kVirtualMusicLabel = "Яндекс Музыка · Моя волна";

inline std::string fold_ascii_cyrillic_utf8(const std::string& input) {
    std::string out;
    out.reserve(input.size());
    for (size_t i = 0; i < input.size();) {
        const auto c = static_cast<unsigned char>(input[i]);
        if (c < 0x80) {
            out.push_back(static_cast<char>(std::tolower(c)));
            ++i;
            continue;
        }
        if (i + 1 < input.size()) {
            const auto c1 = static_cast<unsigned char>(input[i + 1]);
            // UTF-8 Cyrillic uppercase: А..П (D0 90..9F -> D0 B0..BF), Р..Я (D0 A0..AF -> D1 80..8F), Ё (D0 81 -> D1 91)
            if (c == 0xD0 && c1 >= 0x90 && c1 <= 0x9F) {
                out.push_back(static_cast<char>(0xD0));
                out.push_back(static_cast<char>(c1 + 0x20));
                i += 2;
                continue;
            }
            if (c == 0xD0 && c1 >= 0xA0 && c1 <= 0xAF) {
                out.push_back(static_cast<char>(0xD1));
                out.push_back(static_cast<char>(c1 - 0x20));
                i += 2;
                continue;
            }
            if (c == 0xD0 && c1 == 0x81) {
                out.push_back(static_cast<char>(0xD1));
                out.push_back(static_cast<char>(0x91));
                i += 2;
                continue;
            }
        }
        out.push_back(static_cast<char>(c));
        ++i;
    }
    return out;
}

inline bool is_virtual_market_pkg(const std::string& pkg) {
    return pkg == kVirtualMarketPkg ||
           pkg == "__openstation_apps__" ||
           pkg == "com.openstation.launcher/.MarketActivity" ||
           pkg == "com.openstation.launcher/com.openstation.launcher.MarketActivity";
}

inline bool is_virtual_music_pkg(const std::string& pkg) {
    return pkg == kVirtualMusicPkg ||
           pkg == "__ym__" ||
           pkg == "com.openstation.launcher/.YandexMusicActivity" ||
           pkg == "com.openstation.launcher/com.openstation.launcher.YandexMusicActivity";
}

inline bool is_market_query(const std::string& q) {
    if (is_virtual_market_pkg(q)) return true;
    const std::string low = fold_ascii_cyrillic_utf8(q);
    static constexpr const char* kNeedles[] = {
        "маркет",
        "магазин",
        "market",
        "openstation apps",
        "каталог прилож",
        "установка apk",
        "openstation store"
    };
    for (const char* n : kNeedles) {
        if (low.find(n) != std::string::npos) return true;
    }
    return false;
}

inline bool is_protected_app_package(const std::string& pkg) {
    static constexpr const char* kProtected[] = {
        "com.openstation.launcher",
        "com.openstation.ime",
        "com.perkthefox.station.home",
        "com.perkthefox.station.overlay",
        "com.yandex.io.sdk",
        kVirtualMarketPkg,
        kVirtualMusicPkg,
        "android",
        "com.android.systemui",
        "com.android.settings",
        "com.android.tv.settings",
        "com.android.shell",
        "com.android.providers.settings"
    };
    for (const char* p : kProtected) {
        if (pkg == p) return true;
    }
    return false;
}

inline json::Value merge_forced_station_apps(const json::Value& cached_or_fallback_arr) {
    json::Value out = json::Value::make_arr();
    {
        json::Value mkt = json::Value::make_obj();
        mkt["package"] = json::Value::make_str(kVirtualMarketPkg);
        mkt["label"] = json::Value::make_str(kVirtualMarketLabel);
        out.push(std::move(mkt));
    }
    {
        json::Value ym = json::Value::make_obj();
        ym["package"] = json::Value::make_str(kVirtualMusicPkg);
        ym["label"] = json::Value::make_str(kVirtualMusicLabel);
        out.push(std::move(ym));
    }
    if (cached_or_fallback_arr.is_arr()) {
        for (const auto& item : cached_or_fallback_arr.arr_val) {
            if (!item.is_obj()) continue;
            const std::string pkg = item.get("package") ? item.get("package")->as_str("") : "";
            if (pkg.empty() || is_virtual_market_pkg(pkg) || is_virtual_music_pkg(pkg)) {
                continue;
            }
            out.push(item);
        }
    }
    return out;
}

} // namespace openstation
