#pragma once

#include "assistant/assistant_catalog.hpp"
#include <string_view>

namespace openstation::native_alarm_sound {

inline constexpr char kName[] = "set_native_alarm_sound";
inline constexpr char kVolume[] = "set_native_alarm_volume";
inline constexpr char kSettings[] = "/data/user/0/com.yandex.io.sdk/files/data/data/alarmSoundSettings.dat";
inline constexpr char kInstructions[] =
    "\n- Громкость будильника меняется независимо от общей и от наличия будильников. "
    "Для неё вызывай только set_native_alarm_volume(percent). Уровни 1–10 без единиц умножь на 10. "
    "Для «громкость будильника 10» передай 100. Явные проценты и 11–100 передавай как есть. "
    "Не вызывай для этого set_volume, manage_timer и set_alarm.\n"
    "\n- Изменить мелодию будильника на этой колонке (например «поставь шум моря на будильник») — "
    "только set_native_alarm_sound(action='set', title='шум моря'). Уточни название, если его нет. "
    "Для возврата стандартного сигнала используй action='reset' без title. "
    "Это общая настройка всех существующих и новых будильников Яндекса. "
    "При просьбе изменить только один из них предупреди об этом и дождись согласия. "
    "Не ставь новый будильник, не включай музыку и не меняй расписание при смене звука. "
    "Выполняй без вступления. Подтверди результат кратко. При ошибке сообщи о ней, не повторяй запрос.\n";

inline json::Value declaration() {
    auto p = json::Value::make_obj();
    p["action"] = make_enum_prop("Set a named sound or reset to the standard tone", {"set", "reset"});
    p["title"] = make_prop("STRING", "Only the sound or track title, optionally artist, up to 80 characters. Omit for reset.");
    return make_func_decl(kName,
        "Change the shared Yandex alarm sound on this speaker. For melody changes only, never create, cancel or reschedule alarms.",
        std::move(p), {"action"}, false);
}

inline json::Value volume_declaration() {
    auto p = json::Value::make_obj();
    p["percent"] = make_prop("INTEGER", "Maximum ringing volume in percent (1..100). Bare level 5 means 50%, 10 means 100%.");
    return make_func_decl(kVolume,
        "Set shared Yandex alarm volume independently of speaker volume or scheduled alarms.",
        std::move(p), {"percent"}, false);
}

inline int volume_percent(const json::Value& args) {
    auto* p = args.get("percent");
    if (!p || args.obj_val.size() != 1 || !p->is_num() || p->as_int() != p->as_double()) return -1;
    return p->as_int() >= 1 && p->as_int() <= 100 ? p->as_int() : -1;
}

inline bool valid_args(const json::Value& args) {
    if (!args.is_obj()) return false;
    const auto* action = args.get("action");
    const auto* title = args.get("title");
    if (!action || !action->is_str() || (title && !title->is_str()) ||
        args.obj_val.size() != (title ? 2u : 1u)) return false;
    if (action->as_str() == "reset") return !title || title->as_str().empty();
    if (action->as_str() != "set" || !title) return false;
    const auto name = title->as_str();
    return name.size() <= 320 && !trim_str(name).empty() && name.find('\0') == std::string::npos;
}

// Android's app_process can print linker diagnostics alongside the helper's stdout.
inline bool has_confirmation(std::string_view output) {
    while (!output.empty()) {
        auto end = output.find('\n');
        auto line = output.substr(0, end);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line == "ALARM_SOUND_CONFIRMED") return true;
        if (end == std::string_view::npos) break;
        output.remove_prefix(end + 1);
    }
    return false;
}

inline json::Value result(int status, bool confirmed) {
    using json::Value;
    auto res = Value::make_obj();
    const bool ok = status == 0 && confirmed;
    res["ok"] = Value::make_bool(ok);
    if (ok) {
        res["scope"] = Value::make_str("all_yandex_alarms_on_this_speaker");
        res["confirmed"] = Value::make_bool(true);
    } else {
        res["error"] = Value::make_str(
            status == 3 ? "Уточни только название звука или трека, без времени и команд." :
            status == 2 ? "Штатная служба будильников недоступна на этой колонке." :
                          "Изменение звука будильника не подтверждено. Проверь её в приложении «Дом с Алисой».");
    }
    return res;
}
} // namespace openstation::native_alarm_sound
