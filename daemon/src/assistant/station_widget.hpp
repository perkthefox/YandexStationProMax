#pragma once
#include "assistant/tv_widget.hpp"

namespace openstation::tv_widget {
// Build read-only snapshots from the daemon's own results. Do not copy raw
// response fields, account metadata, alarm IDs or executable timer actions.
inline json::Value snapshot(const std::string& source, const json::Value& data, int volume) {
    using json::Value;
    auto card = Value::make_obj();
    auto& rows = card["items"];
    rows = Value::make_arr();
    const auto text = [](const Value& v, const char* field) {
        const auto* val = v.get(field);
        return val ? val->as_str() : std::string();
    };
    auto add = [&](std::string label, std::string value, std::string detail = "") -> Value& {
        auto row = Value::make_obj();
        row["label"] = Value::make_str(std::move(label));
        row["value"] = Value::make_str(std::move(value));
        if (!detail.empty()) row["detail"] = Value::make_str(std::move(detail));
        rows.push(std::move(row));
        return rows.arr_val.back();
    };
    if (source == "volume") {
        card["title"] = Value::make_str("Громкость");
        card["kind"] = Value::make_str("metric");
        add("Мультимедиа", std::to_string(volume) + "%");
    } else if (source == "apps") {
        const auto* matches = data.get("matches");
        if (!matches || !matches->is_arr()) return {};
        card["title"] = Value::make_str("Приложения");
        card["kind"] = Value::make_str("list");
        if (const auto* complete = data.get("catalogComplete"); complete && !complete->as_bool())
            card["subtitle"] = Value::make_str("Каталог загружен частично");
        for (const auto& app : matches->arr_val) {
            if (!valid_text(app.get("label"),38)) continue;
            const auto* installed = app.get("installed");
            const auto detail = valid_text(app.get("category"),52) ? text(app,"category") : "";
            add(text(app,"label"), installed && installed->as_bool() ? "На ТВ" : "В Маркете", detail);
            if (rows.arr_val.size() == 5) break;
        }
    } else if (source == "weather") {
        const auto* forecast = data.get("forecast");
        if (!forecast || !forecast->is_arr()) return {};
        card["kind"] = Value::make_str("forecast");
        card["title"] = Value::make_str("Прогноз погоды");
        if (valid_text(data.get("city"), 72)) card["subtitle"] = *data.get("city");
        for (const auto& day : forecast->arr_val) {
            const auto date = text(day,"date"), hi = text(day,"maxC"), lo = text(day,"minC");
            if (date.size() != 10 || hi.empty()) continue;
            const auto code = text(day,"conditionCode");
            auto detail = text(day,"dayCondition");
            if (!lo.empty()) detail += (detail.empty() ? "" : " · ") + lo + "°";
            auto& row = add(date.substr(8,2) + "." + date.substr(5,2), hi + "°", detail);
            if (!code.empty()) row["icon"] = Value::make_str(code == "clear" ? "sunny" : code);
            if (rows.arr_val.size() == 5) break;
        }
    } else if (source == "alarms" || source == "timers") {
        const bool alarms = source == "alarms";
        const auto* entries = data.get(source);
        if (!entries || !entries->is_arr()) return {};
        card["title"] = Value::make_str(alarms ? "Будильники" : "Таймеры");
        const auto* complete = data.get("yandexScheduleAvailable");
        if (alarms && (!complete || !complete->as_bool())) return {};
        size_t active = 0;
        for (const auto& item : entries->arr_val) {
            if (item.get("enabled") && !item.get("enabled")->as_bool()) continue;
            if (++active > 5) continue;
            if (alarms) {
                auto where = text(item,"source") == "yandex" ? "Яндекс" : "На колонке";
                std::string detail;
                if (const auto* dates = item.get("dates"); dates && !dates->arr_val.empty())
                    detail = dates->arr_val.front().as_str();
                else if (item.get("weekdaysMon1")) detail = "С повтором";
                add(where, text(item,"time"), detail);
            } else {
                const auto* seconds = item.get("remainingSec");
                if (!seconds) return {};
                const int sec = std::max(0, seconds->as_int());
                const auto label = valid_text(item.get("label"),38) ? text(item,"label") : "Таймер";
                add(label, std::to_string(sec / 60) + " мин " + std::to_string(sec % 60) + " с");
            }
        }
        card["kind"] = Value::make_str(active == 0 ? "metric" : "list");
        if (!active) add(alarms ? "Включено" : "Запущено", "0");
        if (!alarms) card["subtitle"] = Value::make_str("Осталось на момент запроса");
        if (active > 5) card["subtitle"] = Value::make_str("Показано 5 из " + std::to_string(active));
    }
    return card;
}
} // namespace openstation::tv_widget
