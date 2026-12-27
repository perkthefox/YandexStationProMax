#include "config.hpp"
#include "test_directory.hpp"
#include "hw/tv_power_policy.hpp"
#include "assistant/assistant_voices.hpp"
#include "assistant/assistant_personalization.hpp"
#include <cassert>
#include <string>
#include <vector>

namespace {

void assert_contains(const std::string& hay, const std::string& needle) {
    assert(hay.find(needle) != std::string::npos);
}

void assert_not_contains(const std::string& hay, const std::string& needle) {
    assert(hay.find(needle) == std::string::npos);
}

} // namespace

int main() {
    using namespace openstation;

    DaemonConfig defaults;
    {
        TestDirectory temp("settings");
        DaemonConfig live;
        live.path = temp.path() + "/settings.json";
        assert(live.save());
        auto candidate = live;
        candidate.setup_completed = true;
        // Simulate a failed write without changing disk space or permissions.
        assert(std::filesystem::create_directory(live.path + ".tmp"));
        assert(!live.commit(candidate));
        assert(!live.setup_completed && live.load() && !live.setup_completed);
        assert(std::filesystem::remove(live.path + ".tmp"));
        assert(live.commit(candidate));
        assert(live.setup_completed && live.load() && live.setup_completed);
        candidate.setup_completed = false;
        assert(std::filesystem::create_directory(live.path + ".tmp"));
        assert(!live.commit(candidate));
        assert(live.setup_completed && live.load() && live.setup_completed);
    }
    for (const auto& voice : voices_for("gemini")) {
        DaemonConfig c, copy;
        c.assistant.voice_name = voice.id;
        c.sanitize_and_validate();
        copy.from_json(c.to_json());
        copy.sanitize_and_validate();
        assert(copy.assistant.voice_name == voice.id);
    }
    AudioConfig a;
    assert(a.output_route == "speakers");
    AudioConfig::tv_on = true;
    assert(a.effective_route() == "speakers");
    AudioConfig::jack_inserted = true;
    assert(a.effective_route() == "headphones");
    a.output_route = "auto";
    assert(a.effective_route() == "headphones");
    AudioConfig::jack_inserted = false;
    assert(a.effective_route() == "hdmi");
    AudioConfig::tv_on = false;
    assert(a.effective_route() == "speakers");
    TvPowerPolicy power;
    // The HDMI cable can stay connected while a CEC-less TV is asleep.
    assert(power.active(1, true, true, 1, false, false));
    assert(!power.active(1, true, true, 1, false, true));
    assert(!power.active(1, true, true, -1, true, true));
    assert(power.active(2, true, true, 1, false, false));
    const std::string report = " <Report Power Status> src: 0, dst: 4, params: 0";
    power.observe("[R] time=1" + report + "0", 1, true);
    assert(!power.active(2, true, true, 0, false));
    power.observe("[R] time=2" + report + "0", 10);
    assert(power.active(12, true, true, 0, false));
    assert(!power.active(12, false, true, 1, true));
    power.observe("[R] time=2" + report + "0", 12000);
    assert(power.active(14000, true, true, -1, false));
    assert(!power.active(26000, true, true, -1, false));
    power.observe("[R] time=3" + report + "1", 27000);
    assert(!power.active(27100, true, true, 1, true));
    power.observe("[T] time=4" + report + "0", 28000);
    assert(!power.active(28000, true, true, 1, false));
    // AV Receiver (CEC logical address 5) standby pass-through & HPD bounce immunity:
    {
        TvPowerPolicy avr;
        const std::string avr_rep = " <Report Power Status> src: 5, dst: 4, params: 0";
        avr.observe("[R] time=10" + avr_rep + "0", 1000);
        assert(avr.active(1500, true, true, 1, false));
        // Station enters sleep -> latch_standby + AVR briefly drops HPD then re-asserts HPD in standby pass-through
        avr.latch_standby(2000);
        assert(!avr.active(2100, true, true, 1, true));
        avr.on_hpd_lost();
        assert(!avr.active(4500, true, true, 1, true));
        // AVR reports Standby (params: 01) -> stays on speakers
        avr.observe("[R] time=11" + avr_rep + "1", 4800);
        assert(!avr.active(5000, true, true, 1, true));
        // External remote wakes AVR/TV >3.5s after standby -> params: 00 unlatches standby and restores HDMI
        avr.observe("[R] time=12" + avr_rep + "0", 7000);
        assert(avr.active(7100, true, true, 1, false));
        // Incoming CEC <Standby> broadcast latches standby immediately
        avr.observe("[R] time=13 <Standby> src: 5, dst: 15", 9000);
        assert(!avr.active(9100, true, true, 1, true));
    }
    // Baseline pre-boot CEC history must NOT poison ever_saw_cec on TVs that don't answer 8F promptly,
    // and an "on" report suppressed inside the 3.5s standby guard window must still unlatch afterwards.
    {
        TvPowerPolicy tv;
        const std::string tv_rep = " <Report Power Status> src: 0, dst: 4, params: 0";
        tv.observe("[R] time=1" + tv_rep + "0", 100, true);
        assert(!tv.ever_saw_cec);
        assert(tv.active(200, true, true, 1, false));
        tv.observe("[R] time=2" + tv_rep + "0", 1000);
        assert(tv.ever_saw_cec);
        assert(tv.active(1200, true, true, 0, false));
        tv.latch_standby(2000);
        tv.observe("[R] time=3" + tv_rep + "0", 3000); // <3.5s after latch: stays suppressed
        assert(!tv.active(3100, true, true, 1, true));
        tv.observe("[R] time=3" + tv_rep + "0", 6000); // same line re-evaluated after >3.5s: unlatches!
        assert(tv.active(6100, true, true, 1, false));
    }
    assert(defaults.assistant.agent_mode == true);
    assert(defaults.assistant.voice_barge_in_mode == "commands");
    const auto parse_patch = [](const char* text) {
        json::Value value;
        assert(json::Parser::parse(text, value));
        return value;
    };
    {
        DaemonConfig buttons, restored;
        buttons.from_json(parse_patch(R"({"input":{"rotaryStep":2}})"));
        buttons.sanitize_and_validate();
        assert(buttons.input.action_short == "assistant");
        assert(buttons.input.remote_short == "assistant");
        assert(buttons.input.action_long == "setup_wizard");
        assert(buttons.input.remote_long == "setup_wizard");
        assert(buttons.input.remote_double == "play_pause");
        buttons.from_json(parse_patch(R"({"input":{"actionLong":"led_cycle","remoteLong":"next"}})"));
        buttons.sanitize_and_validate();
        restored.from_json(buttons.to_json());
        restored.sanitize_and_validate();
        assert(restored.input.action_long == "led_cycle");
        assert(restored.input.remote_long == "next");
        restored.from_json(parse_patch(R"({"input":{"actionLong":"setup_wizard","remoteLong":"push_to_talk"}})"));
        restored.sanitize_and_validate();
        assert(restored.input.action_long == "setup_wizard");
        assert(restored.input.remote_long == "push_to_talk");
        restored.from_json(parse_patch(R"({"input":{"actionLong":"push_to_talk","remoteLong":"invalid","remoteDouble":"setup_wizard"}})"));
        restored.sanitize_and_validate();
        assert(restored.input.action_long == "setup_wizard");
        assert(restored.input.remote_long == "setup_wizard");
        assert(restored.input.remote_double == "setup_wizard");
    }
    assert(defaults.assistant.quick_music_commands);
    defaults.from_json(parse_patch(R"({"assistant":{"quickMusicCommands":false}})"));
    DaemonConfig music_settings;
    music_settings.from_json(defaults.to_json());
    assert(!music_settings.assistant.quick_music_commands);
    // Modes survive save/load for both backends; unrelated patches preserve them.
    for (const char* provider : {"openai", "gemini"}) {
        for (const char* mode : {"full", "commands", "off"}) {
            DaemonConfig c;
            json::Value patch = json::Value::make_obj();
            patch["assistant"]["mode"] = json::Value::make_str(provider);
            patch["assistant"]["voiceBargeInMode"] = json::Value::make_str(mode);
            patch["assistant"]["voiceBargeIn"] = json::Value::make_bool(false);
            c.from_json(patch);
            c.sanitize_and_validate();
            assert(c.assistant.voice_barge_in_mode == mode);
            assert(c.assistant.voice_commands_enabled() == (std::string(mode) != "off"));
            assert(c.assistant.full_voice_barge_in() == (std::string(mode) == "full"));
            DaemonConfig restored;
            restored.from_json(c.to_json());
            restored.sanitize_and_validate();
            assert(restored.assistant.voice_barge_in_mode == mode);
            restored.from_json(parse_patch(R"({"assistant":{"followUpSec":5}})"));
            assert(restored.assistant.voice_barge_in_mode == mode);
        }
    }
    {
        DaemonConfig c;
        c.from_json(parse_patch(R"({"assistant":{"voiceBargeIn":false}})"));
        assert(c.assistant.voice_barge_in_mode == "off");
        c.from_json(parse_patch(R"({"assistant":{"voiceBargeIn":true}})"));
        assert(c.assistant.voice_barge_in_mode == "commands");
        c.from_json(parse_patch(R"({"assistant":{"voiceBargeInMode":"invalid"}})"));
        c.sanitize_and_validate();
        assert(c.assistant.voice_barge_in_mode == "commands");
    }
    assert(defaults.network.wifi_adb_enabled == true);
    assert(defaults.assistant.gemini_model == "gemini-4-live");
    assert(defaults.assistant.agent_orchestrator == true);
    assert(defaults.assistant.agent_model == "gemini-3.6-flash");
    assert(defaults.assistant.wake_phrase == "alisa");
    assert(defaults.led_screen.visualizer_style == "pulse_bars");

    {
        for (const char* mode : {"off", "clock", "face", "text", "spectrum", "snake"}) {
            DaemonConfig mc;
            json::Value patch = json::Value::make_obj();
            patch["ledScreen"]["mode"] = json::Value::make_str(mode);
            mc.from_json(patch);
            mc.sanitize_and_validate();
            assert(mc.led_screen.mode == mode);
        }
        for (const char* style : {"matrix", "bold", "yandex1", "yandex2", "yandex3"}) {
            DaemonConfig cc;
            json::Value patch = json::Value::make_obj();
            patch["ledScreen"]["clockStyle"] = json::Value::make_str(style);
            cc.from_json(patch);
            cc.sanitize_and_validate();
            assert(cc.led_screen.clock_style == style);
        }
    }
    // Supported visualizer styles survive validation; unknown styles fall back.
    const std::vector<std::string> valid_vis = {
        "pulse_bars", "beat_wave", "bass_nova", "mirror_meter", "spark_burst", "vu_plasma", "track_title",
        "stock_wave", "stock_pads", "stock_bricks", "stock_fluid"
    };
    for (const auto& style : valid_vis) {
        DaemonConfig vc;
        json::Value patch = json::Value::make_obj();
        patch["ledScreen"]["visualizerStyle"] = json::Value::make_str(style);
        vc.from_json(patch);
        vc.sanitize_and_validate();
        assert(vc.led_screen.visualizer_style == style);
    }
    for (const char* legacy : {"dots", "nexus", "specterr", "particles", "bars", "wave", "fireflies", "aurora", "matrix", "anomaly", "bad"}) {
        DaemonConfig vc;
        json::Value patch = json::Value::make_obj();
        patch["ledScreen"]["visualizerStyle"] = json::Value::make_str(legacy);
        vc.from_json(patch);
        vc.sanitize_and_validate();
        assert(vc.led_screen.visualizer_style == "pulse_bars");
    }

    // Default gemini-4-live when unset, while preserving explicit model overrides (bounded to 96 bytes).
    {
        DaemonConfig mc;
        mc.assistant.gemini_model.clear();
        mc.sanitize_and_validate();
        assert(mc.assistant.gemini_model == "gemini-4-live");

        mc.assistant.gemini_model = "gemini-2.5-flash";
        mc.sanitize_and_validate();
        assert(mc.assistant.gemini_model == "gemini-2.5-flash");

        json::Value patch = json::Value::make_obj();
        patch["assistant"]["geminiModel"] = json::Value::make_str("gemini-2.0-flash-exp");
        mc.from_json(patch);
        mc.sanitize_and_validate();
        assert(mc.assistant.gemini_model == "gemini-2.0-flash-exp");
    }

    // All voices map deterministically to female vs male grammatical gender.
    for (const char* mv : {"Puck", "Charon", "Fenrir", "Orus"}) assert(is_male_voice_name(mv));
    for (const char* fv : {"Aoede", "Kore", "Leda", "Zephyr"}) assert(!is_male_voice_name(fv));

    // All 3 personality presets x preset names x custom names x male/female voices.
    const std::string prompt_universal = defaults.assistant.system_prompt;
    const std::string prompt_concise =
        "Ты — голосовой ассистент Алиса на Станции Макс. Отвечай максимально кратко и по делу на русском языке (1-2 предложения), сразу выполняй команды управления музыкой, громкостью, ТВ, подсветкой и поиском через доступные инструменты.";
    const std::string prompt_witty =
        "Ты — весёлая и остроумная Алиса на Станции Макс. Общайся по-русски тепло, живо и иногда с лёгкой шуткой, оставаясь полезной и используя все встроенные инструменты колонки для музыки, погоды, ТВ и умного дома.";

    const std::vector<std::string> names = {"Алиса", "Джарвис", "Пятница", "Макс", "Вега", "Алёна", "Артём", "Orion"};
    for (const std::string& name : names) {
        // Female voice
        {
            const std::string u = personalize_assistant_system_prompt(prompt_universal, name, false);
            assert_contains(u, "Ты — девушка, голосовая помощница " + name);
            assert_contains(u, "в женском роде («я готова»");
            assert_not_contains(u, "в мужском роде");

            const std::string c = personalize_assistant_system_prompt(prompt_concise, name, false);
            assert_contains(c, "Ты — девушка, голосовая помощница " + name);

            const std::string w = personalize_assistant_system_prompt(prompt_witty, name, false);
            assert_contains(w, "Ты — весёлая и остроумная " + name);
            assert_contains(w, "оставаясь полезной");
            assert_not_contains(w, "оставаясь полезным");
        }
        // Male voice
        {
            const std::string u = personalize_assistant_system_prompt(prompt_universal, name, true);
            assert_contains(u, "Ты — голосовой ассистент " + name);
            assert_contains(u, "в мужском роде («я готов»");
            assert_not_contains(u, "девушка, голосовая помощница");
            assert_not_contains(u, "в женском роде");

            const std::string c = personalize_assistant_system_prompt(prompt_concise, name, true);
            assert_contains(c, "Ты — голосовой ассистент " + name);

            const std::string w = personalize_assistant_system_prompt(prompt_witty, name, true);
            assert_contains(w, "Ты — весёлый и остроумный " + name);
            assert_contains(w, "оставаясь полезным");
            assert_not_contains(w, "весёлая и остроумная");
            assert_not_contains(w, "оставаясь полезной");
        }
    }

    // Blank raw name falls back cleanly to Алиса.
    assert_contains(personalize_assistant_system_prompt(prompt_witty, "   ", true), "Ты — весёлый и остроумный Алиса");

    DaemonConfig config;
    const std::string selected = "Ты — голосовой ассистент Алиса. Отвечай коротко.";
    config.assistant.system_prompt = selected;
    config.assistant.name = "Джарвис";
    config.assistant.gemini_api_key = "secret-gemini-key";
    config.home_assistant.url = "http://192.168.0.5:8123/";
    config.home_assistant.token = "ha-secret-token";
    AlarmEntry al;
    al.id = 1;
    al.time = "07:30";
    al.label = "Подъём";
    al.days = {true, true, true, true, true, false, false};
    al.sound = "chime";
    config.alarms.push_back(al);
    config.sanitize_and_validate();
    assert(config.assistant.system_prompt == selected);
    assert(config.assistant.name == "Джарвис");
    assert(config.home_assistant.url == "http://192.168.0.5:8123");

    DaemonConfig restored;
    restored.from_json(config.to_json());
    restored.sanitize_and_validate();
    assert(restored.assistant.system_prompt == selected);
    assert(restored.assistant.name == "Джарвис");
    {
        DaemonConfig long_config;
        std::string prompt(40957, 'x');
        prompt += "я";
        prompt += "z";
        assert(prompt.size() == 40960);
        long_config.assistant.system_prompt = prompt;
        long_config.sanitize_and_validate();
        assert(long_config.assistant.system_prompt == prompt);
        DaemonConfig roundtrip;
        json::Value parsed;
        assert(json::Parser::parse(long_config.to_json().dump(-1), parsed));
        roundtrip.from_json(parsed);
        assert(roundtrip.assistant.system_prompt == prompt);
        long_config.assistant.system_prompt = std::string(40959, 'x') + "я";
        long_config.sanitize_and_validate();
        assert(long_config.assistant.system_prompt == std::string(40959, 'x'));
        long_config.assistant.system_prompt = std::string(40961, 'x');
        long_config.sanitize_and_validate();
        assert(long_config.assistant.system_prompt == std::string(40960, 'x'));
    }
    assert(restored.alarms.size() == 1 && restored.alarms[0].time == "07:30");

    // Simulate WebUI saving empty secrets (must preserve existing tokens)
    json::Value empty_secrets = json::Value::make_obj();
    empty_secrets["assistant"]["geminiApiKey"] = json::Value::make_str("");
    empty_secrets["homeAssistant"]["token"] = json::Value::make_str("");
    restored.from_json(empty_secrets);
    assert(restored.assistant.gemini_api_key == "secret-gemini-key");
    assert(restored.home_assistant.token == "ha-secret-token");

    restored.assistant.system_prompt.clear();
    restored.assistant.name.clear();
    restored.sanitize_and_validate();
    assert(!restored.assistant.system_prompt.empty());
    assert(!restored.assistant.name.empty());
    assert(restored.assistant.gemini_model == "gemini-4-live");

    // wakePhrase validation & JSON roundtrip
    {
        DaemonConfig wp;
        json::Value patch = json::Value::make_obj();
        patch["assistant"]["wakePhrase"] = json::Value::make_str("yandex");
        wp.from_json(patch);
        wp.sanitize_and_validate();
        assert(wp.assistant.wake_phrase == "yandex");
        json::Value dumped = wp.to_json();
        assert(dumped.get("assistant") && dumped.get("assistant")->get("wakePhrase") &&
               dumped.get("assistant")->get("wakePhrase")->as_str() == "yandex");

        DaemonConfig wp_rt;
        wp_rt.from_json(dumped);
        wp_rt.sanitize_and_validate();
        assert(wp_rt.assistant.wake_phrase == "yandex");

        patch["assistant"]["wakePhrase"] = json::Value::make_str("unknown_phrase");
        wp_rt.from_json(patch);
        wp_rt.sanitize_and_validate();
        assert(wp_rt.assistant.wake_phrase == "alisa");
    }

    // OpenAI Realtime backend: mode whitelist, per-backend allow-lists, key hygiene.
    {
        DaemonConfig oa;
        assert(oa.assistant.mode == "gemini");
        assert(oa.assistant.openai_model == "gpt-realtime-2.1-mini");
        assert(oa.assistant.openai_voice == "marin");
        assert(oa.assistant.openai_turn_mode == "manual");
        assert(oa.assistant.openai_transcription == true);
        assert(is_voice_mode("openai") && is_voice_mode("gemini"));
        assert(!is_voice_mode("wyoming") && !is_voice_mode("off") && !is_voice_mode("chatgpt"));

        oa.assistant.mode = "openai";
        oa.assistant.openai_model = "gpt-realtime"; // deprecated id
        oa.assistant.openai_voice = "Aoede";        // a Gemini voice in the OpenAI field
        oa.assistant.openai_turn_mode = "auto";
        oa.assistant.openai_proxy_host = "smart-auto"; // Gemini-only sentinel
        oa.assistant.openai_api_key = "Bearer sk-proj-abc\r\nX-Injected: 1\tdef ";
        oa.sanitize_and_validate();
        assert(oa.assistant.mode == "openai");
        assert(oa.assistant.openai_model == "gpt-realtime-2.1-mini");
        assert(oa.assistant.openai_voice == "marin");
        assert(oa.assistant.openai_turn_mode == "manual");
        assert(oa.assistant.openai_proxy_host.empty());

        assert(oa.assistant.openai_api_key == "sk-proj-abcX-Injected:1def");

        oa.assistant.mode = "chatgpt"; // not a backend
        oa.sanitize_and_validate();
        assert(oa.assistant.mode == "gemini");

        // An OpenAI voice id written into the Gemini voice field must never reach the
        // Gemini setup (Gemini rejects unknown voice names).
        DaemonConfig gv;
        gv.assistant.voice_name = "marin";
        gv.sanitize_and_validate();
        assert(gv.assistant.voice_name == "Aoede");
        gv.assistant.voice_name = "puck";
        gv.sanitize_and_validate();
        assert(gv.assistant.voice_name == "Puck");

        // JSON roundtrip + secret preservation + empty-value preservation.
        DaemonConfig rt;
        json::Value patch = json::Value::make_obj();
        patch["assistant"]["mode"] = json::Value::make_str("openai");
        patch["assistant"]["openaiApiKey"] = json::Value::make_str("sk-secret-openai");
        patch["assistant"]["openaiModel"] = json::Value::make_str("gpt-realtime-2.1");
        patch["assistant"]["openaiVoice"] = json::Value::make_str("cedar");
        patch["assistant"]["openaiTranscription"] = json::Value::make_bool(false);
        rt.from_json(patch);
        rt.sanitize_and_validate();
        assert(rt.assistant.mode == "openai");
        assert(rt.assistant.openai_api_key == "sk-secret-openai");
        assert(rt.assistant.openai_model == "gpt-realtime-2.1");
        assert(rt.assistant.openai_voice == "cedar");
        assert(rt.assistant.openai_transcription == false);
        json::Value dumped = rt.to_json();
        const json::Value* ast = dumped.get("assistant");
        assert(ast && ast->get("openaiModel") && ast->get("openaiModel")->as_str() == "gpt-realtime-2.1");
        assert(ast && ast->get("openaiVoice") && ast->get("openaiVoice")->as_str() == "cedar");
        assert(ast && ast->get("openaiApiKey") && ast->get("openaiApiKey")->as_str() == "sk-secret-openai");
        assert(active_voice(rt.assistant) == "cedar");

        json::Value empty = json::Value::make_obj();
        empty["assistant"]["openaiApiKey"] = json::Value::make_str("");
        empty["assistant"]["openaiVoice"] = json::Value::make_str("");
        rt.from_json(empty);
        rt.sanitize_and_validate();
        assert(rt.assistant.openai_api_key == "sk-secret-openai");
        assert(rt.assistant.openai_voice == "cedar");
    }
    // Zigbee config defaults, bounds clamping & JSON roundtrip
    {
        DaemonConfig zb;
        assert(zb.zigbee.enabled == true);
        assert(zb.zigbee.channel == 15);
        assert(zb.zigbee.tx_power_dbm == 8);
        json::Value patch = json::Value::make_obj();
        patch["zigbee"]["enabled"] = json::Value::make_bool(true);
        patch["zigbee"]["channel"] = json::Value::make_int(25);
        patch["zigbee"]["txPowerDbm"] = json::Value::make_int(12);
        zb.from_json(patch);
        assert(zb.zigbee.channel == 25);
        assert(zb.zigbee.tx_power_dbm == 12);

        patch["zigbee"]["channel"] = json::Value::make_int(99);
        patch["zigbee"]["txPowerDbm"] = json::Value::make_int(50);
        zb.from_json(patch);
        assert(zb.zigbee.channel == 26);
        assert(zb.zigbee.tx_power_dbm == 20);
    }

    // Audio captureMode normalization & supported values ("alsa" alias -> "alsa_16ch", "alsa_pcm1")
    {
        DaemonConfig ac;
        json::Value patch = json::Value::make_obj();
        patch["audio"]["captureMode"] = json::Value::make_str("alsa");
        ac.from_json(patch);
        assert(ac.audio.capture_mode == "alsa_16ch");

        patch["audio"]["captureMode"] = json::Value::make_str("alsa_pcm1");
        ac.from_json(patch);
        assert(ac.audio.capture_mode == "alsa_pcm1");

        patch["audio"]["captureMode"] = json::Value::make_str("invalid_mode");
        ac.from_json(patch);
        assert(ac.audio.capture_mode == "aaudio");
    }
    // Canonical modes win over legacy views; a legacy true never opts into full.
    {
        DaemonConfig modes;
        json::Value patch = json::Value::make_obj();
        patch["assistant"]["freeBargeIn"] = json::Value::make_bool(true);
        modes.from_json(patch);
        assert(modes.assistant.voice_barge_in_mode == "commands");
        patch["assistant"]["voiceBargeInMode"] = json::Value::make_str("full");
        patch["assistant"]["voiceBargeIn"] = json::Value::make_bool(false);
        patch["assistant"]["freeBargeIn"] = json::Value::make_bool(false);
        modes.from_json(patch);
        assert(modes.assistant.full_voice_barge_in());
        const auto saved = modes.to_json();
        const auto* ast = saved.get("assistant");
        assert(ast && ast->get("voiceBargeIn")->as_bool() && ast->get("freeBargeIn")->as_bool());
        DaemonConfig roundtrip;
        roundtrip.from_json(saved);
        assert(roundtrip.assistant.voice_barge_in_mode == "full");
        patch = json::Value::make_obj();
        patch["assistant"]["freeBargeIn"] = json::Value::make_bool(false);
        modes.from_json(patch);
        assert(modes.assistant.voice_barge_in_mode == "commands");
        patch["assistant"]["voiceBargeIn"] = json::Value::make_bool(false);
        modes.from_json(patch);
        assert(modes.assistant.voice_barge_in_mode == "off");
    }

}
