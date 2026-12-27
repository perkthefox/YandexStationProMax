// Golden harness for the Gemini Live setup builder.
//
// Compiles the LEGACY AssistantManager::build_setup_json (verbatim snapshot in
// legacy_setup_snapshot.inc) next to the extracted assistant_catalog functions
// compares every legacy field after explicitly checking/projecting only the
// approved catalog additions; the frozen snapshot is unchanged. For fixed
// configs, clock and callback stand-ins, all remaining JSON must match. When a path is given,
// the new output of the default variant is written there as the golden file.
//
// Build & run (from the repo root):
//   python -m ziglang c++ -std=c++17 -O1 -I daemon/src -I daemon/third_party/mbedtls/include \
//       daemon/tests/tools/dump_legacy_setup.cpp daemon/src/assistant/assistant_catalog.cpp \
//       -o <exe>
//   <exe> daemon/tests/golden/gemini_setup_default.json   -> prints GOLDEN OK
// zig's -O1 defines NDEBUG, which would turn every assert below into a no-op.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>

#include "assistant/assistant_catalog.hpp"
#include "assistant/music_reply_policy.hpp"
#include "assistant/information_policy.hpp"
#include "assistant/assistant_personalization.hpp"
#include "assistant/assistant_voices.hpp"
#include "assistant/tool_scheduling_policy.hpp"
#include "config.hpp"
#include "utils/json_min.hpp"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <functional>
#include <initializer_list>
#include <utility>
#include <string>
#include <set>
#include <vector>

namespace openstation {
namespace {

namespace legacy_setup {

// Fixed stand-ins for everything the legacy member function read from its
// surroundings (AssistantCallbacks fields and the system clock).
static const char* const kRuntimeCtx =
    "Текущее состояние колонки:\n"
    "- Местоположение: Казань (указано вручную)\n"
    "- Голос: Puck; стиль часов: classic; стиль визуализатора: pulse_bars\n"
    "- Сейчас играет: Яндекс Музыка — Моя волна\n";
static const char* const kPluginInstr =
    "Дополнительно доступны инструменты плагинов: plugin_my_tool.";
// 2025-01-01 12:00:00 UTC — mid-day so the date is stable in every time zone.
static const std::time_t kFixedNow = 1735732800;

json::Value g_plugin_tools = json::Value::make_arr();

// Callable members so the legacy `if (cb_.get_x)` truthiness test and the call
// both behave exactly as with the real AssistantCallbacks.
struct LegacyCallbacks {
    std::function<std::string()> get_runtime_context = [] { return std::string(kRuntimeCtx); };
    std::function<std::string()> get_plugin_instructions = [] { return std::string(kPluginInstr); };
    std::function<json::Value()> get_plugin_tools = [] { return g_plugin_tools; };
};
LegacyCallbacks cb_;

// AssistantManager::personalize_system_prompt (assistant_manager.cpp @ f6af389)
static std::string personalize_system_prompt(std::string custom_sp,
                                             const std::string& raw_name,
                                             bool is_male_voice) {
    return personalize_assistant_system_prompt(std::move(custom_sp), raw_name, is_male_voice);
}

static std::time_t legacy_fixed_now() { return kFixedNow; }

#if defined(_WIN32)
// localtime_r is POSIX-only; Windows hosts get the equivalent localtime_s.
// (Defined only here: where the POSIX function exists, the snapshot calls it directly.)
static int localtime_r(const std::time_t* t, struct tm* out) {
    return localtime_s(out, t) == 0 ? 0 : 1;
}
#endif

json::Value legacy_build_setup_json(const AssistantConfig& c, bool announcement, bool manual_activity);

#include "legacy_setup_snapshot.inc"

} // namespace legacy_setup

struct Variant {
    const char* label;
    AssistantConfig cfg;
    bool announcement = false;
    bool manual_activity = false;
    bool with_plugin_tool = false;
    bool is_golden = false;
};

std::string first_diff(const std::string& a, const std::string& b) {
    size_t i = 0;
    while (i < a.size() && i < b.size() && a[i] == b[i]) ++i;
    const size_t from = i > 60 ? i - 60 : 0;
    std::string s = "first difference at byte " + std::to_string(i) +
                    " (legacy " + std::to_string(a.size()) + " B, new " + std::to_string(b.size()) + " B)\n";
    s += "  legacy: ..." + a.substr(from, i - from + 60) + "\n";
    s += "  new:    ..." + b.substr(from, i - from + 60) + "\n";
    return s;
}

json::Value stub_plugin_tool() {
    json::Value td = json::Value::make_obj();
    td["name"] = json::Value::make_str("plugin_my_tool");
    td["description"] = json::Value::make_str("Stub plugin tool declaration appended after the built-ins");
    td["behavior"] = json::Value::make_str("BLOCKING");
    json::Value schema = json::Value::make_obj();
    schema["type"] = json::Value::make_str("OBJECT");
    json::Value props = json::Value::make_obj();
    json::Value q = json::Value::make_obj();
    q["type"] = json::Value::make_str("STRING");
    q["description"] = json::Value::make_str("Parameter");
    props["query"] = std::move(q);
    schema["properties"] = std::move(props);
    json::Value req = json::Value::make_arr();
    req.push(json::Value::make_str("query"));
    schema["required"] = std::move(req);
    td["parameters"] = std::move(schema);
    return td;
}

// Explicitly approved additions to the old setup contract. This literal is kept
// independent of the builder: an unrelated prompt change must still fail parity.
constexpr const char* kIntentionalCapabilitiesAddition =
    "\n- Интернет-радио: radio_control(play, query) вызывай ТОЛЬКО если пользователь прямо сказал слово «радио» или назвал конкретную радиостанцию; НЕ используй radio_control для обычной музыки, жанров или подборок вроде «детская музыка» (для них используй music_control). "
    "next/prev переключают станции, stop останавливает радио, open открывает его экран.\n"
    "- Home Assistant: сначала ha_get_states для реальных устройств и состояний, затем ha_call_service для управления. "
    "Для вопросов за период («сколько было ночью», «потребление за вчера/месяц», «минимум/максимум») вызывай ha_get_history или ha_get_statistics. "
    "Для умного дома Яндекса сначала yandex_iot_devices, затем yandex_iot_control по идентификаторам доступных устройств, групп или сценариев. "
    "Локальные сценарии колонки («Дом»): smart_home_scene(action='run', name='...'). "
    "СЦЕНАРИИ БЕЗ ПРЕФИКСА: если пользователь говорит фразу сценария напрямую без слов «выполни сценарий» (например: «Спокойной ночи», «Доброй ночи», «Я дома», «Я ухожу», «Доброе утро», «Кино» или название любой сцены/скрипта), СРАЗУ проверь и запусти соответствующий локальный сценарий (smart_home_scene) и/или сцену/скрипт Home Assistant (ha_get_states -> ha_call_service для scene/script). При «Спокойной ночи» или запуске сценария ответь максимально кратко (например, «Спокойной ночи» или «Готово») и НЕ задавай никаких вопросов для продолжения — колонка сразу уснёт.\n"
    "Встроенный Zigbee: zigbee_list_devices, zigbee_control, zigbee_rename_device (переименование и назначение комнаты) и zigbee_permit_join для сопряжения.\n"
    "Для цветного света Zigbee выбери устройство с supportsColor и передай command=color и rgb в формате #RRGGBB. "
    "Для тёплого или холодного белого используй color_temp на устройствах с supportsColorTemp. "
    "Если имя неоднозначно, уточни устройство.\n"
    "- Spotify: при явно названном сервисе service=spotify. kind задаёт track/album/playlist; "
    "queue_query добавляет в очередь; podcast=true выбирает подкаст; trackTitle и artist сохраняют точные названия. "
    "Ссылку передавай в query целиком; сохраняй слова «мой плейлист» для личных плейлистов. "
    "Не утверждай, что воспроизведение началось, если результат сообщает только открытие приложения.\n";

constexpr const char* kLookAtScreenPromptAddition =
    "снимок экрана ТВ (look_at_screen).\n"
    "- Экран телевизора (look_at_screen): ты МОЖЕШЬ ВИДЕТЬ происходящее на экране ТВ! Если пользователь спрашивает «что сейчас на экране», «что включено», «прочитай текст», «помоги с настройкой/ошибкой» или просит прокомментировать картинку — СРАЗУ вызывай look_at_screen(reason=\"...\") и отвечай по полученному скриншоту и метаданным окна.\n";

const std::set<std::string> kAddedToolNames = {
    "radio_control", "ha_get_states", "ha_call_service", "smart_home_scene",
        "ha_get_history", "ha_get_statistics", "yandex_iot_devices", "yandex_iot_control",
        "zigbee_rename_device", "run_agent", "agent_status", "agent_stop",
    "zigbee_list_devices", "zigbee_control", "zigbee_permit_join",
    "look_at_screen", "new_year_mood", "set_alarm", "play_video"
};

constexpr const char* kPlayVideoInlineAddition = "видео и YouTube на ТВ (play_video), ";
constexpr const char* kPlayVideoPromptAddition =
    "- Видео и YouTube (play_video): для «включи видео» используй play, для «найди» — search. При запросе YouTube станция сама подбирает установленный SmartTube. Не диктуй выдуманную ссылку. Если stage=search_opened, открыт только поиск. Подтверждай конкретный ролик только при playbackVerified=true. Не повторяй запуск без просьбы. Для паузы и перемотки на экране используй manage_apps. Для вопросов о содержимом используй inspect.\n";

constexpr const char* kNewYearPromptAddition =
    "- Новогоднее настроение (new_year_mood): если пользователь просит включить/выключить новогоднее настроение, снег на экране или праздничную атмосферу — вызывай new_year_mood(enabled=true/false, with_music=true), включай праздничный снег и создавай тёплую новогоднюю атмосферу (поздравление, история или зимний факт + музыка).\n";

constexpr const char* kAlarmAndSilentPromptAddition =
    "\n- Будильники и таймер сна (set_alarm, manage_timer): set_alarm(hour, minute, label, music_query, days_csv, morning) ставит будильник в формате 24ч; если просят разбудить музыкой или радио, передай запрос в music_query (например 'моя волна', 'спокойная волна', 'радио Европа Плюс', исполнитель или жанр). Для списка или отмены будильников используй manage_timer(action='list'/'cancel').\n"
    "- Фоновые команды (громкость, музыка, радио, ТВ-пульт, подсветка): вызывай без вступлений и не добавляй 'Сделано' после тихого ответа.\n";

std::set<std::string> checked_strings(const json::Value& values) {
    assert(values.is_arr());
    std::set<std::string> result;
    for (const auto& value : values.arr_val) {
        assert(value.is_str() && result.insert(value.as_str()).second);
    }
    return result;
}

const json::Value& catalog_function(const json::Value& decls, const char* name) {
    assert(decls.is_arr());
    for (const auto& fn : decls.arr_val) {
        if (fn.get("name") && fn.get("name")->as_str() == name) return fn;
    }
    assert(false && "missing required tool");
    static const json::Value absent;
    return absent;
}

const json::Value& catalog_properties(const json::Value& fn) {
    assert(fn.get("parameters") && fn.get("parameters")->is_obj());
    const auto& schema = *fn.get("parameters");
    assert(schema.get("type") && schema.get("type")->as_str() == "OBJECT");
    assert(schema.get("properties") && schema.get("properties")->is_obj());
    return *schema.get("properties");
}

void expect_properties(const json::Value& fn,
                       std::initializer_list<std::pair<const char*, const char*>> fields,
                       std::initializer_list<const char*> required) {
    const auto& props = catalog_properties(fn);
    assert(props.obj_val.size() == fields.size());
    for (const auto& field : fields) {
        const auto* prop = props.get(field.first);
        assert(prop && prop->is_obj() && prop->get("type"));
        assert(prop->get("type")->as_str() == field.second);
        assert(prop->get("description") && !prop->get("description")->as_str().empty());
    }
    std::set<std::string> expected;
    for (const char* key : required) expected.insert(key);
    const auto* actual = fn.get("parameters")->get("required");
    if (expected.empty()) assert(!actual);
    else assert(actual && checked_strings(*actual) == expected);
}

void expect_enum(const json::Value& props, const char* name,
                 std::initializer_list<const char*> ids) {
    assert(props.get(name) && props.get(name)->get("enum"));
    std::set<std::string> expected;
    for (const char* id : ids) expected.insert(id);
    assert(checked_strings(*props.get(name)->get("enum")) == expected);
}

void assert_catalog_contract(const json::Value& decls, bool agent,
                             const char* provider, bool plugin) {
    // Independent union, rather than a count or a comparison to voices_for()/the builder.
    std::set<std::string> expected = {
        "web_search", "get_weather", "fetch_url", "http_request", "get_device_status",
        "system_info", "device_power", "bluetooth_control", "set_volume", "set_eq_preset",
        "set_assistant_voice", "set_assistant_name", "set_styles", "set_location", "manage_memory",
        "set_audio_route", "play_sound", "set_mic_mute", "set_mic_sensitivity", "set_led_ring",
        "set_led_screen", "show_screen_banner", "manage_timer", "tv_hdmi_cec", "remote_control",
        "find_remote", "setup_remote", "type_text", "music_control", "play_video", "manage_apps", "mqtt_publish",
        "draw_led_icon", "look_at_screen", "stop_assistant", "new_year_mood", "set_alarm",
        "radio_control", "ha_get_states", "ha_call_service", "smart_home_scene",
        "ha_get_history", "ha_get_statistics", "yandex_iot_devices", "yandex_iot_control",
        "zigbee_rename_device", "run_agent", "agent_status", "agent_stop",
        "zigbee_list_devices", "zigbee_control", "zigbee_permit_join"
    };
    if (agent) { expected.insert("shell_exec"); expected.insert("adb_exec"); }
    if (plugin) expected.insert("plugin_my_tool");
    std::set<std::string> actual;
    assert(decls.is_arr());
    for (const auto& fn : decls.arr_val) {
        assert(fn.get("name") && actual.insert(fn.get("name")->as_str()).second);
        assert(fn.get("description") && !fn.get("description")->as_str().empty());
        const char* expected_beh = is_non_blocking_tool_name(fn.get("name")->as_str()) ? "NON_BLOCKING" : "BLOCKING";
        if (fn.get("name")->as_str() == "plugin_my_tool") expected_beh = "BLOCKING";
        assert(fn.get("behavior") && fn.get("behavior")->as_str() == expected_beh);
    }
    assert(actual == expected);
    if (plugin) assert(decls.arr_val.back().dump(-1) == stub_plugin_tool().dump(-1));

    expect_properties(catalog_function(decls, "run_agent"),
                      {{"agent","STRING"},{"goal","STRING"},{"background","BOOLEAN"}}, {"agent","goal"});
    expect_enum(catalog_properties(catalog_function(decls, "run_agent")), "agent",
                {"yandex_music","timers","news","adb","screen","web","home","media"});
    expect_properties(catalog_function(decls,"yandex_iot_devices"),
                      {{"device_id","STRING"},{"instance","STRING"}}, {});
    expect_enum(catalog_properties(catalog_function(decls,"yandex_iot_devices")),"instance",
                {"brightness","temperature"});
    for (auto name : {"agent_status","agent_stop"})
        assert(!catalog_function(decls, name).get("parameters"));
    expect_properties(catalog_function(decls, "ha_get_history"),
            {{"entity_id","STRING"},{"start_time","STRING"},{"end_time","STRING"},{"max_points","INTEGER"}}, {"entity_id"});
    expect_properties(catalog_function(decls, "ha_get_statistics"),
            {{"entity_id","STRING"},{"start_time","STRING"},{"end_time","STRING"},{"period","STRING"}}, {"entity_id"});
    expect_properties(catalog_function(decls, "zigbee_rename_device"),
            {{"device","STRING"},{"name","STRING"},{"room","STRING"}}, {"device"});
    expect_properties(catalog_function(decls, "yandex_iot_control"),
            {{"device_id","STRING"},{"scenario_id","STRING"},{"command","STRING"},{"value","NUMBER"},
             {"group_id","STRING"},{"device_ids","ARRAY"},{"instance","STRING"},{"setting","STRING"}}, {});
    expect_enum(catalog_properties(catalog_function(decls, "yandex_iot_control")), "command",
                {"on","off","brightness","temperature","range","mode","toggle","color","color_temp","color_scene","scenario"});
    expect_enum(catalog_properties(catalog_function(decls, "manage_timer")), "mode",
                {"alert","stop_music","sleep"});
    const auto& radio = catalog_function(decls, "radio_control");
    expect_properties(radio, {{"action", "STRING"}, {"query", "STRING"}, {"url", "STRING"},
                            {"open_ui", "BOOLEAN"}}, {"action"});
    expect_enum(catalog_properties(radio), "action", {"play", "search", "pause", "stop", "next", "prev", "list", "open"});
    expect_properties(catalog_function(decls, "ha_get_states"),
                      {{"domain", "STRING"}, {"query", "STRING"}}, {});
    expect_properties(catalog_function(decls, "ha_call_service"),
                      {{"domain", "STRING"}, {"service", "STRING"}, {"entity_id", "STRING"},
                       {"brightness_pct", "INTEGER"}, {"temperature", "NUMBER"}, {"data_json", "STRING"}},
                      {"domain", "service", "entity_id"});
    expect_properties(catalog_function(decls, "smart_home_scene"),
                      {{"action", "STRING"}, {"name", "STRING"}},
                      {});
    expect_enum(catalog_properties(catalog_function(decls, "smart_home_scene")), "action", {"run", "list"});
    assert(!catalog_function(decls, "zigbee_list_devices").get("parameters"));
    const auto& zigbee = catalog_function(decls, "zigbee_control");
    expect_properties(zigbee, {{"device", "STRING"}, {"command", "STRING"}, {"value", "INTEGER"}, {"rgb", "STRING"}},
                      {"device", "command"});
    expect_enum(catalog_properties(zigbee), "command", {"on", "off", "toggle", "brightness", "color", "color_temp", "target_temp", "hvac_mode", "identify", "refresh"});
    expect_properties(catalog_function(decls, "zigbee_permit_join"), {{"seconds", "INTEGER"}}, {"seconds"});
    expect_properties(catalog_function(decls, "look_at_screen"), {{"reason", "STRING"}}, {});
    expect_enum(catalog_properties(catalog_function(decls, "set_led_screen")), "mode",
                {"off", "clock", "text", "spectrum", "snake", "face"});

    expect_enum(catalog_properties(catalog_function(decls, "manage_timer")), "action",
                {"set", "list", "cancel", "stop"});
    expect_properties(catalog_function(decls, "set_alarm"),
                      {{"hour", "INTEGER"}, {"minute", "INTEGER"}, {"label", "STRING"},
                       {"music_query", "STRING"}, {"days_csv", "STRING"}, {"morning", "BOOLEAN"}},
                      {"hour", "minute"});
    expect_properties(catalog_function(decls, "new_year_mood"),
                      {{"enabled", "BOOLEAN"}, {"with_music", "BOOLEAN"}},
                      {});
    const auto& play_vid = catalog_function(decls, "play_video");
    expect_properties(play_vid,
                      {{"query", "STRING"}, {"action", "STRING"}, {"app", "STRING"}},
                      {"query"});
    expect_enum(catalog_properties(play_vid), "action", {"play", "search"});
    const auto& music = catalog_function(decls, "music_control");
    expect_properties(music, {{"action", "STRING"}, {"kind", "STRING"}, {"query", "STRING"},
                             {"podcast", "BOOLEAN"}, {"trackTitle", "STRING"}, {"artist", "STRING"},
                             {"mood", "STRING"}, {"open_ui", "BOOLEAN"}, {"service", "STRING"},
                             {"seconds", "INTEGER"}, {"position_sec", "INTEGER"}, {"mode", "STRING"}}, {"action"});
    const auto& music_props = catalog_properties(music);
    expect_enum(music_props, "action", {"play_my_wave", "play_query", "queue_query", "play_pause", "play", "pause",
                                      "stop", "next", "prev", "like", "dislike", "play_liked", "open", "seek", "status", "shuffle", "shuffle_on", "shuffle_off"});
    expect_enum(music_props, "kind", {"track", "album", "playlist"});
    expect_enum(music_props, "mood", {"any", "energetic", "fun", "calm", "sad"});
    expect_enum(music_props, "mode", {"absolute", "relative"});
    assert(music_props.get("query")->get("description")->as_str() ==
           "Catalog search terms in their original spelling or the full Spotify URI. "
           "For a generic request like «включи детскую музыку», use play_query with query "
           "«детская музыка» and omit trackTitle and artist so the service can choose a playlist. "
           "Keep the words «мой плейлист» when the user asks for one of their own "
           "playlists (e.g. «мой плейлист Дорога»)");
    const auto& voice_props = catalog_properties(catalog_function(decls, "set_assistant_voice"));
    if (std::string(provider) == "openai") {
        expect_enum(voice_props, "voice", {"alloy", "ash", "ballad", "coral", "echo", "sage", "shimmer", "verse", "marin", "cedar"});
    } else {
        assert(std::string(provider) == "gemini");
        expect_enum(voice_props, "voice", {"Leda", "Aoede", "Sulafat", "Kore", "Zephyr", "Autonoe", "Callirrhoe",
                    "Despina", "Achernar", "Erinome", "Gacrux", "Laomedeia", "Pulcherrima", "Vindemiatrix",
                    "Charon", "Puck", "Algenib", "Zubenelgenubi", "Sadachbia", "Fenrir", "Orus", "Achird",
                    "Algieba", "Alnilam", "Enceladus", "Iapetus", "Rasalgethi", "Sadaltager", "Schedar", "Umbriel"});
    }
}

void remove_enum_id(json::Value& property, const char* id) {
    auto& values = property["enum"].arr_val;
    const auto before = values.size();
    values.erase(std::remove_if(values.begin(), values.end(), [&](const json::Value& v) {
        return v.as_str() == id;
    }), values.end());
    assert(values.size() + 1 == before);
}

// By-value projection removes only reviewed changes. Every other legacy byte
// remains protected by the frozen snapshot, including provider-independent tools.
json::Value project_known_additions(json::Value fresh) {
    // The local client owns the 900 ms pause. The server allows an
    // additional 350 ms for delivery of the end marker.
    auto& vad = fresh["setup"]["realtimeInputConfig"]["automaticActivityDetection"];
    if (!vad.get("disabled")) {
        assert(vad.get("silenceDurationMs")->as_int() == 1250);
        assert(vad.get("prefixPaddingMs")->as_int() == 300);
        vad["silenceDurationMs"] = json::Value::make_int(900);
        vad["prefixPaddingMs"] = json::Value::make_int(120);
    }
    auto& text = fresh["setup"]["systemInstruction"]["parts"].arr_val[0]["text"];
    std::string prompt = text.as_str();
    auto remove_expansion = [&](const std::string& begin, const std::string& end,
                                std::initializer_list<const char*> expected) {
        const auto first = prompt.find(begin);
        assert(first != std::string::npos);
        const auto last = prompt.find(end, first + begin.size());
        assert(last != std::string::npos);
        const auto addition = prompt.substr(first,last-first);
        for (auto word : expected) assert(addition.find(word) != std::string::npos);
        prompt.erase(first,last-first);
    };
    remove_expansion(" ТАЙМЕР СНА:", "\n- Фоновые команды", {"stop_music","sleep","manage_timer"});
    remove_expansion("- ОРКЕСТРАТОР АГЕНТОВ АКТИВЕН", "agent_stop.\n",
                     {"agent='timers'","agent='home'","agent='media'","agent_status"});
    prompt.erase(prompt.find("agent_stop.\n"),std::string("agent_stop.\n").size());
    const auto dialogue = prompt.find("- После законченного ответа");
    remove_expansion("- После законченного ответа", "\n- Визуализация задач",
                     {"коротким вопросом","после выполнения всех действий","next/prev"});
    constexpr const char* old_dialogue =
        "- Адаптивный режим диалога: если пользователь дал конкретную команду (громкость, блютуз, таймер, будильник, выключение ТВ, запуск приложения): "
        "сначала обязательно вызови инструмент, затем кратко и естественно подтверди голосом (например: «Сделано», «Таймер на 5 минут запущен») и НЕ задавай лишних вопросов — сессия микрофона автоматически завершится сама. "
        "Исключение: при переключении трека (music_control next/prev) НЕ произноси вообще ничего и завершай ход молча. "
        "Если же пользователь просто разговаривает, задаёт вопросы, рассуждает или просит что-то рассказать — отвечай развёрнуто, поддерживай беседу и продолжай живой диалог.";
    prompt.insert(dialogue, old_dialogue);
    const auto at = prompt.find(kIntentionalCapabilitiesAddition);
    assert(at != std::string::npos);
    prompt.erase(at, std::string(kIntentionalCapabilitiesAddition).size());
    assert(prompt.find(kIntentionalCapabilitiesAddition) == std::string::npos);
    const std::string bluetooth = "- Переключай Bluetooth только по прямой просьбе. Вопрос, цитата, отрицание и подключение к другому устройству не являются командой.\n";
    const auto bt_pos = prompt.find(bluetooth);
    assert(bt_pos != std::string::npos);
    prompt.erase(bt_pos, bluetooth.size());
    const auto app_begin = prompt.find("- Действия внутри приложений");
    const auto app_end = prompt.find('\n', app_begin);
    assert(app_begin != std::string::npos && app_end != std::string::npos);
    const auto app_instructions = prompt.substr(app_begin, app_end-app_begin);
    for (const char* token : {"Кинопоиск", "playbackVerified=true", "select", "inspect", "подписки"})
        assert(app_instructions.find(token) != std::string::npos);
    prompt.erase(app_begin, app_end+1-app_begin);
    const auto pv_inline = prompt.find(kPlayVideoInlineAddition);
    assert(pv_inline != std::string::npos);
    prompt.erase(pv_inline, std::string(kPlayVideoInlineAddition).size());
    const auto pv_block = prompt.find(kPlayVideoPromptAddition);
    assert(pv_block != std::string::npos);
    prompt.erase(pv_block, std::string(kPlayVideoPromptAddition).size());
    const auto look_at = prompt.find(kLookAtScreenPromptAddition);
    assert(look_at != std::string::npos);
    prompt.erase(look_at, std::string(kLookAtScreenPromptAddition).size());
    assert(prompt.find(kLookAtScreenPromptAddition) == std::string::npos);
    constexpr const char* kPlayerAndAlarmInstructions =
        "Указывай оригинальное написание треков и артистов, русские имена и группы пиши кириллицей. "
        "Избранное, любимые треки или «мне нравится» как название подборки -> play_liked. "
        "Для перемотки используй seek с относительным seconds (назад со знаком минус) или абсолютным position_sec, в начало -> position_sec=0. "
        "Если звенит таймер или будильник и пользователь просит остановить звонок, используй manage_timer(action=\"stop\"). ";
    const auto player_at = prompt.find(kPlayerAndAlarmInstructions);
    assert(player_at != std::string::npos);
    prompt.erase(player_at, std::string(kPlayerAndAlarmInstructions).size());
    const auto ny_at = prompt.find(kNewYearPromptAddition);
    assert(ny_at != std::string::npos);
    prompt.erase(ny_at, std::string(kNewYearPromptAddition).size());
    const auto al_at = prompt.find(kAlarmAndSilentPromptAddition);
    assert(al_at != std::string::npos);
    prompt.erase(al_at, std::string(kAlarmAndSilentPromptAddition).size());
    constexpr const char* kExplicitVoicePrompt =
        "- Ты — полноценный ИИ-агент колонки: можешь менять свой голос (set_assistant_voice — СТРОГО ТОЛЬКО по прямой однозначной просьбе пользователя сменить/поменять голос или говорить другим голосом; НИКОГДА не меняй голос самостоятельно, при вопросах о голосе или просьбах говорить громче/тише), "
        "менять своё имя и слово активации (set_assistant_name — СТРОГО ТОЛЬКО по прямой просьбе вроде «тебя теперь зовут Джарвис», «поменяй имя на Пятница»), ";
    constexpr const char* kLegacyVoicePrompt =
        "- Ты — полноценный ИИ-агент колонки: можешь менять свой голос (set_assistant_voice — при запросе поменять голос сразу вызывай инструмент, сессия мгновенно переключится на новый голос), "
        "менять своё имя и слово активации (set_assistant_name — при просьбах вроде «тебя теперь зовут Джарвис», «поменяй имя на Пятница»), ";
    const auto vp_at = prompt.find(kExplicitVoicePrompt);
    assert(vp_at != std::string::npos);
    prompt.replace(vp_at, std::string(kExplicitVoicePrompt).size(), kLegacyVoicePrompt);
    text = json::Value::make_str(prompt);
    // Check the 2.0 additions and ordering before projecting back to legacy vocabulary.
    auto& transcription = fresh["setup"]["inputAudioTranscription"];
    assert(transcription["customVocabulary"].dump(-1) == transcription["adaptationPhrases"].dump(-1));
    auto& phrases = transcription["adaptationPhrases"].arr_val;
    auto remove_after = [&](const char* prior, const char* word) {
        auto it = std::find_if(phrases.begin(), phrases.end(), [word](const auto& v) { return v.as_str() == word; });
        assert(it != phrases.begin() && it != phrases.end() && (it-1)->as_str() == prior);
        phrases.erase(it);
    };
    remove_after("мне нравится", "любимые треки");
    remove_after("избранное", "мне нравится");
    remove_after("Моя волна", "избранное");
    remove_after("останови таймер", "выключи будильник");
    remove_after("выключи таймер", "останови таймер");
    remove_after("поставь", "выключи таймер");
    remove_after("включи", "поставь");
    remove_after("стоп", "хватит");
    remove_after("песня", "музыка");
    remove_after("трек", "песня");
    phrases.push_back(json::Value::make_str("песня"));
    phrases.push_back(json::Value::make_str("музыка"));
    transcription["customVocabulary"] = transcription["adaptationPhrases"];
    if (!fresh["setup"].get("tools")) return fresh; // Announcements have no declarations.
    for (auto& tool : fresh["setup"]["tools"].arr_val) {
        if (!tool.get("functionDeclarations")) continue;
        auto& functions = tool["functionDeclarations"].arr_val;
        for (auto& fn : functions) {
            const auto name = fn.get("name")->as_str();
            if (is_non_blocking_tool_name(name)) {
                fn["behavior"] = json::Value::make_str("BLOCKING");
            }
            if (name == "set_led_screen") remove_enum_id(fn["parameters"]["properties"]["mode"], "face");
            if (name == "set_audio_route") {
                assert(fn["description"].as_str().find("TV power") != std::string::npos);
                fn["description"] = json::Value::make_str("Switch audio output route between built-in speakers, 3.5mm jack headphones, HDMI, both, or auto.");
            }
            if (name == "device_power") {
                assert(fn["description"].as_str().find("tv_hdmi_cec") != std::string::npos);
                fn["description"] = json::Value::make_str("Wake/sleep the TV/display (screen_wake, screen_sleep) or safely restart the openstationd daemon (restart_daemon). Always call action='restart_daemon' when the user asks to restart/reboot the daemon, voice assistant service, or openstationd; never kill openstationd via shell_exec/adb_exec.");
            }
            if (name == "tv_hdmi_cec") {
                assert(fn["description"].as_str().find("without putting the speaker to sleep") != std::string::npos);
                fn["description"] = json::Value::make_str("Power on/off connected TV or control TV volume via HDMI-CEC.");
            }
            if (name == "manage_apps") {
                auto& props = fn["parameters"]["properties"];
                for (const char* action : {"open","play","search","inspect","select","focus","type","key","media_status","pause","resume","stop","next","previous","seek"})
                    remove_enum_id(props["action"], action);
                assert(props["element"]["type"].as_str() == "STRING");
                for (const char* p : {"key","query","title","image","seconds","relative","element"}) assert(props.obj_val.erase(p) == 1);
                props["app"]["description"] = json::Value::make_str("App display name or Android package name (for launch or close)");
                fn["description"] = json::Value::make_str("List installed TV apps, launch an app, force-close an app, or open a URL on the connected TV.");
            }
            if (name == "get_weather") {
                auto& days = fn["parameters"]["properties"]["days"]["description"];
                assert(days.as_str() == "Forecast days 1..5 (default 3)");
                days = json::Value::make_str("Forecast days 1..3 (default 3)");
            }
            if (name == "manage_timer") {
                auto& props = fn["parameters"]["properties"];
                assert(props["minutes"]["type"].as_str() == "INTEGER");
                for (auto field : {"at_time","plugin_action","mode"}) assert(props[field]["type"].as_str() == "STRING");
                for (auto field : {"minutes","at_time","plugin_action","mode"}) assert(props.obj_val.erase(field)==1);
                assert(fn["description"].as_str().find("stop_music") != std::string::npos);
                fn["description"] = json::Value::make_str("Set, list, or cancel audible + LED countdown timers/reminders on the speaker.");
                props["label"]["description"] = json::Value::make_str("Optional timer label e.g. Пельмени, Чай");
                props["target"]["description"] = json::Value::make_str("When action='cancel': timer id, label, or 'all'");
                auto& action = fn["parameters"]["properties"]["action"];
                remove_enum_id(action, "stop");
                action["description"] = json::Value::make_str("Timer action");
            }
            if (name == "music_control") {
                auto& props = fn["parameters"]["properties"];
                for (const char* id : {"queue_query", "shuffle", "shuffle_on", "shuffle_off"})
                    remove_enum_id(props["action"], id);
                assert(props.obj_val.erase("position_sec") == 1);
                props["seconds"]["description"] = json::Value::make_str("Seek position/offset in seconds when action=seek");
                for (const char* field : {"kind", "podcast", "trackTitle", "artist"}) assert(props.obj_val.erase(field) == 1);
                props["query"]["description"] = json::Value::make_str("Search query (track title, artist, album) when action='play_query'");
            }
            if (name == "set_assistant_voice") {
                assert(fn["description"].as_str().find("ONLY when the user explicitly asks") != std::string::npos);
                fn["description"] = json::Value::make_str("Change the assistant's voice immediately and seamlessly continue talking in the new voice.");
                json::Value original = json::Value::make_arr();
                for (const char* id : {"Aoede", "Kore", "Leda", "Zephyr", "Puck", "Charon", "Fenrir", "Orus"}) {
                    original.push(json::Value::make_str(id));
                }
                fn["parameters"]["properties"]["voice"]["enum"] = std::move(original);
            }
            if (name == "set_assistant_name") {
                assert(fn["description"].as_str().find("ONLY when the user explicitly asks") != std::string::npos);
                fn["description"] = json::Value::make_str("Rename the assistant and optionally update the wake-word activation phrase immediately.");
            }
        }
        const auto before = functions.size();
        functions.erase(std::remove_if(functions.begin(), functions.end(), [](const json::Value& fn) {
            return kAddedToolNames.count(fn.get("name")->as_str()) != 0;
        }), functions.end());
        assert(functions.size() + kAddedToolNames.size() == before);
    }
    return fresh;
}


// New pipeline: the exact call sequence the session worker will use.
json::Value new_setup(const AssistantConfig& c,
                      bool announcement,
                      bool manual_activity,
                      const json::Value& plugin_tools) {
    const bool male = is_male_voice(c.voice_name, "gemini");
    const std::string sys_text = build_system_prompt_text(c, male, legacy_setup::kRuntimeCtx,
                                                          legacy_setup::kPluginInstr, legacy_setup::kFixedNow);
    const json::Value decls = build_tool_decls(c, "gemini", plugin_tools);
    return build_gemini_setup(c, announcement, manual_activity, sys_text, decls);
}

} // namespace
} // namespace openstation

int main(int argc, char** argv) {
    using namespace openstation;
    std::setvbuf(stdout, nullptr, _IONBF, 0); // keep the report visible if a check aborts
    const char* golden_path = argc > 1 ? argv[1] : nullptr;

    AssistantConfig fixed; // defaults + the non-default fields from the task
    fixed.name = "Джарвис";
    fixed.voice_name = "Puck";
    fixed.google_search = true;
    fixed.agent_mode = true;
    fixed.vad_silence_ms = 900;
    fixed.memory_notes = {"Любит рок-музыку", "Город: Казань"};

    AssistantConfig stock = AssistantConfig();

    AssistantConfig female = AssistantConfig(); // female voice, no search, no agent mode, remote VAD
    female.name = "  ";                        // blank name -> Алиса
    female.voice_name = "Aoede";
    female.google_search = false;
    female.agent_mode = false;

    AssistantConfig blank_voice = AssistantConfig(); // empty voice -> Aoede in speechConfig
    blank_voice.voice_name = "";

    std::vector<Variant> variants = {
        {"default  (announcement=false, manual_activity=false)", fixed, false, false, false, true},
        {"announce (announcement=true)", fixed, true, false, false, false},
        {"remote   (manual_activity=true)", fixed, false, true, false, false},
        {"plugin   (one plugin tool appended)", fixed, false, false, true, false},
        {"stock    (defaults)", stock, false, false, false, false},
        {"female   (Алиса, Aoede, no search, no agent)", female, false, false, false, false},
        {"novoice  (empty voice_name)", blank_voice, false, false, false, false},
    };

    AssistantConfig alternate_model = fixed;
    alternate_model.gemini_model = "gemini-2.5-flash-native-audio-preview";
    variants.push_back({"configured Gemini model", alternate_model});
    AssistantConfig prefixed_model = fixed;
    prefixed_model.gemini_model = "models/gemini-2.5-flash-native-audio-preview";
    variants.push_back({"prefixed Gemini model", prefixed_model});
    AssistantConfig empty_model = fixed;
    empty_model.gemini_model.clear();
    variants.push_back({"empty Gemini model fallback", empty_model});

    int failures = 0;
    std::string golden;
    for (const Variant& v : variants) {
        json::Value plugin_tools = json::Value::make_arr();
        if (v.with_plugin_tool) plugin_tools.push(stub_plugin_tool());
        legacy_setup::g_plugin_tools = plugin_tools; // the legacy code reads the same stub

        json::Value legacy = legacy_setup::legacy_build_setup_json(v.cfg, v.announcement, v.manual_activity);
        // Intentional policy addition: retain byte parity for every other setup field.
        auto& legacy_text = legacy["setup"]["systemInstruction"]["parts"].arr_val[0]["text"];
        legacy_text = json::Value::make_str(legacy_text.as_str() + kMusicReplyInstructions + kInformationPolicy);
        // The common grounded search replaces the RSS implementation; other tools stay identical.
        if (legacy["setup"].get("tools")) {
            for (auto& tool : legacy["setup"]["tools"].arr_val) {
                if (!tool.get("functionDeclarations")) continue;
                for (auto& fn : tool["functionDeclarations"].arr_val) {
                    if (!fn.get("name") || fn.get("name")->as_str() != "web_search") continue;
                    fn["description"] = json::Value::make_str(kWebSearchDescription);
                    fn["parameters"]["properties"]["query"]["description"] = json::Value::make_str("Full user question for web search. Preserve the user's exact names and entities; do not guess translations or replace them.");
                }
            }
        }
        const json::Value fresh = new_setup(v.cfg, v.announcement, v.manual_activity, plugin_tools);
        std::string expected_model = v.cfg.gemini_model.empty() ? "gemini-4-live" : v.cfg.gemini_model;
        if (expected_model.rfind("models/", 0) != 0) expected_model = "models/" + expected_model;
        legacy["setup"]["model"] = json::Value::make_str(expected_model);
        const auto actual_catalog = build_tool_decls(v.cfg, "gemini", plugin_tools);
        assert_catalog_contract(actual_catalog, v.cfg.agent_mode, "gemini", v.with_plugin_tool);
        const json::Value projected = project_known_additions(fresh);
        const std::string a = legacy.dump(-1);
        const std::string b = projected.dump(-1);
        if (a != b) {
            std::printf("MISMATCH %s\n%s", v.label, first_diff(a, b).c_str());
            ++failures;
            continue;
        }
        if (v.is_golden) golden = fresh.dump(-1);
        std::printf("MATCH    %s (%zu bytes)\n", v.label, b.size());
    }

    // Envelope and expanded catalog assertions, independent of legacy remainder parity.
    {
        // Names of the functionDeclarations entry wherever it sits in tools[].
        auto decl_names = [](const json::Value& setup) {
            std::vector<std::string> names;
            for (const auto& t : setup.get("tools")->arr_val) {
                const json::Value* fd = t.get("functionDeclarations");
                if (!fd) continue;
                for (const auto& d : fd->arr_val) names.push_back(d.get("name") ? d.get("name")->as_str() : "");
            }
            return names;
        };
        auto has = [](const std::vector<std::string>& v, const char* n) {
            return std::find(v.begin(), v.end(), n) != v.end();
        };

        const json::Value fresh = new_setup(fixed, false, false, json::Value::make_arr());
        assert(fresh.is_obj() && fresh.obj_val.size() == 1 && fresh.get("setup") && fresh.get("setup")->is_obj());
        const json::Value* s = fresh.get("setup");
        assert(s->get("model")->as_str() == "models/gemini-4-live");
        assert(s->get("tools")->is_arr() && s->get("tools")->arr_val.size() == 2); // googleSearch + functionDeclarations
        assert(s->get("tools")->arr_val[0].get("googleSearch"));
        assert(s->get("realtimeInputConfig")->get("automaticActivityDetection")->get("silenceDurationMs")->as_int() == 1250);
        const std::vector<std::string> names = decl_names(*s);
        assert(names.size() == 54); // 35 original tools plus 19 reviewed additions
        assert(names.front() == "web_search" && names.back() == "zigbee_permit_join");
        assert(has(names, "shell_exec") && has(names, "adb_exec") && has(names, "set_assistant_voice"));
        assert(has(names, "set_alarm") && has(names, "new_year_mood") && has(names, "smart_home_scene") && has(names, "play_video"));
        for (const auto& d : s->get("tools")->arr_val[1].get("functionDeclarations")->arr_val) {
            const char* expected_beh = is_non_blocking_tool_name(d.get("name")->as_str()) ? "NON_BLOCKING" : "BLOCKING";
            assert(d.get("behavior") && d.get("behavior")->as_str() == expected_beh);
        }
        // Gemini union retains the original eight-id prefix and tool description
        for (const auto& d : s->get("tools")->arr_val[1].get("functionDeclarations")->arr_val) {
            if (d.get("name")->as_str() != "set_assistant_voice") continue;
            const json::Value& voice = *d.get("parameters")->get("properties")->get("voice");
            assert(voice.get("description")->as_str() == voice_tool_description("gemini"));
            assert(voice.get("enum")->arr_val.size() == 30);
            assert(voice.get("enum")->arr_val[0].as_str() == "Aoede" && voice.get("enum")->arr_val[7].as_str() == "Orus");
        }

        // announcement -> no tools at all; remote -> VAD disabled
        assert(!new_setup(fixed, true, false, json::Value::make_arr()).get("setup")->get("tools"));
        assert(new_setup(fixed, false, true, json::Value::make_arr())
                   .get("setup")->get("realtimeInputConfig")->get("automaticActivityDetection")->get("disabled")->as_bool());

        // no google search -> only functionDeclarations; no agent mode -> no shell/adb
        const json::Value f2 = new_setup(female, false, false, json::Value::make_arr());
        const json::Value* s2 = f2.get("setup");
        assert(s2->get("tools")->arr_val.size() == 1 && s2->get("tools")->arr_val[0].get("functionDeclarations"));
        const std::vector<std::string> names2 = decl_names(*s2);
        assert(names2.size() == 52 && !has(names2, "shell_exec") && !has(names2, "adb_exec"));
        assert(s2->get("realtimeInputConfig")->get("automaticActivityDetection")->get("silenceDurationMs")->as_int() == 1250);

        // Plugin tools are appended after the full built-in union, verbatim
        const json::Value f3 = new_setup(fixed, false, false, [&] { json::Value a = json::Value::make_arr(); a.push(stub_plugin_tool()); return a; }());
        const std::vector<std::string> names3 = decl_names(*f3.get("setup"));
        assert(names3.size() == 55 && names3.back() == "plugin_my_tool");

        // Provider switch: only set_assistant_voice differs (10 OpenAI ids, table description).
        const json::Value g_decls = build_tool_decls(fixed, "gemini", json::Value::make_arr());
        const json::Value o_decls = build_tool_decls(fixed, "openai", json::Value::make_arr());
        assert(g_decls.arr_val.size() == o_decls.arr_val.size());
        assert_catalog_contract(g_decls, true, "gemini", false);
        assert_catalog_contract(o_decls, true, "openai", false);
        for (const char* provider : {"gemini", "openai"}) {
            auto c = fixed; c.mode = provider;
            const auto prompt = build_system_prompt_text(c, true, legacy_setup::kRuntimeCtx,
                legacy_setup::kPluginInstr, legacy_setup::kFixedNow);
            assert(prompt.find(kIntentionalCapabilitiesAddition) != std::string::npos);
            assert(prompt.find(kMusicReplyInstructions) != std::string::npos);
            assert(prompt.find(kInformationPolicy) != std::string::npos);
        }
        assert(new_setup(alternate_model, false, false, json::Value::make_arr()).get("setup")->get("model")->as_str()
               == "models/gemini-2.5-flash-native-audio-preview");
        assert(new_setup(prefixed_model, false, false, json::Value::make_arr()).get("setup")->get("model")->as_str()
               == "models/gemini-2.5-flash-native-audio-preview");
        assert(new_setup(empty_model, false, false, json::Value::make_arr()).get("setup")->get("model")->as_str()
               == "models/gemini-4-live");
        size_t voice_idx = g_decls.arr_val.size();
        for (size_t i = 0; i < g_decls.arr_val.size(); ++i) {
            if (g_decls.arr_val[i].get("name")->as_str() == "set_assistant_voice") voice_idx = i;
            else assert(g_decls.arr_val[i].dump(-1) == o_decls.arr_val[i].dump(-1));
        }
        assert(voice_idx < g_decls.arr_val.size());
        const json::Value& o_voice = *o_decls.arr_val[voice_idx].get("parameters")->get("properties")->get("voice");
        assert(o_voice.get("description")->as_str() == voice_tool_description("openai"));
        assert(o_voice.get("enum")->arr_val.size() == voices_for("openai").size());
        for (size_t i = 0; i < voices_for("openai").size(); ++i) {
            assert(o_voice.get("enum")->arr_val[i].as_str() == voices_for("openai")[i].id);
        }
        // Everything but the "voice" property is byte-identical between providers.
        json::Value g_fn = g_decls.arr_val[voice_idx];
        json::Value o_fn = o_decls.arr_val[voice_idx];
        g_fn["parameters"]["properties"].obj_val.erase("voice");
        o_fn["parameters"]["properties"].obj_val.erase("voice");
        assert(g_fn.dump(-1) == o_fn.dump(-1));
        // Gender helper routes by provider.
        assert(is_male_voice("Puck", "gemini") && !is_male_voice("Puck", "openai"));
        assert(is_male_voice("cedar", "openai") && !is_male_voice("marin", "openai"));
        assert(!is_male_voice("marin", nullptr));
    }

    if (golden_path) {
        FILE* f = std::fopen(golden_path, "wb");
        if (!f) {
            std::printf("cannot write %s\n", golden_path);
            return 2;
        }
        std::fwrite(golden.data(), 1, golden.size(), f);
        std::fputc('\n', f);
        std::fclose(f);
        std::printf("wrote %s (%zu bytes + newline)\n", golden_path, golden.size());
    }

    if (failures) {
        std::printf("GOLDEN FAILED (%d mismatch)\n", failures);
        return 1;
    }
    std::printf("GOLDEN OK\n");
    return 0;
}
