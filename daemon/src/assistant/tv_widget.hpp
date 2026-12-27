#pragma once
#include "assistant/assistant_catalog.hpp"
#include <algorithm>
#include <mutex>
#include <chrono>
#include <condition_variable>
#include <cmath>

namespace openstation::tv_widget {
inline constexpr char name[] = "show_tv_widget";
inline constexpr char station[] = "show_station_widget";
inline constexpr char hide[] = "hide_tv_widget";
inline constexpr char instructions[] =
    "\nТолько по просьбе показать на ТВ используй show_station_widget для прогноза, будильников, таймеров, "
    "громкости и поиска приложений (apps, query). Он сам читает данные. Для остальных данных используй show_tv_widget. "
    "График — trend (number задаёт высоту, value с единицами), 2–3 варианта — comparison, "
    "проценты — bars, одно значение — metric, до 5 строк — list. Для прогноза по дням есть forecast. "
    "Не выдумывай данные и не выводи секреты. Объявляй показ только при ok=true. "
    "По просьбе убрать карточку вызови hide_tv_widget.\n";

inline json::Value station_declaration() {
    auto p = json::Value::make_obj();
    p["source"] = make_enum_prop("Read and show current station data", {"weather","alarms","timers","volume","apps"});
    p["query"] = make_prop("STRING", "Apps only. App name or purpose, omit for all installed apps.");
    p["market"] = make_prop("BOOLEAN", "Apps only. Include market suggestions for a query if requested.");
    p["city"] = make_prop("STRING", "Weather only. Omit for station location.");
    p["days"] = make_prop("INTEGER", "Weather only. Number of days from today, 1 to 5.");
    return make_func_decl(station, "Show real station data on TV on explicit request. No separate lookup needed.",
                          std::move(p), {"source"}, false);
}
inline json::Value hide_declaration() {
    return make_func_decl(hide,"Dismiss only the current assistant card on the TV.",
                          json::Value::make_obj(), {}, false);
}

inline json::Value declaration() {
    using json::Value;
    auto p = Value::make_obj();
    p["kind"] = make_enum_prop("Card type", {"metric","list","bars","comparison","trend","forecast"});
    p["title"] = make_prop("STRING", "Short heading, up to 48 characters");
    p["subtitle"] = make_prop("STRING", "Optional context, up to 72 characters");
    auto rows = make_prop("ARRAY","metric: 1. bars, list, forecast: 1-5. comparison: 2-3. trend: 2-12 in order.");
    auto row = Value::make_obj();
    row["type"] = Value::make_str("OBJECT");
    row["properties"]["label"] = make_prop("STRING", "Short row title, up to 38 characters");
    row["properties"]["value"] = make_prop("STRING", "Short text or number with units, up to 24 characters");
    row["properties"]["percent"] = make_prop("INTEGER", "Bar length 0..100. Required for bars.");
    row["properties"]["detail"] = make_prop("STRING", "Optional supporting line up to 52 characters");
    row["properties"]["number"] = make_prop("NUMBER", "Required numeric coordinate for trend, same unit throughout.");
    row["properties"]["icon"] = make_enum_prop("Optional forecast symbol",
        {"sunny","cloudy","partly_cloudy","rain","snow","storm","fog"});
    row["required"] = Value::make_arr();
    row["required"].push(Value::make_str("label"));
    row["required"].push(Value::make_str("value"));
    rows["items"] = std::move(row);
    p["items"] = std::move(rows);
    return make_func_decl(name,"Display a temporary data card on the TV when explicitly asked to show information.",
                          std::move(p), {"kind","title","items"}, false);
}

// Rebuild from plain text fields. Nothing supplied by the model becomes HTML,
// shell arguments, executable code, a URL or persistent launcher configuration.
inline bool valid_text(const json::Value* v, size_t max_chars, bool optional = false) {
    if (!v) return optional;
    if (!v->is_str() || v->str_val.size() > 4 * max_chars) return false;
    size_t chars = 0;
    for (unsigned char c : v->str_val) {
        if (c < 32 || c == '<' || c == '>') return false;
        if ((c & 192) != 128) ++chars;
    }
    return chars <= max_chars && (optional || v->str_val.find_first_not_of(' ') != std::string::npos);
}

class Card {
    using Value = json::Value;
    std::mutex mu_;
    std::condition_variable changed_;
    int64_t expires_ = 0, last_id_ = 0;
    bool shown_ = false, closing_ = false, display_active_;
    void clear_locked() {
        expires_ = 0;
        shown_ = closing_ = false;
        card_ = Value::make_obj();
        card_["active"] = Value::make_bool(false);
        changed_.notify_all();
    }
    Value card_;
public:
    explicit Card(bool active = true) : display_active_(active) {}
    void set_display_active(bool active) {
        std::lock_guard<std::mutex> guard(mu_);
        display_active_ = active;
        if (!active) clear_locked();
    }
    int64_t show(const Value& args, int64_t now_ms) {
        const auto* kind = args.get("kind");
        const auto* rows = args.get("items");
        if (!kind || !valid_text(args.get("title"),48) || !valid_text(args.get("subtitle"),72,true) ||
            !rows || !rows->is_arr()) return 0;
        const auto type = kind->as_str();
        const size_t count = rows->arr_val.size();
        if (type == "trend") {
            if (count < 2 || count > 12) return 0;
        } else if (type == "comparison") {
            if (count < 2 || count > 3) return 0;
        } else if (type == "metric") {
            if (count != 1) return 0;
        } else if ((type != "list" && type != "bars" && type != "forecast") || !count || count > 5)
            return 0;
        auto out = Value::make_obj();
        out["kind"] = *kind;
        out["title"] = *args.get("title");
        if (auto* sub = args.get("subtitle")) out["subtitle"] = *sub;
        out["items"] = Value::make_arr();
        for (const auto& item : rows->arr_val) {
            if (!valid_text(item.get("label"),38) || !valid_text(item.get("value"),24)) return false;
            auto row = Value::make_obj();
            row["label"] = *item.get("label");
            row["value"] = *item.get("value");
            if (const auto* detail = item.get("detail")) {
                if (!valid_text(detail,52,true)) return 0;
                row["detail"] = *detail;
            }
            if (type == "trend") {
                const auto* n = item.get("number");
                if (!n || !n->is_num() || !std::isfinite(n->num_val)) return 0;
                row["number"] = *n;
            }
            if (const auto* icon = item.get("icon"); icon && type == "forecast") {
                const auto i = icon->as_str();
                if (i != "sunny" && i != "cloudy" && i != "partly_cloudy" &&
                    i != "rain" && i != "snow" && i != "storm" && i != "fog") return 0;
                row["icon"] = *icon;
            }
            auto* p = item.get("percent");
            if (p) {
                if (!p->is_num() || !std::isfinite(p->num_val) || p->as_int() != p->as_double() || p->as_int() < 0 || p->as_int() > 100)
                    return false;
                row["percent"] = *p;
            } else if (kind->as_str() == "bars") return false;
            out["items"].push(std::move(row));
        }
        std::lock_guard<std::mutex> guard(mu_);
        if (!display_active_) return 0;
        last_id_ = std::max(now_ms, last_id_ + 1);
        out["id"] = Value::make_int(last_id_);
        out["active"] = Value::make_bool(true);
        expires_ = now_ms + 90000;
        card_ = std::move(out);
        shown_ = closing_ = false;
        changed_.notify_all();
        return last_id_;
    }

    bool event(const Value& body, int64_t now_ms) {
        const auto* id = body.get("id");
        const auto* action = body.get("event");
        if (!id || !action || !id->is_num() || id->as_i64() <= 0 ||
            id->as_i64() != id->num_val) return false;
        std::lock_guard<std::mutex> guard(mu_);
        if (id->as_i64() != last_id_ || now_ms >= expires_) return false;
        if (action->as_str() == "dismissed") clear_locked();
        else if (action->as_str() == "shown" && !closing_) {
            shown_ = true;
            changed_.notify_all();
        } else return false;
        return true;
    }

    // Polling HOME reads active=false, removes the view, then sends dismissed.
    // Always scope acknowledgements and cancellation to one generation.
    int64_t close(int64_t now_ms) {
        std::lock_guard<std::mutex> guard(mu_);
        if (now_ms >= expires_) return 0;
        closing_ = true;
        changed_.notify_all();
        return last_id_;
    }
    template<class Abort>
    bool wait(int64_t id, bool closing, Abort abort, int deadline_ms = 2500) {
        std::unique_lock<std::mutex> lk(mu_);
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(deadline_ms);
        while (id == last_id_ && expires_ && closing == closing_ && !abort()) {
            if (!closing && shown_) return true;
            if (std::chrono::steady_clock::now() >= end) break;
            changed_.wait_for(lk, std::chrono::milliseconds(50));
        }
        if (id != last_id_) return false;
        if (!expires_) return closing;
        if (closing == closing_) clear_locked();
        return false;
    }

    // A visible widget may be identified, never screen-captured. Only return
    // content previously supplied by the assistant to this exact active card.
    Value resolve(Value screen, int64_t now_ms) {
        const auto* id = screen.get("widgetId");
        if (!id || !id->is_num()) return screen;
        auto visible = get(now_ms);
        if (!visible.get("id") || visible.get("id")->as_i64() != id->as_i64()) return screen;
        auto result = Value::make_obj();
        result["ok"] = Value::make_bool(true);
        result["visibleWidget"] = std::move(visible);
        result["appLabel"] = Value::make_str("Главный экран");
        result["imageAttached"] = Value::make_bool(false);
        return result;
    }

    bool visible(int64_t now_ms) {
        std::lock_guard<std::mutex> guard(mu_);
        return now_ms<expires_ && !closing_ && card_.get("active") && card_.get("active")->as_bool();
    }
    Value get(int64_t now_ms) {
        std::lock_guard<std::mutex> guard(mu_);
        if (now_ms >= expires_ && (expires_ != 0 || !card_.get("active"))) clear_locked();
        if (closing_) {
            auto out = Value::make_obj();
            out["active"] = Value::make_bool(false);
            return out;
        }
        return card_;
    }
};
} // namespace openstation::tv_widget
