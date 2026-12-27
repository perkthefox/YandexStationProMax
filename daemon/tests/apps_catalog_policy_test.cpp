#include "system/apps_catalog_policy.hpp"
#include "system/tv_app_search.hpp"

#include <cassert>

int main() {
    using namespace openstation;

    for (auto app : {"com.perkthefox.station.home","com.perkthefox.station.overlay","com.yandex.io.sdk"})
        assert(is_protected_app_package(app));
    assert(tvapp::section_for("Открой умный дом") == "home");
    assert(tvapp::section_for("маркет") == "market");
    assert(tvapp::section_for("открой радио") == "radio");
    assert(tvapp::section_for("настройки станции") == "settings");
    assert(tvapp::section_for("открой виджеты") == "widgets");
    assert(tvapp::section_for("настройки виджетов") == "widgets");
    assert(tvapp::section_for("пульт") == "remote");
    auto installed = json::Value::make_obj();
    installed["package"] = json::Value::make_str("org.smarttube.stable");
    installed["label"] = json::Value::make_str("SmartTube");
    auto item = json::Value::make_obj();
    item["id"] = json::Value::make_str("com.other.tube");
    item["name"] = json::Value::make_str("SmartTube Classic");
    item["group"] = json::Value::make_str("YouTube");
    item["description"] = json::Value::make_str("Do not return control text to a model.");
    for (auto spoken : {"смарт тюб", "ютуб", "smarttub", "приложение для YouTube", "smarttube",
                        "где посмотреть ролик?", "смарт тюб для телевизора", "видео на ютюбе?"}) {
        tvapp::AppSearch search(spoken);
        search.add(installed,false);
        search.add(item,true);
        const auto hits = search.finish();
        assert(!hits.arr_val.empty() && hits.arr_val.front().get("installed")->as_bool());
        assert(hits.dump(-1).find("Do not return") == std::string::npos);
    }
    {
        const auto builtin = merge_forced_station_apps(json::Value::make_arr());
        tvapp::AppSearch songs("через что слушать песни?");
        tvapp::AppSearch market("где скачать приложение");
        for (const auto& app : builtin.arr_val) { songs.add(app,false); market.add(app,false); }
        assert(songs.finish().arr_val.size() == 1 && songs.finish().arr_val[0].get("package")->as_str() == kVirtualMusicPkg);
        assert(market.finish().arr_val.size() == 1 && market.finish().arr_val[0].get("package")->as_str() == kVirtualMarketPkg);
    }
    tvapp::AppSearch movies("где смотреть фильмы");
    installed["package"] = json::Value::make_str("top.rootu.bylumpa");
    movies.add(installed,false);
    assert(movies.finish().arr_val.size() == 1);
    tvapp::AppSearch not_found("погодный радар");
    not_found.add(item,true);
    assert(not_found.finish().arr_val.empty());
    // 1. Forced market + music entries are always injected first even when cache is empty
    {
        const json::Value merged = merge_forced_station_apps(json::Value::make_arr());
        assert(merged.is_arr());
        assert(merged.arr_val.size() == 2);
        assert(merged.arr_val[0].get("package")->as_str() == kVirtualMarketPkg);
        assert(merged.arr_val[0].get("label")->as_str() == kVirtualMarketLabel);
        assert(merged.arr_val[1].get("package")->as_str() == kVirtualMusicPkg);
    }

    // 2. Duplicate/legacy virtual entries inside cached list are deduped cleanly
    {
        json::Value cached = json::Value::make_arr();
        {
            json::Value legacy_mkt = json::Value::make_obj();
            legacy_mkt["package"] = json::Value::make_str(kVirtualMarketPkg);
            legacy_mkt["label"] = json::Value::make_str("Old Market");
            cached.push(std::move(legacy_mkt));
        }
        {
            json::Value legacy_ym = json::Value::make_obj();
            legacy_ym["package"] = json::Value::make_str("com.openstation.launcher/.YandexMusicActivity");
            legacy_ym["label"] = json::Value::make_str("YM");
            cached.push(std::move(legacy_ym));
        }
        {
            json::Value yt = json::Value::make_obj();
            yt["package"] = json::Value::make_str("org.smarttube.stable");
            yt["label"] = json::Value::make_str("SmartTube");
            cached.push(std::move(yt));
        }

        const json::Value merged = merge_forced_station_apps(cached);
        assert(merged.arr_val.size() == 3);
        assert(merged.arr_val[0].get("package")->as_str() == kVirtualMarketPkg);
        assert(merged.arr_val[1].get("package")->as_str() == kVirtualMusicPkg);
        assert(merged.arr_val[2].get("package")->as_str() == "org.smarttube.stable");
    }

    // 3. Cyrillic UTF-8 & Latin queries resolve to Market cleanly
    assert(is_market_query("Маркет приложений"));
    assert(is_market_query("ОТКРОЙ МАРКЕТ"));
    assert(is_market_query("магазин приложений"));
    assert(is_market_query("OpenStation Apps"));
    assert(is_market_query("com.openstation.market"));
    assert(!is_market_query("SmartTube"));

    // 4. Protected packages include virtual Market/Music IDs
    assert(is_protected_app_package(kVirtualMarketPkg));
    assert(is_protected_app_package(kVirtualMusicPkg));
    assert(is_protected_app_package("com.openstation.launcher"));
    assert(!is_protected_app_package("org.smarttube.stable"));

    return 0;
}
