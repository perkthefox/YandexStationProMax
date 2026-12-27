#include "assistant/listening_deadline.hpp"
#include "assistant/live_helper.hpp"
#include "assistant/wake_input_boundary.hpp"
#include "assistant/dialogue_policy.hpp"
#include "net/http_client.hpp"
#include "assistant/assistant_manager.hpp"
#include "assistant/agent_runner.hpp"
#include "assistant/deepseek_voice.hpp"
#include "assistant/giga_am_asr.hpp"
#include "assistant/short_music_command.hpp"
#include "assistant/artist_request.hpp"
#include "assistant/video_request.hpp"
#include "assistant/volume_command.hpp"
#include "assistant/room_light.hpp"
#include "assistant/compound_command.hpp"
#include "assistant/focus_request.hpp"
#include "assistant/native_alarm_change.hpp"
#include "assistant/command_transcript_gate.hpp"
#include "assistant/assistant_catalog.hpp"
#include "assistant/music_speech_gate.hpp"
#include "assistant/tool_scheduling_policy.hpp"
#include "assistant/voice_stop_policy.hpp"
#include "assistant/alarm_stop_policy.hpp"
#include "assistant/factory_policy.hpp"
#include "assistant/wake_interrupt_policy.hpp"
#include "assistant/assistant_personalization.hpp"
#include "assistant/assistant_intents.hpp"
#include "assistant/wake_recovery_policy.hpp"
#include "assistant/wake_audio_buffer.hpp"
#include "assistant/assistant_voices.hpp"
#include "assistant/gemini_live_parser.hpp"
#include "assistant/openai_realtime.hpp"
#include "assistant/live_turn_policy.hpp"
#include "hw/voice_gain_policy.hpp"
#include "assistant/quiet_speech.hpp"
#include "assistant/tls_ws_client.hpp"
#include "assistant/proxy_selector.hpp"
#include "utils/base64.hpp"
#include "utils/logger.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <fcntl.h>
#include <future>
#include <memory>
#include <unistd.h>

namespace openstation {

namespace {

constexpr const char* kGeminiHost = "generativelanguage.googleapis.com";
constexpr int kGeminiPort = 443;
constexpr const char* kGeminiWsPathPrefix =
    "/ws/google.ai.generativelanguage.v1beta.GenerativeService.BidiGenerateContent?key=";
constexpr const char* kCaBundlePath = "/data/local/openstation/cacert.pem";

// Send ~100 ms frames upstream (1600 samples = 3200 PCM bytes)
constexpr size_t kTxChunkSamples = 1600;
// A connection can take several seconds when the first route fails. Preserve
// the beginning of a spoken request while the verified alternate is selected.
constexpr size_t kMaxConnectingPcmSamples = 16000 * 20;
constexpr size_t kMaxLivePcmSamples = 16000 * 5;

// Settings of the active cloud voice provider (mode "openai" selects OpenAI Realtime).
bool uses_openai(const AssistantConfig& c) { return c.mode == "openai"; }
bool uses_chatgpt_oauth(const AssistantConfig& c) { return c.mode != "openai" && c.routing == "chatgpt_oauth"; }

const std::string& active_api_key(const AssistantConfig& c) {
    return uses_openai(c) ? c.openai_api_key : c.gemini_api_key;
}

std::string active_model(const AssistantConfig& c) {
    if (uses_openai(c)) return c.openai_model;
    if (uses_chatgpt_oauth(c)) return c.openai_oauth_realtime_model;
    return c.gemini_model.empty() ? std::string("gemini-4-live") : c.gemini_model;
}

const char* active_provider_label(const AssistantConfig& c) {
    if (uses_openai(c)) return "OpenAI";
    if (uses_chatgpt_oauth(c)) return "ChatGPT OAuth";
    return "Gemini";
}

// Recognition hints shared by both backends (Gemini customVocabulary / OpenAI keywords).
std::vector<std::string> transcription_keywords(const AssistantConfig& c) {
    static const char* const kVocab[] = {
        "Алиса", "Джарвис", "Пятница", "Макс", "Яндекс Музыка", "Моя волна", "включи", "погромче", "потише",
        "стоп", "пауза", "дальше", "назад", "следующий", "предыдущий", "трек",
        "погода", "новости", "громкость", "таймер", "будильник", "OpenStation",
        "привет", "как дела", "сколько время", "который час", "расскажи",
        "SmartTube", "YouTube", "Смарт Тюб", "ютубе", "видео", "перемотай", "Кинопоиск", "плейлист", "песня", "музыка"
    };
    std::vector<std::string> out;
    const std::string custom_nm = trim_str(c.name);
    if (!custom_nm.empty()) out.push_back(custom_nm);
    for (const auto* w : kVocab) {
        if (custom_nm != w) out.emplace_back(w);
    }
    return out;
}

// Optional taps for the stock Yandex spotter helpers (glibc chroot).
// Each engine reads 16 kHz mono PCM from its own FIFO. When a helper is not
// running, open/write fail harmlessly and AssistantManager falls back to Sherpa KWS.
struct StockSpotterTap {
    const char* fifo;
    int fd = -2;
    int64_t next_try_ms = 0;
    int64_t eagain_since_ms = 0;
};
StockSpotterTap g_stock_spotter_taps[] = {
    {"/data/local/spotter-root/run/spotter.fifo"},        // «Алиса»
    {"/data/local/spotter-root/run/spotter-yandex.fifo"}, // «Яндекс»
};
constexpr size_t kStockSpotterTapCount =
    sizeof(g_stock_spotter_taps) / sizeof(g_stock_spotter_taps[0]);

bool stock_spotter_model_available(const char* dir) {
    char path[256];
    snprintf(path, sizeof(path), "%s/acoustic_model.nnet", dir);
    return ::access(path, R_OK) == 0;
}

bool is_alisa_name(const std::string& name) {
    return name == "\xD0\x90\xD0\xBB\xD0\xB8\xD1\x81\xD0\xB0" || // Алиса
           name == "\xD0\xB0\xD0\xBB\xD0\xB8\xD1\x81\xD0\xB0" || // алиса
           name == "Alisa" || name == "ALISA" || name == "alisa";
}

bool stock_alisa_available() {
    return ::access("/data/local/spotter-root/probe", X_OK) == 0 &&
           ::access("/data/local/spotter-root/run_spotter.sh", X_OK) == 0 &&
           stock_spotter_model_available("/data/local/spotter-root/models/alisa-2023");
}

bool stock_yandex_available() {
    return ::access("/data/local/spotter-root/probe", X_OK) == 0 &&
           ::access("/data/local/spotter-root/run_spotter_yandex.sh", X_OK) == 0 &&
           stock_spotter_model_available("/data/local/spotter-root/models/yandex-2022");
}

size_t stock_phrase_index(const AssistantConfig& c) {
    if (c.wake_phrase == "yandex" && stock_yandex_available()) return 1;
    return 0;
}

bool stock_phrase_available(const AssistantConfig& c) {
    return stock_phrase_index(c) == 1 ? stock_yandex_available()
                                      : stock_alisa_available();
}

bool use_stock_wake_config(const AssistantConfig& c) {
    return c.enabled && is_voice_mode(c.mode) && c.wake_word_enabled &&
           is_alisa_name(c.name) && stock_phrase_available(c);
}

void close_all_stock_taps_locked() {
    for (auto& tap : g_stock_spotter_taps) {
        if (tap.fd >= 0) {
            ::close(tap.fd);
            tap.fd = -2;
        }
        tap.next_try_ms = 0;
        tap.eagain_since_ms = 0;
    }
}

int64_t steady_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::string now_hhmmss() {
    std::time_t t = std::time(nullptr);
    struct tm tm_now {};
    localtime_r(&t, &tm_now);
    char buf[16];
    snprintf(buf, sizeof(buf), "%02d:%02d:%02d", tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec);
    return buf;
}

std::string now_dt_minute() {
    std::time_t t = std::time(nullptr);
    struct tm tm_now {};
    localtime_r(&t, &tm_now);
    char buf[32];
    snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d",
             tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday,
             tm_now.tm_hour, tm_now.tm_min);
    return buf;
}

std::string gemini_runtime_update_frame(const std::string& dt_min, const std::string& runtime_ctx) {
    using json::Value;
    std::string note = "Актуальное время на колонке: " + dt_min + ".";
    if (!runtime_ctx.empty()) {
        note += "\n" + runtime_ctx;
    }
    Value part = Value::make_obj();
    part["text"] = Value::make_str(note);
    Value parts = Value::make_arr();
    parts.push(std::move(part));
    Value turn = Value::make_obj();
    turn["role"] = Value::make_str("user");
    turn["parts"] = std::move(parts);
    Value turns = Value::make_arr();
    turns.push(std::move(turn));
    Value cc = Value::make_obj();
    cc["turns"] = std::move(turns);
    cc["turnComplete"] = Value::make_bool(false);
    Value msg = Value::make_obj();
    msg["clientContent"] = std::move(cc);
    return msg.dump(-1);
}

std::string url_encode_query(const std::string& s) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0x0F]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

// True while the session worker runs a tool call. Profile changes made from there must
// reconnect the current session, not stop it or start a new one from the session thread
// (that would detach the running worker and leave two Live sessions alive).
thread_local bool t_in_session_tool_call = false;

struct SessionToolCallScope {
    SessionToolCallScope() { t_in_session_tool_call = true; }
    ~SessionToolCallScope() { t_in_session_tool_call = false; }
};

static std::string utf8_to_lower_ru(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c >= 'A' && c <= 'Z') {
            out.push_back(static_cast<char>(c + 32));
        } else if (c == 0xD0 && i + 1 < s.size()) {
            unsigned char c2 = static_cast<unsigned char>(s[i + 1]);
            if (c2 >= 0x90 && c2 <= 0xAF) {
                if (c2 <= 0x9F) {
                    out.push_back(static_cast<char>(0xD0));
                    out.push_back(static_cast<char>(c2 + 0x20));
                } else {
                    out.push_back(static_cast<char>(0xD1));
                    out.push_back(static_cast<char>(c2 - 0x20));
                }
                i++;
                continue;
            } else if (c2 == 0x81) {
                out.push_back(static_cast<char>(0xD1));
                out.push_back(static_cast<char>(0x91));
                i++;
                continue;
            }
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

// Same utterance ignoring case, punctuation and whitespace (a streamed transcript and its
// final version differ at most that much).
static bool same_words(const std::string& a, const std::string& b) {
    auto norm = [](const std::string& s) {
        std::string out;
        for (unsigned char c : utf8_to_lower_ru(s)) {
            if (std::isalnum(c) || c >= 0x80) out.push_back(static_cast<char>(c));
        }
        return out;
    };
    return norm(a) == norm(b);
}

} // namespace

AssistantManager::~AssistantManager() {
    stop();
}

const char* AssistantManager::state_str(AssistantState st) {
    switch (st) {
        case AssistantState::Idle: return "idle";
        case AssistantState::Connecting: return "connecting";
        case AssistantState::Listening: return "listening";
        case AssistantState::Thinking: return "thinking";
        case AssistantState::Speaking: return "speaking";
        case AssistantState::Error: return "error";
    }
    return "idle";
}

WakeWordSettings AssistantManager::to_ww_settings(const AssistantConfig& c,
                                                  int mic_sensitivity,
                                                  bool stock_active,
                                                  bool wyoming_local_kws) {
    WakeWordSettings ww;
    const bool voice_enabled = c.enabled && is_voice_mode(c.mode);
    // Keep the large fallback model unloaded while the local package is
    // starting. Re-evaluate once the capture source and APK are both known.
    if (voice_enabled && is_alisa_name(c.name) && !c.giga_ezh_enabled &&
        (factory_speech_.loading() || use_factory_speech(c))) {
        ww.enabled = false;
        ww.kws_enabled = false;
        return ww;
    }
    const bool wyo_kws = (c.mode == "wyoming" && wyoming_local_kws && c.wake_word_enabled);
    const bool command_barge = voice_enabled && c.voice_commands_enabled();
    ww.quick_music_commands = voice_enabled && c.wake_word_enabled && c.quick_music_commands;
    const bool quick_alert_stop = voice_enabled && (c.wake_word_enabled || c.quick_music_commands);
    ww.kws_enabled = wyo_kws || (voice_enabled && ((c.wake_word_enabled && !stock_active) || command_barge || ww.quick_music_commands || quick_alert_stop));
    ww.quick_commands = voice_enabled && c.quick_commands;
    ww.giga_ezh_enabled = voice_enabled && c.wake_word_enabled && c.giga_ezh_enabled;
    ww.giga_ezh_threshold = c.giga_ezh_threshold;
    ww.enabled = ww.kws_enabled || ww.quick_commands || ww.giga_ezh_enabled;
    ww.idle_guard = c.kws_idle_guard;
    ww.keywords = c.wake_word_enabled ? c.kws_keywords : "";
    if (!wyo_kws && (command_barge || ww.quick_music_commands || quick_alert_stop)) ww.stop_keywords = with_voice_stop_keywords("", mic_sensitivity);
    ww.threshold = c.kws_threshold;
    ww.score = c.kws_score;
    ww.num_threads = c.kws_threads;
    ww.mic_sensitivity = std::clamp(mic_sensitivity, 10, 100);
    return ww;
}

bool AssistantManager::is_native_spotter_active(const AssistantConfig& c) const {
    return native_spotter_ready_.load(std::memory_order_relaxed) &&
           c.enabled && is_voice_mode(c.mode) && c.wake_word_enabled &&
           is_alisa_name(c.name) && c.wake_phrase != "yandex";
}

bool AssistantManager::is_stock_wake_active(const AssistantConfig& c) const {
    if (is_native_spotter_active(c)) return true;
    return use_stock_wake_config(c) && !stock_fallback_to_kws_.load(std::memory_order_relaxed);
}

void AssistantManager::set_native_spotter_ready(bool ready) {
    if (native_spotter_ready_.exchange(ready) == ready) return;
    AssistantConfig cfg_copy;
    int sens = 85;
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        cfg_copy = cfg_;
        sens = mic_sensitivity_;
    }
    if (running_.load()) {
        wake_word_.update_settings(to_ww_settings(cfg_copy, sens, is_stock_wake_active(cfg_copy), wyoming_local_kws_.load()));
    }
}

bool AssistantManager::start(const AssistantConfig& cfg, AssistantCallbacks cb) {
    stop();
    int sens = 85;
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        cfg_ = cfg;
        sens = mic_sensitivity_;
    }
    {
        std::lock_guard<std::mutex> kplk(key_pool_mu_);
        if (!gemini_key_pool_) gemini_key_pool_ = std::make_shared<GeminiKeyPool>();
        gemini_key_pool_->configure(cfg.gemini_api_key, cfg.gemini_fallback_keys);
    }
    {
        std::lock_guard<std::mutex> slk(stock_mu_);
        close_all_stock_taps_locked();
        stock_health_.reset();
        stock_ready_.store(false);
        stock_fallback_to_kws_.store(false);
    }
    cb_ = std::move(cb);
    running_.store(true);
    set_state(AssistantState::Idle);

    legacy_deferred_ = true;
    factory_speech_.start([this](FactorySpeech::Word word, uint64_t epoch) {
        return factory_command(word, epoch);
    });

    wake_word_.start(to_ww_settings(cfg, sens, is_stock_wake_active(cfg), wyoming_local_kws_.load()), [this](const std::string& kw, uint64_t detected_end) {
        if (!running_.load() || mic_muted_.load()) return;

        AssistantConfig c;
        {
            std::lock_guard<std::mutex> lk(cfg_mu_);
            c = cfg_;
        }
        if (c.mode == "wyoming" && wyoming_local_kws_.load() && c.wake_word_enabled) {
            if (steady_now_ms() < wake_suppress_until_ms_.load()) return;
            if (cb_.on_wyoming_wake && cb_.on_wyoming_wake()) {
                LOGI("Assistant", "Local KWS triggered Wyoming turn: %s", kw.c_str());
            }
            return;
        }
        if (!c.enabled || !is_voice_mode(c.mode) || use_factory_speech(c)) return;

        const auto st = state_.load();
        const bool idle = st == AssistantState::Idle || st == AssistantState::Error;
        const bool playback = cb_.is_playback_or_tail_active && cb_.is_playback_or_tail_active();
        const bool alarm_ringing_now = cb_.is_alarm_ringing && cb_.is_alarm_ringing();
        // Audio admission already checked VQE at capture time. A delayed Sherpa
        // result must not be discarded because capture has since fallen back to ALSA.
        const bool reply_tail = allow_voice_reply_tail(idle, playback, c.voice_commands_enabled(), session_abort_.load());
        if (steady_now_ms() < wake_suppress_until_ms_.load() && !reply_tail && !alarm_ringing_now) return;
        const bool reply_pending = st == AssistantState::Speaking || st == AssistantState::Thinking ||
            st == AssistantState::Connecting || playback;
        // While music plays or an alarm/timer rings, the local recognizer can run alongside stock wake.
        if (idle && !reply_pending && is_stock_wake_active(c) && !is_voice_stop_keyword(kw)) return;
        const auto action = wake_keyword_action(is_voice_stop_keyword(kw), c.wake_word_enabled,
                                                c.voice_commands_enabled(), idle, reply_pending,
                                                alarm_ringing_now);
        switch (action) {
            case WakeKeywordAction::Stop:
                // The general decoder can lag the compact detector. Keep
                // the same digital echo veto on its late stop result.
                if (reply_pending && !alarm_ringing_now &&
                    ((kw == "стоп" && factory_speech_.echoed(FactorySpeech::Stop, quick_epoch_.load())) ||
                     (kw == "хватит" && factory_speech_.echoed(FactorySpeech::Enough, quick_epoch_.load())))) break;
                handle_voice_stop(ascii_and_ru_lower(kw) == "стоп");
                break;
            case WakeKeywordAction::Interrupt:
                if (start_session_internal(TriggerSource::WakeWord, "", kw, session_seq_.load(),
                                           nullptr, SessionStyle::Normal, detected_end))
                    LOGI("Assistant", "Wake-name interruption accepted: %s", kw.c_str());
                break;
            case WakeKeywordAction::Start:
                start_session_internal(TriggerSource::WakeWord, "", kw, 0,
                                       nullptr, SessionStyle::Normal, detected_end);
                break;
            case WakeKeywordAction::Ignore:
                break;
        }
    }, {}, [this](const std::string& action) {
        QuickCommand cmd = QuickCommand::None;
        if (action == "next") cmd = QuickCommand::Next;
        else if (action == "prev") cmd = QuickCommand::Previous;
        else if (action == "pause") cmd = QuickCommand::Pause;
        else if (action == "stop") cmd = QuickCommand::Stop;
        else if (action == "louder") cmd = QuickCommand::Louder;
        else if (action == "quieter") cmd = QuickCommand::Quieter;
        if (cmd == QuickCommand::None) return;
        {
            std::lock_guard<std::mutex> lock(quick_pcm_mu_);
            if (!running_ || mic_muted_ || is_active()) return;
            quick_from_factory_ = false;
            quick_music_pending_ = cmd;
            quick_music_epoch_ = quick_epoch_.load();
        }
        quick_pcm_cv_.notify_one();
    });

    if (cfg.enabled && is_voice_mode(cfg.mode)) start_voice_stop_worker();
    announce_stop_.store(false);
    start_announcement_worker();
    start_warm_worker();
    LOGI("Assistant", "Manager started (mode=%s, model=%s, wake=%s, hasKey=%s)",
         cfg.mode.c_str(),
         active_model(cfg).c_str(),
         cfg.wake_word_enabled ? "on" : "off",
         active_api_key(cfg).empty() ? "no" : "yes");
    return true;
}

void AssistantManager::stop() {
    stop_warm_worker();
    announce_stop_.store(true);
    announce_cv_.notify_all();
    {
        std::lock_guard<std::mutex> lock(quick_pcm_mu_);
        running_.store(false);
        quick_stop_pending_ = false;
        quick_music_pending_ = QuickCommand::None;
    }
    quick_pcm_cv_.notify_one();
    stop_session("daemon_stop");
    {
        std::lock_guard<std::mutex> lk(session_ctrl_mu_);
        if (session_thread_.joinable()) {
            session_thread_.join();
        }
    }
    factory_speech_.stop();
    wake_word_.stop();
    {
        std::lock_guard<std::mutex> slk(stock_mu_);
        close_all_stock_taps_locked();
        stock_health_.reset();
        stock_ready_.store(false);
        stock_fallback_to_kws_.store(false);
    }
    {
        std::lock_guard<std::mutex> lock(quick_worker_mu_);
        if (quick_worker_.joinable()) quick_worker_.join();
    }

    if (announce_thread_.joinable()) announce_thread_.join();
    {
        std::lock_guard<std::mutex> lk(announce_mu_);
        announce_queue_.clear();
    }
}

void AssistantManager::start_voice_stop_worker() {
    std::lock_guard<std::mutex> lock(quick_worker_mu_);
    if (!running_ || quick_worker_.joinable()) return;
    quick_worker_ = std::thread([this] {
        while (running_) {
            bool stop_music = false, factory = false;
            QuickCommand music = QuickCommand::None;
            uint64_t epoch = 0;
            {
                std::unique_lock<std::mutex> lock(quick_pcm_mu_);
                quick_pcm_cv_.wait(lock, [this] {
                    return !running_ || quick_stop_pending_ || quick_music_pending_ != QuickCommand::None;
                });
                if (!running_) break;
                stop_music = quick_stop_pending_;
                quick_stop_pending_ = false;
                music = quick_music_pending_;
                epoch = quick_music_epoch_;
                factory = std::exchange(quick_from_factory_, false);
                quick_music_pending_ = QuickCommand::None;
            }
            if (live_read_only()) continue;
            if (!stop_music && music != QuickCommand::None) {
                // The router can block. Recheck the target off the microphone/KWS
                // thread. Never fall back to a global key or a paused player.
                AssistantConfig c;
                { std::lock_guard<std::mutex> lock(cfg_mu_); c = cfg_; }
                if (running_ && !mic_muted_ && !remote_turn_ && c.enabled && is_voice_mode(c.mode) &&
                    c.wake_word_enabled && c.quick_music_commands &&
                    (!cb_.is_alarm_ringing || !cb_.is_alarm_ringing()) &&
                    (factory || (!is_active() && steady_now_ms() >= wake_suppress_until_ms_.load() &&
                     (!cb_.is_playback_or_tail_active || !cb_.is_playback_or_tail_active()))) &&
                    cb_.is_music_playing && cb_.is_music_playing() &&
                    epoch == quick_epoch_.load()) {
                    if (music == QuickCommand::Louder || music == QuickCommand::Quieter) {
                        if (cb_.quick_command) cb_.quick_command({music, 0, {}});
                    } else if (cb_.short_music_command) {
                        const char* act = (music == QuickCommand::Next) ? "next"
                            : ((music == QuickCommand::Previous) ? "prev"
                            : ((music == QuickCommand::Pause) ? "pause" : "stop"));
                        if (!factory && cb_.play_quick_chime) cb_.play_quick_chime();
                        const auto res = cb_.short_music_command(act, false, nullptr);
                        if ((!res.get("ok") || !res.get("ok")->as_bool(false)) && cb_.play_error_chime) {
                            cb_.play_error_chime();
                        }
                    }
                }
            } else if (stop_music) {
                AssistantConfig c;
                { std::lock_guard<std::mutex> lock(cfg_mu_); c = cfg_; }
                if (!mic_muted_ && c.enabled && c.quick_commands && is_voice_mode(c.mode) && cb_.quick_command) {
                    LOGI("Assistant", "Voice stop target: music");
                    cb_.quick_command({QuickCommand::Stop, 0, {}});
                }
            }
        }
    });
}

void AssistantManager::invalidate_full_barge() {
    full_capture_epoch_.fetch_add(1);
    {
        std::lock_guard<std::mutex> lk(barge_mu_);
        barge_onset_.reset();
        barge_in_.reset();
    }
    {
        std::lock_guard<std::mutex> lk(tx_mu_);
        tx_pcm_epoch_.fetch_add(1);
        followup_onset_.clear();
        if (pending_full_.active || full_protected_epoch_.load() != 0) tx_pcm_.clear();
        pending_full_ = {};
        full_protected_epoch_.store(0);
    }
    last_full_barge_ms_.store(0, std::memory_order_relaxed);
}

void AssistantManager::set_gemini_key_pool(std::shared_ptr<GeminiKeyPool> pool) {
    AssistantConfig snap;
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        snap = cfg_;
    }
    std::lock_guard<std::mutex> kplk(key_pool_mu_);
    gemini_key_pool_ = pool ? std::move(pool) : std::make_shared<GeminiKeyPool>();
    gemini_key_pool_->configure(snap.gemini_api_key, snap.gemini_fallback_keys);
}

json::Value AssistantManager::gemini_key_pool_status_json() const {
    std::shared_ptr<GeminiKeyPool> pool;
    {
        std::lock_guard<std::mutex> kplk(key_pool_mu_);
        pool = gemini_key_pool_;
    }
    return pool ? pool->status_json() : json::Value::make_obj();
}

void AssistantManager::update_config(const AssistantConfig& cfg) {
    bool stop_cur = false;
    bool reload_wake = false;
    int sens = 85;
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        if (cfg.gemini_proxy_host != cfg_.gemini_proxy_host || cfg.openai_proxy_host != cfg_.openai_proxy_host) {
            use_proxy_host_.store(false);
        }
        if (cfg.google_search != cfg_.google_search || cfg.gemini_api_key != cfg_.gemini_api_key || !cfg.google_search) {
            search_quota_unsupported_.store(false);
        }
        if (cfg.gemini_model != cfg_.gemini_model || cfg.gemini_api_key != cfg_.gemini_api_key) {
            gemini_live4_fallback_.store(false);
        }
        // A session is bound to one provider's wire protocol; switching the backend
        // mid-session must end it instead of letting it reconnect with the other one.
        if (!cfg.enabled || !is_voice_mode(cfg.mode) || cfg.mode != cfg_.mode ||
            active_api_key(cfg) != active_api_key(cfg_) ||
            cfg.gemini_fallback_keys != cfg_.gemini_fallback_keys ||
            (!uses_openai(cfg) && (cfg.routing != cfg_.routing ||
            cfg.cloud_provider != cfg_.cloud_provider || cfg.cloud_workspace != cfg_.cloud_workspace ||
            cfg.cloud_base_url != cfg_.cloud_base_url ||
            cfg.cloud_model != cfg_.cloud_model || cfg.cloud_api_key != cfg_.cloud_api_key ||
            cfg.deepseek_voice != cfg_.deepseek_voice ||
            cfg.openai_oauth_realtime_model != cfg_.openai_oauth_realtime_model ||
            cfg.openai_oauth_model != cfg_.openai_oauth_model ||
            cfg.openai_oauth_proxy != cfg_.openai_oauth_proxy ||
            cfg.listener != cfg_.listener || cfg.pc_address != cfg_.pc_address || cfg.pc_model != cfg_.pc_model))) {
            stop_cur = true;
        }
        const bool prev_stock = use_stock_wake_config(cfg_);
        const bool next_stock = use_stock_wake_config(cfg);
        reload_wake = (cfg.name != cfg_.name) || (cfg.wake_phrase != cfg_.wake_phrase) || (prev_stock != next_stock);
        if (reload_wake || cfg.kws_keywords != cfg_.kws_keywords ||
            cfg.wake_word_enabled != cfg_.wake_word_enabled ||
            cfg.quick_music_commands != cfg_.quick_music_commands ||
            cfg.quick_light_commands != cfg_.quick_light_commands ||
            cfg.voice_barge_in_mode != cfg_.voice_barge_in_mode ||
            cfg.quick_commands != cfg_.quick_commands || cfg.enabled != cfg_.enabled ||
            cfg.mode != cfg_.mode) quick_epoch_.fetch_add(1);
        if (cfg.mode != cfg_.mode || cfg.enabled != cfg_.enabled ||
            cfg.voice_barge_in_mode != cfg_.voice_barge_in_mode || cfg.echo_guard != cfg_.echo_guard)
            invalidate_full_barge();
        const bool unload_giga_asr = !cfg.giga_am_asr_enabled && cfg_.giga_am_asr_enabled;
        cfg_ = cfg;
        sens = mic_sensitivity_;
        if (unload_giga_asr) {
            std::thread([]() { GigaAmAsr::shared().unload(); }).detach();
        }
    }
    {
        std::lock_guard<std::mutex> kplk(key_pool_mu_);
        if (!gemini_key_pool_) gemini_key_pool_ = std::make_shared<GeminiKeyPool>();
        gemini_key_pool_->configure(cfg.gemini_api_key, cfg.gemini_fallback_keys);
    }
    if (reload_wake) {
        std::lock_guard<std::mutex> slk(stock_mu_);
        close_all_stock_taps_locked();
        stock_health_.reset();
        stock_ready_.store(false);
        stock_fallback_to_kws_.store(false);
    }
    const WakeWordSettings ww = to_ww_settings(cfg, sens, is_stock_wake_active(cfg), wyoming_local_kws_.load());
    // Always apply asynchronously via update_settings() rather than blocking worker_.join()
    // inside restart(), preventing AB-BA deadlock when update_config() runs on session_thread_.
    wake_word_.update_settings(ww);
    if (cfg.enabled && is_voice_mode(cfg.mode)) start_voice_stop_worker();
    if (stop_cur) {
        stop_session("mode_changed");
    }
    invalidate_warm_gemini(true);
}

void AssistantManager::set_mic_sensitivity(int sensitivity) {
    int clamped = std::clamp(sensitivity, 10, 100);
    AssistantConfig cfg_copy;
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        mic_sensitivity_ = clamped;
        cfg_copy = cfg_;
    }
    wake_word_.update_settings(to_ww_settings(cfg_copy, clamped, is_stock_wake_active(cfg_copy), wyoming_local_kws_.load()));
}

void AssistantManager::set_wyoming_local_kws(bool enabled) {
    if (wyoming_local_kws_.exchange(enabled) == enabled) return;
    AssistantConfig cfg_copy;
    int sens = 85;
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        cfg_copy = cfg_;
        sens = mic_sensitivity_;
    }
    if (running_.load()) {
        wake_word_.update_settings(to_ww_settings(cfg_copy, sens, is_stock_wake_active(cfg_copy), enabled));
    }
}

void AssistantManager::set_mic_muted(bool muted) {
    if (mic_muted_.exchange(muted) == muted) return;
    invalidate_full_barge();
    if (muted) {
        if (remote_turn_.load() && cb_.stop_remote_capture) cb_.stop_remote_capture();
        {
            std::lock_guard<std::mutex> blk(barge_mu_);
            barge_in_.reset();
        }
        {
            std::lock_guard<std::mutex> lk(pre_mu_);
            pre_head_ = 0;
            pre_count_ = 0;
        }
        stop_session("mic_muted");
        wake_word_.set_paused(true);
        invalidate_warm_gemini(false);
    } else {
        wake_word_.set_paused(is_active());
        invalidate_warm_gemini(true);
    }
}

void AssistantManager::feed_audio_16k(const int16_t* samples, size_t count, float rms, float noise_rms,
                                      bool vqe_input, float raw_rms, float raw_noise, bool echo_aligned) {
    if (remote_turn_.load()) return;
    if (!samples || count == 0 || !running_.load() || mic_muted_.load()) {
        return;
    }

    AssistantConfig c;
    int sens = 85;
    uint64_t capture_epoch;
    const uint64_t capture_sid = session_seq_.load();
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        c = cfg_;
        sens = mic_sensitivity_;
        capture_epoch = full_capture_epoch_.load();
    }
    if (!c.enabled || !is_voice_mode(c.mode)) {
        return;
    }

    const AssistantState st = state_.load();
    const bool physical_playback = cb_.is_playback_or_tail_active && cb_.is_playback_or_tail_active();
    // Hardware VQE can keep recording through the wake chime. The chime is
    // feedback, not an assistant reply whose echo should discard the command.
    const bool playback_active = physical_playback && !(vqe_input && wake_input_phase_.load() &&
        (st == AssistantState::Connecting || st == AssistantState::Listening));
    const bool reply_active = (st == AssistantState::Speaking || st == AssistantState::Thinking);
    const bool reply_guard_active = is_playback_or_reply_guard_active(playback_active, reply_active);
    const int64_t now_ms = steady_now_ms();
    last_mic_rms_.store(rms);
    last_noise_rms_.store(noise_rms, std::memory_order_relaxed);
    const bool source_changed = last_vqe_input_.exchange(vqe_input) != vqe_input;
    if (!factory_speech_.loading() && (legacy_deferred_.exchange(false) || source_changed))
        wake_word_.update_settings(to_ww_settings(c, sens, is_stock_wake_active(c), wyoming_local_kws_));
    const bool factory = use_factory_speech(c);
    const bool factory_vad = factory && (uses_chatgpt_oauth(c) || uses_openai(c)) &&
        c.openai_turn_mode != "server_vad";
    const bool model_speech = factory_vad && factory_speech_.talking();
    // VQE's raw noise floor and amplified PCM are different units. Comparing them
    // kept ambient sound classified as speech and renewed listening indefinitely.
    const float activity_rms = vqe_input ? raw_rms : rms;
    const float activity_noise = vqe_input ? raw_noise : noise_rms;
    const float activity_thresh = vqe_input
        ? vqe_raw_activity_threshold(activity_noise)
        : dialogue_activity_threshold(activity_noise);
    if (factory_vad && vqe_input && wake_input_phase_.load() && !reply_guard_active &&
        (st == AssistantState::Connecting || st == AssistantState::Listening) &&
        activity_rms >= activity_thresh) {
        wake_energy_ms_.store(now_ms);
    }
    if (!reply_guard_active && (factory_vad ? model_speech : activity_rms >= activity_thresh)) {
        last_speech_ms_.store(now_ms);
    }
    // OpenAI and Gemini full barge-in: after the barge-in gate has fired (>= kTriggerFrames
    // of proven speech) the activity stamp must keep running through the playback tail,
    // otherwise a short command right after "stop"/"next" never commits or refreshes listening.
    bool voice_gate_playback = reply_guard_active;
    if (reply_guard_active) {
        bool latched = false;
        {
            std::lock_guard<std::mutex> blk(barge_mu_);
            latched = barge_in_.latched;
        }
        voice_gate_playback = !latched;
    }
    const bool voice_active = factory_vad ? (model_speech && !voice_gate_playback) : vqe_input
        ? (!voice_gate_playback && activity_rms >= activity_thresh)
        : should_update_live_voice_ms(activity_rms, activity_noise, voice_gate_playback);
    if (voice_active) {
        last_voice_ms_.store(now_ms);
    }
    if ((uses_openai(c) || uses_chatgpt_oauth(c)) && state_.load() != AssistantState::Idle && state_.load() != AssistantState::Error) {
        if (factory_vad) {
            // The local model has already confirmed a speech onset.
            speech_run_frames_.store(voice_active ? 10 : 0);
            if (voice_active) uncommitted_speech_.store(true);
        } else if (!voice_gate_playback && activity_rms >= activity_thresh) {
            if (++speech_run_frames_ >= 10) uncommitted_speech_.store(true);
        } else {
            speech_run_frames_.store(0);
        }
    }
    if (c.speaker_recognition) {
        if (!playback_active && !reply_active && now_ms >= wake_suppress_until_ms_.load()) {
            std::lock_guard<std::mutex> slk(speaker_mu_);
            speaker_classifier_.observe(samples, count, noise_rms, now_ms);
        }
    } else {
        std::lock_guard<std::mutex> slk(speaker_mu_);
        if (speaker_classifier_.snapshot().category != SpeakerCategory::Unknown) {
            speaker_classifier_.reset();
        }
    }

    const bool stock_cfg = !factory && use_stock_wake_config(c);
    if (!stock_cfg) {
        std::lock_guard<std::mutex> slk(stock_mu_);
        if (stock_ready_.load() || stock_fallback_to_kws_.load()) {
            close_all_stock_taps_locked();
            stock_health_.reset();
            stock_ready_.store(false);
            stock_fallback_to_kws_.store(false);
        }
    }

    const bool idle = st == AssistantState::Idle || st == AssistantState::Error;
    // Audio can outlive the provider's Speaking state. Keep reference checking
    // enabled for that tail and for Thinking when listening for a local stop.
    const bool vqe_reply = should_allow_wake_interrupt(reply_active || playback_active, vqe_input);
    const bool command_barge = c.voice_commands_enabled();
    const bool command_listening = command_barge && (!playback_active || vqe_input) &&
        (st == AssistantState::Listening || st == AssistantState::Thinking || st == AssistantState::Connecting);
    const bool wake_during_reply = vqe_reply && command_barge;
    const bool alarm_ringing = cb_.is_alarm_ringing && cb_.is_alarm_ringing();
    const bool alert_stop_listen = alarm_ringing && (c.wake_word_enabled || c.quick_music_commands);
    if (idle || vqe_reply || command_listening || alert_stop_listen) {
        const bool reply_tail = vqe_input && allow_voice_reply_tail(
            idle, playback_active, command_barge, session_abort_.load());
        if (idle && !reply_tail && !alarm_ringing && (now_ms < wake_suppress_until_ms_.load() || playback_active)) return;

        // Keep the words that immediately follow the wake phrase or voice barge-in.
        size_t max_pre = static_cast<size_t>(std::max(wake_capture_preroll_ms(c.pre_roll_ms) + kWakeLagReserveMs,
                                                     c.quick_commands ? 8000 : 0)) * 16U;
        uint64_t capture_end_sample = 0;
        if (max_pre > 0) {
            std::lock_guard<std::mutex> lk(pre_mu_);
            if (pre_ring_.size() != max_pre) {
                pre_ring_.assign(max_pre, 0);
                pre_head_ = 0;
                pre_count_ = 0;
            }
            for (size_t i = 0; i < count; ++i) {
                pre_ring_[pre_head_] = samples[i];
                pre_head_ = (pre_head_ + 1) % max_pre;
                if (pre_count_ < max_pre) ++pre_count_;
            }
            pre_end_sample_ += count;
            capture_end_sample = pre_end_sample_;
        }

        if (!factory && (idle || wake_during_reply) && stock_cfg && (alarm_ringing || now_ms >= wake_suppress_until_ms_.load())) {
            const size_t active = stock_phrase_index(c);
            bool health_changed = false;
            bool fallback_now = false;
            {
                std::lock_guard<std::mutex> slk(stock_mu_);
                if (!running_.load()) return;
                for (size_t i = 0; i < kStockSpotterTapCount; ++i) {
                    auto& tap = g_stock_spotter_taps[i];
                    if (i != active) {
                        if (tap.fd >= 0) {
                            ::close(tap.fd);
                            tap.fd = -2;
                        }
                        continue;
                    }
                    if (tap.fd < 0 && now_ms >= tap.next_try_ms) {
                        tap.next_try_ms = now_ms + 1000;
                        tap.eagain_since_ms = 0;
                        tap.fd = ::open(tap.fifo, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
                    }
                    bool write_ok = false;
                    if (tap.fd >= 0) {
                        // Chunk <= 2048 samples (4096 bytes <= PIPE_BUF) so writes are atomic
                        // and cannot split a 2-byte PCM sample; detect stalled reader (>1.5s EAGAIN).
                        bool broken = false;
                        bool stalled = false;
                        size_t off = 0;
                        while (off < count) {
                            const size_t chunk = std::min<size_t>(count - off, 2048U);
                            const size_t bytes = chunk * sizeof(int16_t);
                            const ssize_t n = ::write(tap.fd, samples + off, bytes);
                            if (n == static_cast<ssize_t>(bytes)) {
                                tap.eagain_since_ms = 0;
                                off += chunk;
                            } else if (n > 0) {
                                tap.eagain_since_ms = 0;
                                off += static_cast<size_t>(n) / sizeof(int16_t);
                                if (static_cast<size_t>(n) % sizeof(int16_t) != 0) {
                                    broken = true;
                                    break;
                                }
                            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                                if (tap.eagain_since_ms == 0) tap.eagain_since_ms = now_ms;
                                if (now_ms - tap.eagain_since_ms > 1500) {
                                    stalled = true;
                                }
                                break;
                            } else if (errno == EINTR) {
                                continue;
                            } else {
                                broken = true;
                                break;
                            }
                        }
                        if (broken || stalled) {
                            ::close(tap.fd);
                            tap.fd = -2;
                            tap.eagain_since_ms = 0;
                            tap.next_try_ms = now_ms + 1000;
                        } else {
                            write_ok = true;
                        }
                    }
                    health_changed = write_ok ? stock_health_.record_write_ok()
                                              : stock_health_.record_unavailable(now_ms);
                }
                stock_ready_.store(stock_health_.healthy, std::memory_order_relaxed);
                fallback_now = stock_health_.fallback_to_kws;
                stock_fallback_to_kws_.store(fallback_now, std::memory_order_relaxed);
            }
            if (health_changed && running_.load()) {
                if (fallback_now) {
                    LOGW("Assistant", "Stock Yandex spotter FIFO unavailable; switching to OpenStation Sherpa KWS fallback");
                } else {
                    LOGI("Assistant", "Stock Yandex spotter FIFO recovered; resuming stock spotter");
                }
                wake_word_.update_settings(to_ww_settings(c, sens, !fallback_now));
            }
        }

        const bool stock_active = is_stock_wake_active(c);
        // Media playback changes the acoustic environment even when the user has
        // disabled standalone controls. Only quick commands may wake a stock tap.
        const bool music = idle && !playback_active && !alarm_ringing &&
            c.wake_word_enabled && cb_.is_music_playing && cb_.is_music_playing();
        if (factory) {
            wake_word_.set_paused(true);
        } else if (alert_stop_listen || (music && c.quick_music_commands) || command_listening || (command_barge && wake_during_reply) ||
            ((idle || wake_during_reply) &&
             (!stock_active ? (c.wake_word_enabled || (idle && c.quick_commands)) : (idle && c.quick_commands)))) {
            wake_word_.set_paused(false);
            wake_word_.feed_audio_16k(samples, count, noise_rms, wake_during_reply || alert_stop_listen, capture_end_sample, music);
        } else if ((!idle && !wake_during_reply) || stock_active) {
            wake_word_.set_paused(true);
        }
        if (idle) return;
    } else {
        wake_word_.set_paused(true);
    }

    // Keep local KWS above this branch. Continuation stays behind the pending onset.
    bool staged_continuation = false, staged_overflow = false;
    {
        std::lock_guard<std::mutex> lk(tx_mu_);
        if (pending_full_.active) {
            staged_continuation = true;
            if (pending_full_.sid == capture_sid && pending_full_.epoch == capture_epoch &&
                capture_epoch == full_capture_epoch_.load() && !session_abort_.load()) {
                if (pending_full_.pcm.size() + count <= kMaxConnectingPcmSamples)
                    pending_full_.pcm.insert(pending_full_.pcm.end(), samples, samples + count);
                else staged_overflow = true;
            }
        }
    }
    if (staged_overflow) {
        stop_session("full_input_overflow");
        set_error("Слишком длинная речь во время перебивания; повторите запрос", false);
        return;
    }
    if (staged_continuation) return;

    // Only full mode sends speech over playback to the provider. Commands are
    // handled locally above; off also blocks wake-name interruption. This policy
    // is independent of echo_guard so disabling AEC protection cannot enable barge-in.

    // Echo Guard / hardware-AEC barge-in gate during TTS playback. A level the EchoTracker
    // explains as the station's own voice (residual after the hardware AEC, normalised by the
    // AGC) is silence to the gate: it must never cut the reply and commit the echo as a turn.
    bool echo_explained = false;
    float echo_pred = 0.0f;
    float echo_ref_peak = 0.0f;
    if (playback_active && raw_rms >= 0.0f) {
        std::lock_guard<std::mutex> elk(echo_mu_);
        echo_explained = echo_tracker_.observe(raw_rms, raw_noise, echo_aligned, vqe_input);
        echo_pred = echo_tracker_.predicted();
        echo_ref_peak = echo_tracker_.fresh_reference_peak();
    }
    // Non-linear speaker enclosure harmonics passing VQE/Clarity Vx during loud TTS
    // sit well below real near-end speech (~65..135 raw PCM while reference peak > 1400).
    // Suppress those low residual tails so Full Barge-In never chops Alice's own speech.
    if (!echo_explained && playback_active && c.echo_guard && vqe_input &&
        raw_rms >= 0.0f && echo_ref_peak > 1400.0f) {
        const float nonlinear_floor = std::min(145.0f, std::max(105.0f, echo_ref_peak * 0.035f));
        if (raw_rms < nonlinear_floor) {
            echo_explained = true;
        }
    }
    // A reply may be over at the DAC while the 700 ms echo guard is
    // still valid. Keep a possible follow-up locally until TurnDone.
    // A new playback burst, mute or session change discards the candidate.
    if (st == AssistantState::Speaking &&
        (uses_openai(c) || (c.mode == "gemini" && (c.routing == "live" || c.routing == "chatgpt_oauth")))) {
        const bool drained = cb_.speaker_fifo_active && !cb_.speaker_fifo_active();
        std::lock_guard<std::mutex> lk(tx_mu_);
        if (state_.load() == st && session_seq_.load() == capture_sid &&
            full_capture_epoch_.load() == capture_epoch) {
            const bool eligible = drained && vqe_input && c.follow_up_sec > 0 &&
                !c.full_voice_barge_in() && !session_abort_ && !mic_muted_ && !remote_turn_;
            followup_onset_.observe(samples, count, raw_rms, raw_noise, now_ms,
                                    eligible, echo_explained);
        }
    }
    bool trigger_barge_now = false;
    std::vector<int16_t> onset;
    {
        std::lock_guard<std::mutex> blk(barge_mu_);
        const int64_t last_barge = last_full_barge_ms_.load(std::memory_order_relaxed);
        const bool barge_cooldown = (last_barge > 0 && now_ms >= last_barge && (now_ms - last_barge) < 450);
        const bool allow_full_barge = c.full_voice_barge_in() && !barge_cooldown;
        const bool eligible = allow_full_barge && reply_guard_active &&
            capture_sid == session_seq_.load() && capture_epoch == full_capture_epoch_.load() &&
            !session_abort_.load() && !mic_muted_.load() && !remote_turn_.load();
        if (eligible && barge_onset_.begin_frame(capture_sid, capture_epoch, now_ms, count))
            barge_in_.reset();
        const auto res = barge_in_.feed(rms, noise_rms, reply_guard_active, vqe_input, c.echo_guard,
                                       allow_full_barge, echo_explained && vqe_input, raw_rms, raw_noise);
        if (eligible && res != BargeInGate::Result::Pass)
            barge_onset_.observe(samples, count, barge_in_.frame_candidate,
                                 barge_in_.frame_echo_rejected, barge_in_.speech_frames);
        else barge_onset_.clear_window();
        if (res == BargeInGate::Result::Drop) return;
        trigger_barge_now = res == BargeInGate::Result::TriggerBargeIn;
        if (trigger_barge_now) {
            onset = barge_onset_.take();
            if (!eligible || onset.empty()) { barge_in_.reset(); return; }
        }
    }

    if (trigger_barge_now) {
        last_full_barge_ms_.store(now_ms, std::memory_order_relaxed);
        {
            // Serialize with ModelAudio: no old chunk may be enqueued after this clear.
            std::lock_guard<std::mutex> playback_lock(playback_mu_);
            {
                std::lock_guard<std::mutex> lk(tx_mu_);
                if (capture_sid != session_seq_.load() || capture_epoch != full_capture_epoch_.load() ||
                    session_abort_.load() || mic_muted_.load() || remote_turn_.load()) return;
                tx_pcm_epoch_.fetch_add(1);
                tx_pcm_.clear();
                full_protected_epoch_.store(0);
                pending_full_ = {capture_sid, capture_epoch, 0, true, false, now_ms, std::move(onset)};
            }
            if (cb_.clear_playback) cb_.clear_playback();
        }
        if (capture_epoch != full_capture_epoch_.load() || session_abort_.load()) return;
        // The session worker owns state/activity publication. A delayed capture
        // callback must not restore Listening after the worker has already stopped.
        {
            std::lock_guard<std::mutex> lk(tx_mu_);
            if (!pending_full_.active || pending_full_.epoch != capture_epoch ||
                capture_epoch != full_capture_epoch_.load() || session_abort_.load()) return;
            pending_full_.sequence = barge_in_seq_.fetch_add(1, std::memory_order_release) + 1;
            pending_full_.published = true;
            LOGI("Assistant", "Full interruption staged: %zu ms (rms=%.0f raw=%.0f noise=%.0f echo=%.0f)",
                 pending_full_.pcm.size() / 16, rms, raw_rms, noise_rms, echo_pred);
        }
        tx_cv_.notify_one();
        return; // the triggering frame is already in onset, exactly once
    }

    std::lock_guard<std::mutex> lk(tx_mu_);
    // Keep the connection backlog intact until it has drained; otherwise the
    // first live microphone callback discards the beginning of the request.
    size_t cap = (st == AssistantState::Connecting || tx_pcm_.size() > kMaxLivePcmSamples)
                     ? kMaxConnectingPcmSamples : kMaxLivePcmSamples;
    if (tx_pcm_.size() + count > cap) {
        size_t overflow = tx_pcm_.size() + count - cap;
        if (overflow >= tx_pcm_.size()) tx_pcm_.clear();
        else tx_pcm_.erase(tx_pcm_.begin(), tx_pcm_.begin() + static_cast<ptrdiff_t>(overflow));
    }
    tx_pcm_.insert(tx_pcm_.end(), samples, samples + count);
    if (tx_pcm_.size() >= kTxChunkSamples) {
        tx_cv_.notify_one();
    }
}

bool AssistantManager::use_factory_speech(const AssistantConfig& c) const {
    return c.enabled && is_voice_mode(c.mode) && is_alisa_name(c.name) &&
        !c.giga_ezh_enabled && !is_native_spotter_active(c) && last_vqe_input_.load() &&
        factory_speech_.supports(c.wake_phrase == "yandex");
}

void AssistantManager::feed_factory_16k(const float* vqe, size_t count, const float* clean, bool rendered) {
    if (!factory_speech_.ready() || !running_ || mic_muted_ || remote_turn_) return;
    const auto epoch = quick_epoch_.load();
    bool alt = false, factory = false;
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        if (!cfg_.enabled || !is_voice_mode(cfg_.mode)) return;
        alt = cfg_.wake_phrase == "yandex";
        factory = use_factory_speech(cfg_);
        if (!factory && (!cfg_.voice_commands_enabled() || session_abort_ ||
            (!is_active() && !(cb_.is_playback_or_tail_active && cb_.is_playback_or_tail_active())))) return;
    }
    const bool media = factory && cb_.is_music_playing && cb_.is_music_playing();
    const bool assist = factory && clean && (rendered || media);
    const bool idle_volume = factory && !rendered && !media && !is_active() &&
        !(cb_.is_playback_or_tail_active && cb_.is_playback_or_tail_active());
    int16_t block[320], alternate[320];
    while (count > 0) {
        const size_t n = std::min<size_t>(count, 320);
        for (size_t i = 0; i < n; ++i) {
            block[i] = static_cast<int16_t>(std::clamp(vqe[i], -32768.f, 32767.f));
            if (assist) alternate[i] = static_cast<int16_t>(std::clamp(clean[i], -32768.f, 32767.f));
        }
        factory_speech_.feed(block, n, epoch, false, alt, assist ? alternate : nullptr, idle_volume);
        if (assist) clean += n;
        count -= n;
        vqe += n;
    }
}

bool AssistantManager::factory_command(FactorySpeech::Word word, uint64_t epoch) {
    if (!running_ || mic_muted_ || remote_turn_ || epoch != quick_epoch_) return false;
    AssistantConfig c;
    { std::lock_guard<std::mutex> lock(cfg_mu_); c = cfg_; }
    if (!c.enabled || !is_voice_mode(c.mode)) return false;
    const auto st = state_.load();
    const bool awake = st != AssistantState::Idle && st != AssistantState::Error;
    const bool playback = cb_.is_playback_or_tail_active && cb_.is_playback_or_tail_active();
    const bool reply = st == AssistantState::Speaking || st == AssistantState::Thinking || playback;
    const bool named = awake && steady_now_ms() < named_reply_stop_until_ms_;
    const bool alarm = cb_.is_alarm_ringing && cb_.is_alarm_ringing();
    const bool initial = initial_wake_command_.load();
    if (awake && session_abort_ && !alarm) return false;
    if (!alarm && steady_now_ms() < wake_suppress_until_ms_ &&
        !allow_voice_reply_tail(!awake, playback, c.voice_commands_enabled(), session_abort_)) return false;

    using W = FactorySpeech;
    if (!use_factory_speech(c)) {
        // Preserve the lightweight stop path for custom names.
        if (word == W::Stop || word == W::Enough) {
            std::lock_guard<std::mutex> ctrl(session_ctrl_mu_);
            handle_voice_stop(word == W::Stop, epoch);
            return true;
        }
        return false;
    }
    const bool playing = cb_.is_music_playing && cb_.is_music_playing();
    const auto candidate = local_target(word, {awake, reply, initial, named, alarm, playing,
        c.wake_word_enabled, c.voice_commands_enabled(), c.quick_music_commands, c.quick_light_commands});
    const auto live_sid=live_voice_sid_.load();
    const auto action = during_live(candidate,word,live_sid && live_sid==session_seq_.load(),
                                    live_read_only(),st==AssistantState::Speaking);
    if (action == LocalTarget::None) return false;
    if (action == LocalTarget::Wake || action == LocalTarget::Interrupt) {
        const auto sid = action == LocalTarget::Interrupt ? session_seq_.load() : 0;
        if (start_session_internal(TriggerSource::WakeWord, "", c.wake_phrase, sid)) {
            ++stock_wake_detections_;
            LOGI("FactorySpeech", "Local activation accepted (interrupt=%d)", sid != 0);
            return true;
        }
        return false;
    }
    std::lock_guard<std::mutex> ctrl(session_ctrl_mu_);
    if (!running_ || mic_muted_ || remote_turn_ || epoch != quick_epoch_ ||
        (awake && session_abort_ && action != LocalTarget::Alarm)) return false;
    if (action == LocalTarget::RoomLight) {
        if (!cb_.request_room_light || is_active() || (cb_.is_alarm_ringing && cb_.is_alarm_ringing())) return false;
        return cb_.request_room_light({word == W::LightOn, {}, {}});
    }
    if (action == LocalTarget::Alarm || action == LocalTarget::EndReply) {
        // Don't redirect a delayed alarm command to unrelated playback.
        if (action == LocalTarget::Alarm && (!cb_.is_alarm_ringing || !cb_.is_alarm_ringing())) return false;
        handle_voice_stop(word == W::Stop, epoch);
        return true;
    }
    // A standalone spoken adjustment during a reply leaves its socket and
    // audio intact. A command in a fresh listening turn is consumed locally.
    if (action == LocalTarget::EndDialog || (awake && (initial || (!reply && !named)))) {
        std::lock_guard<std::mutex> playback_lock(playback_mu_);
        stop_session("factory_command");
        if (action == LocalTarget::EndDialog) return true;
    }
    if (action == LocalTarget::Volume) {
        if (cb_.adjust_voice_volume) cb_.adjust_voice_volume(word == W::Louder);
        LOGI("FactorySpeech", "Local volume step (%s)", word == W::Louder ? "up" : "down");
        return true;
    }
    // Defer potentially blocking player calls to the existing music worker.
    const QuickCommand cmd = word == W::Next ? QuickCommand::Next :
        word == W::Previous ? QuickCommand::Previous :
        word == W::Pause ? QuickCommand::Pause : QuickCommand::Stop;
    {
        std::lock_guard<std::mutex> lock(quick_pcm_mu_);
        quick_music_pending_ = cmd;
        quick_music_epoch_ = quick_epoch_.load();
        quick_from_factory_ = true;
    }
    quick_pcm_cv_.notify_one();
    return true;
}

void AssistantManager::feed_playback_16k(const int16_t* samples, size_t count) {
    if (!samples || count == 0) return;
    {
        std::lock_guard<std::mutex> elk(echo_mu_);
        echo_tracker_.feed_reference(samples, count);
    }
    // A render burst between two mic callbacks invalidates any speech
    // staged in the preceding gap.
    if (state_.load() == AssistantState::Speaking) {
        std::lock_guard<std::mutex> lk(tx_mu_);
        followup_onset_.clear();
    }
    if (running_ && !mic_muted_ && !remote_turn_ && !session_abort_) {
        bool alternate, factory;
        {
            std::lock_guard<std::mutex> lk(cfg_mu_);
            alternate = cfg_.wake_phrase == "yandex";
            factory = use_factory_speech(cfg_);
        }
        factory_speech_.feed(samples, count, quick_epoch_.load(), true, alternate);
        if (!factory) wake_word_.feed_playback_16k(samples, count);
    }
}

bool AssistantManager::is_active() const {
    AssistantState st = state_.load();
    return st != AssistantState::Idle && st != AssistantState::Error;
}

bool AssistantManager::trigger_session(const std::string& reason) {
    if (is_active()) return true;
    return start_session_internal(TriggerSource::Manual, "", reason);
}

bool AssistantManager::trigger_native_wake_session() {
    if (!running_.load() || mic_muted_.load()) return false;
    AssistantConfig c;
    { std::lock_guard<std::mutex> lk(cfg_mu_); c = cfg_; }
    if (!c.enabled || !is_voice_mode(c.mode) || !c.wake_word_enabled || !is_alisa_name(c.name)) return false;
    const auto st = state_.load();
    // The activation model is not the stock interruption model. Do not let
    // the assistant's own reply trigger a new session or replace an open one.
    if (st != AssistantState::Idle && st != AssistantState::Error) return false;
    if (steady_now_ms() < wake_suppress_until_ms_.load()) return false;
    stock_wake_detections_.fetch_add(1, std::memory_order_relaxed);
    return start_session_internal(TriggerSource::WakeWord, "", "алиса", 0);
}

bool AssistantManager::trigger_wake_session(const std::string& keyword) {
    if (!running_.load() || mic_muted_.load()) return false;
    AssistantConfig c;
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        c = cfg_;
    }
    if (!is_stock_wake_active(c)) return false;
    const bool yandex_active = stock_phrase_index(c) == 1;
    const bool yandex_hit = (keyword == "yandex");
    const bool alisa_hit = (keyword == "stock" || keyword == "\xD0\xB0\xD0\xBB\xD0\xB8\xD1\x81\xD0\xB0" || keyword.empty());
    if ((yandex_hit && !yandex_active) || (alisa_hit && yandex_active)) return false;
    const auto now_ms = steady_now_ms();
    const auto st = state_.load();
    const bool reply_active = (st == AssistantState::Speaking || st == AssistantState::Thinking);
    const bool playback = cb_.is_playback_or_tail_active && cb_.is_playback_or_tail_active();
    const bool reply_pending = reply_active || st == AssistantState::Connecting || playback;
    const bool alarm_ringing_now = cb_.is_alarm_ringing && cb_.is_alarm_ringing();
    if (!reply_pending && !alarm_ringing_now && now_ms < wake_suppress_until_ms_.load()) return false;
    stock_wake_detections_.fetch_add(1, std::memory_order_relaxed);
    std::string phrase = keyword.empty() ? "stock" : keyword;
    if (phrase == "stock") phrase = "\xD0\xB0\xD0\xBB\xD0\xB8\xD1\x81\xD0\xB0";
    else if (phrase == "yandex") phrase = "\xD1\x8F\xD0\xBD\xD0\xB4\xD0\xB5\xD0\xBA\xD1\x81";
    const uint64_t interrupt_sid =
        should_allow_wake_interrupt(reply_pending, last_vqe_input_.load(std::memory_order_relaxed))
            ? session_seq_.load()
            : 0;
    return start_session_internal(TriggerSource::WakeWord, "", phrase, interrupt_sid);
}

bool AssistantManager::begin_remote_turn() {
    return start_session_internal(TriggerSource::Remote, "", "remote_push_to_talk");
}

void AssistantManager::feed_remote_audio_16k(const int16_t* samples, size_t count) {
    if (!samples || !count || !remote_recording_.load() || !running_.load() || mic_muted_.load()) return;
    bool sp_enabled = false;
    {
        std::lock_guard<std::mutex> clk(cfg_mu_);
        sp_enabled = cfg_.speaker_recognition;
    }
    if (sp_enabled) {
        std::lock_guard<std::mutex> slk(speaker_mu_);
        speaker_classifier_.observe(samples, count, 60.0f, steady_now_ms());
    }
    std::lock_guard<std::mutex> lk(tx_mu_);
    if (!remote_recording_.load()) return;
    const size_t cap = kMaxConnectingPcmSamples;
    if (count > cap) { samples += count - cap; count = cap; }
    if (tx_pcm_.size() + count > cap) {
        const size_t overflow = tx_pcm_.size() + count - cap;
        tx_pcm_.erase(tx_pcm_.begin(), tx_pcm_.begin() + static_cast<ptrdiff_t>(overflow));
    }
    tx_pcm_.insert(tx_pcm_.end(), samples, samples + count);
    remote_samples_.fetch_add(count, std::memory_order_relaxed);
    tx_cv_.notify_one();
}

void AssistantManager::end_remote_turn(bool failed) {
    if (!remote_turn_.load()) return;
    failed = failed || remote_samples_.load(std::memory_order_relaxed) == 0;
    {
        std::lock_guard<std::mutex> lk(tx_mu_);
        remote_recording_.store(false);
        remote_end_pending_.store(!failed);
    }
    if (failed) {
        LOGW("Assistant", "Remote microphone unavailable");
        set_error("Микрофон пульта недоступен или не передал звук", false);
        if (cb_.show_screen_text) cb_.show_screen_text("НЕТ МИКРОФОНА ПУЛЬТА", 255, 80, 80, 3000);
        stop_session("remote_microphone_failed");
    }
    tx_cv_.notify_all();
}

bool AssistantManager::cancel_empty_remote_turn() {
    if (!remote_turn_.load() || remote_samples_.load(std::memory_order_relaxed) > 0) return false;
    {
        std::lock_guard<std::mutex> lk(tx_mu_);
        remote_recording_.store(false);
        remote_end_pending_.store(false);
    }
    // The remote's "END" for this press may still arrive: with no turn open it is ignored instead
    // of being reported as a dead microphone.
    remote_turn_.store(false);
    LOGI("Assistant", "Push-to-talk released before the remote microphone sent audio (tap)");
    stop_session("remote_tap");
    tx_cv_.notify_all();
    return true;
}

bool AssistantManager::toggle_session() {
    if (is_active()) {
        stop_session("toggled_off");
        return false;
    }
    return trigger_session("button");
}

void AssistantManager::handle_voice_stop(bool bare_stop, uint64_t expected_epoch) {
    std::lock_guard<std::mutex> stop_lock(voice_stop_mu_);
    if (expected_epoch != UINT64_MAX && expected_epoch != quick_epoch_.load()) return;
    AssistantConfig c;
    { std::lock_guard<std::mutex> lock(cfg_mu_); c = cfg_; }
    if (!running_ || mic_muted_ || !c.enabled || !is_voice_mode(c.mode)) return;
    const auto st = state_.load();
    const bool reply_pending = st == AssistantState::Speaking || st == AssistantState::Thinking ||
                               st == AssistantState::Connecting;
    const bool playback = cb_.is_playback_or_tail_active && cb_.is_playback_or_tail_active();
    const bool idle = st == AssistantState::Idle || st == AssistantState::Error;
    const bool reply_tail = allow_voice_reply_tail(idle, playback, c.voice_commands_enabled(), session_abort_.load());
    const bool alarm_ringing_now = cb_.is_alarm_ringing && cb_.is_alarm_ringing();
    if (steady_now_ms() < wake_suppress_until_ms_.load() && !reply_tail && !alarm_ringing_now) return;
    const bool fast = expected_epoch != UINT64_MAX;
    const bool named_followup = !idle && steady_now_ms() < named_reply_stop_until_ms_.load();
    if (fast && (remote_turn_ || expected_epoch != quick_epoch_.load())) return;
    if (dispatch_ringing_stop(alarm_ringing_now, cb_.quick_command, [&] {
            if (!idle && !session_abort_.load()) {
                std::lock_guard<std::mutex> playback_lock(playback_mu_);
                stop_session("voice_stop_alarm");
            }
            wake_suppress_until_ms_.store(steady_now_ms() + 800);
            LOGI("Assistant", "Voice quick-stop target: alarm/timer");
        })) return;
    if (fast && !allow_reply_stop(c.voice_commands_enabled(), last_vqe_input_.load(),
                                  initial_wake_command_.load(), session_abort_.load(),
                                  reply_pending || playback, named_followup)) return;
    const bool initial = initial_wake_command_.load();
    const auto target = live_read_only() ? VoiceStopTarget::Assistant :
        voice_stop_target(reply_pending, playback, is_active(),
        c.voice_commands_enabled(), c.quick_commands, bare_stop,
        named_followup, initial,
        initial && bare_stop && cb_.is_music_playing && cb_.is_music_playing());
    if (target == VoiceStopTarget::Ignore) return;
    // Cancel cloud processing as well as local audio, including a follow-up
    // window. One recognized stop has exactly one target.
    if (fast && target != VoiceStopTarget::Assistant) return;
    {
        // ModelAudio checks session_abort_ under this same lock. Never let
        // a packet already in flight refill the queue after the stop.
        std::lock_guard<std::mutex> playback_lock(playback_mu_);
        stop_session(target == VoiceStopTarget::Assistant ? "voice_stop_reply" : "voice_stop_music");
    }
    if (fast) {
        // Discard the same utterance still waiting in the wake decoder.
        wake_word_.set_paused(true);
        LOGI("FactorySpeech", "Reply cancelled locally (%s)", bare_stop ? "stop" : "enough");
    }
    wake_suppress_until_ms_.store(steady_now_ms() + 800);
    if (target == VoiceStopTarget::Assistant) {
        LOGI("Assistant", "Voice stop target: assistant (music unchanged)");
        return;
    }
    {
        std::lock_guard<std::mutex> lock(quick_pcm_mu_);
        quick_stop_pending_ = true;
    }
    quick_pcm_cv_.notify_one();
}

void AssistantManager::stop_session(const std::string& reason) {
    initial_wake_command_.store(false);
    session_abort_.store(true);
    invalidate_full_barge();
    if (reason != "wake_word_interrupt") preserve_dialogue_on_exit_.store(false);
    interrupt_context();
    {
        std::lock_guard<std::mutex> lock(quick_pcm_mu_);
        quick_epoch_.fetch_add(1);
    }
    session_abort_.store(true);
    tx_cv_.notify_all();
    if (cb_.clear_playback) {
        cb_.clear_playback();
    }
    if (is_active()) {
        LOGI("Assistant", "Stop session requested (%s)", reason.c_str());
    }
}

bool AssistantManager::send_text_prompt(const std::string& text, const std::string& display_text) {
    std::string clean = trim_str(text);
    if (clean.empty()) return false;
    const std::string shown = trim_str(display_text).empty() ? clean : trim_str(display_text);

    AssistantConfig c;
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        c = cfg_;
    }
    if (!c.enabled || !is_voice_mode(c.mode)) {
        set_error("Ассистент отключён в настройках", false);
        return false;
    }
    if (uses_openai(c) && active_api_key(c).empty()) {
        set_error(std::string(active_provider_label(c)) + " API ключ не задан", true);
        return false;
    }
    if (!uses_openai(c) && is_active()) {
        bool native_open = false;
        if (uses_chatgpt_oauth(c)) {
            std::lock_guard<std::mutex> handoff(native_interrupt_mu_);
            native_open = native_session_open_;
        }
        if ((c.routing != "live" && !native_open) || (c.routing == "live" && c.gemini_api_key.empty())) {
            stop_session("new_text");
            return start_session_internal(TriggerSource::Text, clean, "text", 0, nullptr, SessionStyle::Normal, 0, shown);
        }
    }
    if (is_active() && !session_abort_.load()) {
        invalidate_full_barge();
        if (cb_.clear_playback) cb_.clear_playback();
        {
            std::lock_guard<std::mutex> lk(tx_mu_);
            tx_texts_.push_back(clean);
            tx_pcm_.clear();
        }
        tx_cv_.notify_one();
        append_history("user", shown, false); // memory records it when actually sent
        emit_event("message", "user", shown);
        return true;
    }

    return start_session_internal(TriggerSource::Text, clean, "text", 0, nullptr, SessionStyle::Normal, 0, shown);
}

void AssistantManager::abort_active_session_locked() {
    session_abort_.store(true);
    invalidate_full_barge();
    tx_cv_.notify_all();
    if (session_thread_.joinable()) {
        if (session_thread_.get_id() == std::this_thread::get_id()) {
            LOGW("Assistant", "abort_active_session_locked called from session_thread_; refusing detach");
            return;
        }
        session_thread_.join();
    }
}

bool AssistantManager::announce_update(const std::string& text) {
    if (trim_str(text).empty()) return false;
    return start_session_internal(TriggerSource::Text, text, "update_announcement");
}

void AssistantManager::set_profile_override(const AssistantProfile& profile) {
    {
        std::lock_guard<std::mutex> lk(profile_mu_);
        profile_override_ = profile;
        profile_override_active_ = true;
    }
    LOGI("Assistant", "Profile override: id=%s name=%s voice=%s temp=%.2f followUp=%d",
         profile.id.c_str(), profile.name.c_str(), profile.voice_name.c_str(),
         profile.temperature, profile.follow_up_sec);
    // A voice/persona change only takes effect on a new Live setup. From a tool call the
    // running session reconnects with the new profile; otherwise the session is ended.
    if (t_in_session_tool_call) {
        profile_reload_requested_.store(true);
    } else if (is_active()) {
        stop_session("profile_change");
    }
    invalidate_warm_gemini(true);
}

void AssistantManager::clear_profile_override() {
    bool was_active = false;
    {
        std::lock_guard<std::mutex> lk(profile_mu_);
        was_active = profile_override_active_;
        profile_override_active_ = false;
        profile_override_ = AssistantProfile{};
    }
    if (was_active) {
        LOGI("Assistant", "Profile override cleared (config.json untouched)");
        if (t_in_session_tool_call) {
            profile_reload_requested_.store(true);
        } else if (is_active()) {
            stop_session("profile_clear");
        }
        invalidate_warm_gemini(true);
    }
}

bool AssistantManager::has_profile_override() const {
    std::lock_guard<std::mutex> lk(profile_mu_);
    return profile_override_active_;
}

json::Value AssistantManager::get_profile_override_json() const {
    using json::Value;
    Value out = Value::make_obj();
    AssistantConfig current;
    { std::lock_guard<std::mutex> lk(cfg_mu_); current = cfg_; }
    const auto effective = apply_session_profile(current, false, SessionStyle::Normal);
    std::lock_guard<std::mutex> lk(profile_mu_);
    out["effectiveVoiceName"] = Value::make_str(active_voice(effective));
    out["voiceAdapted"] = Value::make_bool(profile_override_active_ && !profile_override_.voice_name.empty() &&
                                            active_voice(effective) != profile_override_.voice_name);
    out["active"] = Value::make_bool(profile_override_active_);
    out["id"] = Value::make_str(profile_override_.id);
    out["name"] = Value::make_str(profile_override_.name);
    out["voiceName"] = Value::make_str(profile_override_.voice_name);
    out["temperature"] = Value::make_num(profile_override_.temperature);
    out["followUpSec"] = Value::make_int(profile_override_.follow_up_sec);
    return out;
}

bool AssistantManager::announce_text(const std::string& text, const std::string& mode) {
    const std::string clean = trim_str(text);
    if (clean.empty()) return false;
    if (mode != "alert" && mode != "announcement" && mode != "home") return false;
    if (!running_.load()) return false;

    {
        std::lock_guard<std::mutex> lk(announce_mu_);
        // Coalesce duplicates: same text queued or spoken within the last 10 s.
        if (clean == last_announce_text_ && steady_now_ms() - last_announce_ms_ < 10000) return true;
        for (const auto& item : announce_queue_) {
            if (item.first == clean) return true;
        }
        if (announce_queue_.size() >= 8) announce_queue_.pop_front();
        announce_queue_.emplace_back(clean, mode);
    }
    announce_cv_.notify_one();
    LOGI("Assistant", "Announcement queued (%s): %s", mode.c_str(), clean.c_str());
    return true;
}

bool AssistantManager::preview_voice(const std::string& voice, const std::string& text) {
    const std::string clean = trim_str(text);
    if (voice.empty() || clean.empty()) return false;
    if (!running_.load()) return false;
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        if (!voice_known((uses_openai(cfg_) || uses_chatgpt_oauth(cfg_)) ? "openai" : "gemini", voice)) return false;
    }
    // A preview is its own one-shot session; never start it from inside a live tool call.
    if (t_in_session_tool_call) return false;
    {
        std::lock_guard<std::mutex> lk(profile_mu_);
        preview_voice_name_ = voice;
    }
    return start_session_internal(TriggerSource::Text,
                                  "Произнеси дословно, ровно один раз, без добавлений: " + clean,
                                  "voice_preview", 0, nullptr, SessionStyle::Preview);
}

bool AssistantManager::greet_persona(const std::string& greeting) {
    const std::string clean = trim_str(greeting);
    if (clean.empty()) return false;
    if (!running_.load()) return false;
    if (t_in_session_tool_call) {
        // Inside a live dialog: the reconnect after this tool call greets in the new voice.
        {
            std::lock_guard<std::mutex> lk(profile_mu_);
            pending_persona_greeting_ = clean;
        }
        profile_reload_requested_.store(true);
        return true;
    }
    return start_session_internal(TriggerSource::Text,
                                  "Поприветствуй пользователя и скажи: " + clean,
                                  "persona_greet", 0, nullptr, SessionStyle::Greet);
}

void AssistantManager::start_announcement_worker() {
    if (announce_thread_.joinable()) return;
    announce_thread_ = std::thread(&AssistantManager::announcement_worker_loop, this);
}

void AssistantManager::announcement_worker_loop() {
    // Failed starts (assistant disabled, a race with a new dialog) are retried
    // for ~10 s, then the item is dropped instead of being retried forever.
    constexpr int kMaxStartAttempts = 20;
    int failed_starts = 0;
    while (!announce_stop_.load()) {
        std::pair<std::string, std::string> item;
        {
            std::unique_lock<std::mutex> lk(announce_mu_);
            announce_cv_.wait_for(lk, std::chrono::milliseconds(250), [this] {
                return announce_stop_.load() || !announce_queue_.empty();
            });
            if (announce_stop_.load()) break;
            if (announce_queue_.empty()) continue;
            // Never interrupt a live dialog: wait for a natural pause. The predicate above is
            // already true while the queue is non-empty, so sleep here instead of spinning.
            if (is_active() || !running_.load()) {
                announce_cv_.wait_for(lk, std::chrono::milliseconds(300), [this] { return announce_stop_.load(); });
                continue;
            }
            item = announce_queue_.front();
            announce_queue_.pop_front();
            last_announce_text_ = item.first;
            last_announce_ms_ = steady_now_ms();
        }
        const SessionStyle style = item.second == "home" ? SessionStyle::Home :
                                   item.second == "alert" ? SessionStyle::Alert : SessionStyle::Announcement;
        const char* wake_kw = (style == SessionStyle::Alert) ? "alert_announce" : "system_announce";
        if (start_session_internal(TriggerSource::Text, item.first, wake_kw, 0, nullptr, style)) {
            failed_starts = 0;
            continue;
        }
        if (++failed_starts >= kMaxStartAttempts) {
            LOGW("Assistant", "Announcement dropped after %d failed starts: %s", failed_starts, item.first.c_str());
            failed_starts = 0;
            continue;
        }
        {
            // Keep it for a later attempt; never sleep while holding the queue lock.
            std::lock_guard<std::mutex> lk(announce_mu_);
            announce_queue_.push_front(item);
        }
        std::unique_lock<std::mutex> lk(announce_mu_);
        announce_cv_.wait_for(lk, std::chrono::milliseconds(500), [this] { return announce_stop_.load(); });
    }
}

bool AssistantManager::start_session_internal(TriggerSource src,
                                              const std::string& initial_text,
                                              const std::string& wake_kw,
                                              uint64_t interrupted_session,
                                              const RecoveredWake* recovered,
                                              SessionStyle style,
                                              uint64_t detected_end,
                                              const std::string& display_text) {
    if (!running_.load()) return false;
    const bool announcement =
        src == TriggerSource::Text &&
        (wake_kw == "update_announcement" || wake_kw == "alert_announce" ||
         wake_kw == "system_announce" || wake_kw == "voice_preview");

    AssistantConfig c;
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        c = cfg_;
    }
    if (!c.enabled || !is_voice_mode(c.mode)) {
        set_error("Ассистент отключён или выбран режим Wyoming", false);
        return false;
    }
    if (!uses_openai(c) && style == SessionStyle::Preview) {
        const bool oauth_ready = uses_chatgpt_oauth(c) && cb_.is_chatgpt_oauth_logged_in && cb_.is_chatgpt_oauth_logged_in();
        if (!oauth_ready && (c.gemini_api_key.empty() || c.routing != "live")) return false;
    }
    if (src != TriggerSource::Text && mic_muted_.load()) {
        set_error("Микрофон выключен (MUTE)", true);
        return false;
    }
    if (uses_openai(c) && style != SessionStyle::Home && active_api_key(c).empty()) {
        set_error(std::string("Не задан ") + active_provider_label(c) + " API ключ (настройте в Web UI -> Алиса)", !announcement);
        if (!announcement && cb_.show_screen_text) cb_.show_screen_text("НЕТ КЛЮЧА", 255, 80, 80, 2800);
        return false;
    }

    std::lock_guard<std::mutex> ctrl_lk(session_ctrl_mu_);
    // stop() may have joined the session thread while we waited for the lock; don't spawn an unjoined one.
    if (!running_.load()) return false;
    if (session_thread_.joinable() && session_thread_.get_id() == std::this_thread::get_id()) {
        LOGW("Assistant", "start_session_internal refused re-entrant call from session_thread_ (wake_kw=%s)", wake_kw.c_str());
        return false;
    }
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        if (!cfg_.enabled || cfg_.mode != c.mode || (!uses_openai(c) &&
            (cfg_.routing != c.routing || cfg_.listener != c.listener)))
            return false;
    }
    if (announcement && is_active()) return false;
    if (recovered && (src != TriggerSource::WakeWord || is_active() || mic_muted_ ||
                      recovered->epoch != quick_epoch_.load())) return false;
    // Validate the captured interval before touching the current session.
    if (recovered) {
        std::lock_guard<std::mutex> plk(pre_mu_);
        if (recovered->end_sample > pre_end_sample_ ||
            pre_end_sample_ - recovered->end_sample > pre_count_) return false;
    }
    // Resolve the grant at the wake, before joining the previous turn.
    // Re-reading it later must never widen a one-shot trial into a write.
    const bool voice_wake=src==TriggerSource::WakeWord && style==SessionStyle::Normal && !announcement;
    const auto trial=voice_wake ? LiveHelper::trial_ticket(false) : 0;
    const auto selected=voice_wake && !trial && uses_chatgpt_oauth(c) &&
        !c.full_voice_barge_in() ? LiveHelper::primary_ticket() : 0;
    if (interrupted_session != 0) {
        invalidate_full_barge();
        const bool playback = cb_.is_playback_or_tail_active && cb_.is_playback_or_tail_active();
        const bool reply_tail = allow_voice_reply_tail(!is_active(), playback, c.voice_commands_enabled(), session_abort_.load());
        if (!c.voice_commands_enabled() || session_seq_.load() != interrupted_session || (!is_active() && !reply_tail) ||
            mic_muted_.load() || remote_turn_.load()) return false;
        // An established OpenAI conversation has a native cancel/truncate protocol.
        // Keep its socket, items and tools: a wake name is a new turn, not a new conversation.
        if (!trial && !selected && (uses_openai(c) || uses_chatgpt_oauth(c)) && !session_abort_.load()) {
            std::lock_guard<std::mutex> handoff(native_interrupt_mu_);
            if (native_session_open_) {
                std::lock_guard<std::mutex> playback_lock(playback_mu_);
                name_interrupt_pending_.store(true);
                initial_wake_command_.store(false);
                named_reply_stop_until_ms_.store(steady_now_ms() + 5000);
                if (cb_.clear_playback) cb_.clear_playback();
                tool_abort_.store(true);
                wake_suppress_until_ms_.store(0);
                wake_energy_ms_.store(0);
                wake_input_phase_.store(true);
                uncommitted_speech_.store(true);
                last_voice_ms_.store(steady_now_ms());
                last_speech_ms_.store(last_voice_ms_.load());
                {
                    std::lock_guard<std::mutex> plk(pre_mu_);
                    std::lock_guard<std::mutex> tlk(tx_mu_);
                    tx_pcm_epoch_.fetch_add(1);
                    tx_pcm_.clear();
                    if (!pre_ring_.empty()) {
                        const size_t take = std::min(pre_count_,
                            wake_preroll_samples(c.pre_roll_ms, pre_end_sample_, detected_end));
                        const size_t start = (pre_head_ + pre_ring_.size() - take) % pre_ring_.size();
                        for (size_t i = 0; i < take; ++i)
                            tx_pcm_.push_back(pre_ring_[(start + i) % pre_ring_.size()]);
                    }
                }
                set_state(AssistantState::Listening);
                barge_in_seq_.fetch_add(1, std::memory_order_release);
                tx_cv_.notify_one();
                LOGI("Assistant", "Wake-name keeps conversation #%llu", static_cast<unsigned long long>(interrupted_session));
                return true;
            }
        }
        preserve_dialogue_on_exit_.store(true);
        stop_session("wake_word_interrupt");
    } else if (src == TriggerSource::WakeWord && is_active()) {
        return false;
    }
    preserve_dialogue_on_exit_.store(interrupted_session != 0);
    abort_active_session_locked();
    if (!running_.load()) return false;
    const auto replay_context = announcement ? std::vector<ContextTurn>() : snapshot_context();
    preserve_dialogue_on_exit_.store(false);
    cur_hold_id_.store(0);
    name_interrupt_pending_.store(false);
    // Preserve the name+stop target across the provider-independent restart
    // too. Ordinary new sessions must not inherit the previous reply target.
    named_reply_stop_until_ms_.store(interrupted_session ? steady_now_ms() + 5000 : 0);
    // The old reply's shutdown suppresses trailing echo for 800ms. This is a
    // verified new user turn: keeping that guard would swallow "name, stop".
    if (interrupted_session != 0) wake_suppress_until_ms_.store(0);
    {
        std::lock_guard<std::mutex> blk(barge_mu_);
        barge_in_.reset();
    }
    // Speech heard before this session (wake phrase, talking while a prompt was typed) is
    // not an uncommitted turn of the new one.
    uncommitted_speech_.store(false);
    speech_run_frames_.store(0);
    wake_energy_ms_.store(0);
    wake_input_phase_.store(src == TriggerSource::WakeWord);
    initial_wake_command_.store(src == TriggerSource::WakeWord && interrupted_session == 0);
    if (interrupted_session != 0 && cb_.clear_playback) cb_.clear_playback();

    remote_end_pending_.store(false);
    remote_samples_.store(0);
    remote_turn_.store(src == TriggerSource::Remote);
    remote_recording_.store(src == TriggerSource::Remote);
    if (announcement) c.follow_up_sec = 0;

    c = apply_session_profile(c, announcement, style);

    // A name and its following command are one utterance. Do not clear the
    // KWS queue/continuation at the boundary between the old and new session.
    if (pause_wake_for_session_start(src == TriggerSource::WakeWord, c.voice_commands_enabled()))
        wake_word_.set_paused(true);
    quick_epoch_.fetch_add(1); // an in-flight ASR result cannot wake the next idle period
    session_abort_.store(false);
    uint64_t sid = session_seq_.fetch_add(1) + 1;
    live_permission_ticket_.store(trial ? trial : selected);
    live_read_only_sid_.store(trial ? sid : 0);
    live_voice_sid_.store(trial || selected ? sid : 0);
    sessions_count_.fetch_add(1);

    {
        std::lock_guard<std::mutex> lk(hist_mu_);
        last_error_.clear();
        last_route_.clear();
        live_user_text_.clear();
        live_model_text_.clear();
        last_user_text_.clear();
        last_model_text_.clear();
        last_trigger_reason_ =
            interrupted_session != 0       ? ("wake_interrupt:" + wake_kw)
            : recovered                      ? ("wake_recovery:" + wake_kw)
            : (src == TriggerSource::WakeWord) ? ("wake:" + wake_kw)
            : (src == TriggerSource::Text)     ? "text"
                                               : (wake_kw.empty() ? "manual" : wake_kw);
    }

    // Prepare initial audio queue
    {
        std::vector<int16_t> snap_pre;
        if (src == TriggerSource::WakeWord) {
            std::lock_guard<std::mutex> plk(pre_mu_);
            if (recovered && (mic_muted_ || pre_count_ == 0)) {
                session_abort_.store(true);
                wake_word_.set_paused(mic_muted_.load());
                return false;
            }
            if (pre_count_ > 0 && !pre_ring_.empty()) {
                if (recovered) {
                    snap_pre = recovered->pcm;
                    if (!append_wake_recovery_tail(snap_pre, recovered->end_sample,
                                                   pre_end_sample_, pre_ring_, pre_head_, pre_count_)) {
                        // Capture state changed (e.g. mute) during session setup.
                        session_abort_.store(true);
                        wake_word_.set_paused(mic_muted_.load());
                        return false;
                    }
                } else {
                    const size_t take = std::min(pre_count_,
                        wake_preroll_samples(c.pre_roll_ms, pre_end_sample_, detected_end));
                    snap_pre.reserve(take);
                    size_t cap = pre_ring_.size();
                    size_t start_idx = (pre_head_ + cap - take) % cap;
                    for (size_t i = 0; i < take; ++i) {
                        snap_pre.push_back(pre_ring_[(start_idx + i) % cap]);
                    }
                }
            }
            pre_head_ = 0;
            pre_count_ = 0;
        } else {
            std::lock_guard<std::mutex> plk(pre_mu_);
            pre_head_ = 0;
            pre_count_ = 0;
        }

        std::lock_guard<std::mutex> tlk(tx_mu_);
        if (!snap_pre.empty() && src == TriggerSource::WakeWord) {
            // A recognized wake phrase is real speech, even if the whole request
            // finished before the callback. Preserve its evidence across connect.
            uncommitted_speech_.store(true);
            last_voice_ms_.store(steady_now_ms());
            last_speech_ms_.store(last_voice_ms_.load());
            LOGI("Assistant", "Wake audio preserved: %zu ms", snap_pre.size() / 16);
        }
        followup_onset_.clear();
        tx_pcm_ = std::move(snap_pre);
        tx_texts_.clear();
        if (src == TriggerSource::Text && !initial_text.empty()) {
            tx_texts_.push_back(initial_text);
        }
    }

    set_state(AssistantState::Connecting); // capture the command before playing the chime
    if (src != TriggerSource::Text && interrupted_session == 0 && c.chime_enabled && cb_.play_wake_chime) {
        cb_.play_wake_chime();
    }

    set_state(AssistantState::Connecting);
    // Service prompts are not user messages; remember ordinary text only after it is sent.
    if (src == TriggerSource::Text && !initial_text.empty() &&
        !announcement && style == SessionStyle::Normal) {
        const std::string shown = trim_str(display_text).empty() ? initial_text : trim_str(display_text);
        append_history("user", shown, false);
        emit_event("message", "user", shown);
    }

    session_thread_ = std::thread(&AssistantManager::session_worker, this, sid, src, initial_text, c, announcement, replay_context, style);
    return true;
}

void AssistantManager::set_state(AssistantState st) {
    AssistantState prev = state_.exchange(st);
    if (prev == st) return;

    if (cb_.set_visual_state) {
        switch (st) {
            case AssistantState::Connecting:
            case AssistantState::Listening:
                cb_.set_visual_state(VoiceVisualState::Listening);
                break;
            case AssistantState::Thinking:
                cb_.set_visual_state(VoiceVisualState::Thinking);
                break;
            case AssistantState::Speaking:
                cb_.set_visual_state(VoiceVisualState::Speaking);
                break;
            case AssistantState::Idle:
            case AssistantState::Error:
                cb_.set_visual_state(VoiceVisualState::Idle);
                break;
        }
    }
    emit_event("state");
}

std::vector<ContextTurn> AssistantManager::snapshot_context() {
    std::lock_guard<std::mutex> lk(hist_mu_);
    conversation_.refresh_played(cb_.played_hold_frames_48k);
    return conversation_.snapshot();
}

void AssistantManager::interrupt_context() {
    const uint32_t tag = cur_hold_id_.load();
    const uint64_t played = cb_.played_hold_frames_48k ? cb_.played_hold_frames_48k(tag) : 0;
    std::lock_guard<std::mutex> lk(hist_mu_);
    conversation_.refresh_played(cb_.played_hold_frames_48k);
    conversation_.interrupt(tag, played);
}

uint64_t AssistantManager::append_history(const std::string& role, const std::string& text, bool remember) {
    std::string clean = trim_str(text);
    if (clean.empty()) return 0;
    std::lock_guard<std::mutex> lk(hist_mu_);
    history_.push_back(DialogEntry{role, clean, now_hhmmss()});
    const uint64_t id = remember ? conversation_.append(role, clean, role == "model" ? cur_hold_id_.load() : 0) : 0;
    while (history_.size() > 30) history_.pop_front();
    return id;
}

void AssistantManager::emit_event(const std::string& kind, const std::string& role, const std::string& text) {
    if (!cb_.broadcast_event) return;
    using json::Value;
    Value msg = Value::make_obj();
    msg["type"] = Value::make_str("assistant_event");
    msg["kind"] = Value::make_str(kind);
    msg["state"] = Value::make_str(state_str(state_.load()));
    if (!role.empty()) msg["role"] = Value::make_str(role);
    if (!text.empty()) msg["text"] = Value::make_str(text);
    {
        std::lock_guard<std::mutex> lk(hist_mu_);
        msg["liveUser"] = Value::make_str(live_user_text_);
        msg["liveModel"] = Value::make_str(live_model_text_);
        msg["lastUser"] = Value::make_str(last_user_text_);
        msg["lastModel"] = Value::make_str(last_model_text_);
        msg["lastError"] = Value::make_str(last_error_);
    }
    cb_.broadcast_event(msg);
}

void AssistantManager::set_error(const std::string& msg, bool play_chime) {
    LOGE("Assistant", "%s", msg.c_str());
    {
        std::lock_guard<std::mutex> lk(hist_mu_);
        last_error_ = msg;
    }
    if (play_chime && cb_.play_error_chime) {
        AssistantConfig c;
        {
            std::lock_guard<std::mutex> lk(cfg_mu_);
            c = cfg_;
        }
        if (c.chime_enabled) {
            wake_suppress_until_ms_.store(steady_now_ms() + 1200);
            cb_.play_error_chime();
        }
    }
    set_state(AssistantState::Error);
    emit_event("error", "", msg);
    // Reset cleanly back to Idle so future wake words still trigger
    set_state(AssistantState::Idle);
}

bool AssistantManager::is_male_voice_name(const std::string& voice_name) {
    return openstation::is_male_voice_name(voice_name);
}

std::string AssistantManager::personalize_system_prompt(std::string custom_sp,
                                                        const std::string& raw_name,
                                                        bool is_male_voice) {
    return personalize_assistant_system_prompt(std::move(custom_sp), raw_name, is_male_voice);
}

AssistantConfig AssistantManager::apply_session_profile(AssistantConfig c, bool announcement, SessionStyle style) const {
    std::lock_guard<std::mutex> lk(profile_mu_);
    const char* provider = (uses_openai(c) || uses_chatgpt_oauth(c)) ? "openai" : "gemini";
    if (profile_override_active_) {
        if (!trim_str(profile_override_.name).empty()) c.name = trim_str(profile_override_.name);
        if (!announcement) c.follow_up_sec = std::clamp(profile_override_.follow_up_sec, 0, 30);
        const auto& requested = profile_override_.voice_name;
        if (!requested.empty()) {
            std::string voice = requested;
            if (!voice_known(provider, voice)) {
                const char* source = voice_known("gemini", voice) ? "gemini" : "openai";
                if (voice_known(source, voice)) voice = default_voice_for_gender(provider, voice_is_male(source, voice));
                else voice = active_voice(c);
            }
            if (uses_openai(c)) c.openai_voice = voice;
            else if (uses_chatgpt_oauth(c)) c.openai_oauth_voice = voice;
            else c.voice_name = voice;
        }
    }
    if (style == SessionStyle::Preview && voice_known(provider, preview_voice_name_)) {
        if (uses_openai(c)) c.openai_voice = preview_voice_name_;
        else if (uses_chatgpt_oauth(c)) c.openai_oauth_voice = preview_voice_name_;
        else c.voice_name = preview_voice_name_;
    }
    if (style == SessionStyle::Greet) c.follow_up_sec = std::max(c.follow_up_sec, 8);
    if (style == SessionStyle::Preview) c.follow_up_sec = 0;
    return c;
}

std::string AssistantManager::build_session_prompt(const AssistantConfig& c, SessionStyle style) const {
    const AssistantConfig effective = c;
    AssistantProfile profile;
    bool profile_active = false;
    {
        std::lock_guard<std::mutex> lk(profile_mu_);
        profile_active = profile_override_active_;
        if (profile_active) profile = profile_override_;
    }
    const bool male = is_male_voice(active_voice(effective), (uses_openai(effective) || uses_chatgpt_oauth(effective)) ? "openai" : "gemini");
    std::string sys_text = build_system_prompt_text(effective, male,
        cb_.get_runtime_context ? cb_.get_runtime_context() : std::string(),
        cb_.get_plugin_instructions ? cb_.get_plugin_instructions() : std::string(),
        std::time(nullptr)) + kConversationReplayInstructions;
    if (profile_active && !profile.system_prompt.empty()) {
        sys_text += "\n\nХАРАКТЕР ПЕРСОНАЖА:\n" + profile.system_prompt + "\n";
        if (!profile.human_speech) sys_text += "Говори кратко и по делу, без лишних эмоций.\n";
    }
    switch (style) {
        case SessionStyle::Alert:
            sys_text += "\n\nЭКСТРЕННОЕ ОПОВЕЩЕНИЕ. Произнеси текст оповещения дословно. Никаких шуток, комментариев, вопросов и инструментов. Одна короткая фраза.\n";
            break;
        case SessionStyle::Announcement:
            sys_text += "\n\nСИСТЕМНОЕ ОБЪЯВЛЕНИЕ. Произнеси текст объявления дословно и нейтрально. Без шуток и лишних пояснений.\n";
            break;
        case SessionStyle::Preview:
            sys_text += "\n\nПРОСЛУШИВАНИЕ ГОЛОСА. Произнеси заданный текст дословно, ровно один раз. Ничего не добавляй.\n";
            break;
        case SessionStyle::Greet:
            sys_text += "\n\nПОПРИВЕТСТВУЙ пользователя одной короткой фразой в своём характере. Микрофон остаётся открытым — продолжай беседу.\n";
            break;
        case SessionStyle::Home:
        case SessionStyle::Normal:
            break;
    }
    return sys_text;
}

json::Value AssistantManager::build_setup_json(const AssistantConfig& c, bool announcement, bool manual_activity,
                                               SessionStyle style) const {
    using json::Value;
    AssistantConfig effective = apply_session_profile(c, announcement, style);
    AssistantProfile profile;
    bool profile_active = false;
    {
        std::lock_guard<std::mutex> lk(profile_mu_);
        profile_active = profile_override_active_;
        if (profile_active) profile = profile_override_;
    }
    const std::string sys_text = build_session_prompt(effective, style);
    Value decls = build_tool_decls(effective, "gemini",
        cb_.get_plugin_tools ? cb_.get_plugin_tools() : Value::make_arr());
    Value msg = build_gemini_setup(effective, announcement, manual_activity, sys_text, decls);
    auto& setup = msg["setup"];
    std::string model = effective.gemini_model.empty() ? "gemini-4-live" : effective.gemini_model;
    if (gemini_live4_fallback_.load() && (model == "gemini-4-live" || model == "models/gemini-4-live")) {
        model = "gemini-3.8-live";
    }
    if (model.rfind("models/", 0) != 0) model = "models/" + model;
    setup["model"] = Value::make_str(model);
    if (profile_active) {
        auto& generation = setup["generationConfig"];
        generation["temperature"] = Value::make_num(std::clamp(profile.temperature, 0.3, 1.4));
        const bool native_audio_25 = model.find("gemini-2.5-flash-native-audio") != std::string::npos;
        if (profile.affective_dialog && native_audio_25 && !affective_dialog_disabled_.load())
            generation["enableAffectiveDialog"] = Value::make_bool(true);
    }
    std::vector<std::string> vocab;
    auto add_vocab = [&](const std::string& word) {
        if (word.empty() || vocab.size() >= 60) return;
        if (std::find(vocab.begin(), vocab.end(), word) == vocab.end()) vocab.push_back(word);
    };
    add_vocab(trim_str(c.name));
    if (profile_active) {
        add_vocab("смени персонажа");
        add_vocab("позови");
        add_vocab(trim_str(profile.name));
        for (const auto& word : profile.vocabulary) add_vocab(word);
    }
    auto& transcription = setup["inputAudioTranscription"];
    const auto* old_vocab = transcription.get("customVocabulary");
    if (old_vocab && old_vocab->is_arr())
        for (const auto& word : old_vocab->arr_val) add_vocab(word.as_str());
    Value words = Value::make_arr();
    for (const auto& word : vocab) words.push(Value::make_str(word));
    transcription["customVocabulary"] = words;
    transcription["adaptationPhrases"] = std::move(words);
    return msg;
}

void AssistantManager::clear_dialog() {
    std::lock_guard<std::mutex> lk(hist_mu_);
    history_.clear();
    conversation_.clear();
    last_user_text_.clear();
    last_model_text_.clear();
    live_user_text_.clear();
    live_model_text_.clear();
    last_error_.clear();
    last_route_.clear();
}

std::vector<int16_t> AssistantManager::capture_voice_for_chat(TriggerSource src,
                                                              bool is_followup,
                                                              int followup_wait_ms,
                                                              int vad_silence_ms) {
    set_state(AssistantState::Listening);
    const auto start = steady_now_ms();
    int64_t last_word = 0;
    const bool remote = src == TriggerSource::Remote;
    const int silence_stop_ms = std::clamp(vad_silence_ms, 650, 2000);
    const int init_wait_ms = is_followup ? std::clamp(followup_wait_ms, 2000, 10000) : 3500;
    std::vector<int16_t> collected;
    collected.reserve(16000 * 6);
    bool checked_prebuf = false;
    while (running_ && !session_abort_ && !mic_muted_) {
        std::vector<int16_t> batch;
        bool end = false;
        {
            std::unique_lock<std::mutex> lk(tx_mu_);
            tx_cv_.wait_for(lk, std::chrono::milliseconds(60), [&] {
                return !tx_pcm_.empty() || remote_end_pending_ || session_abort_ || !running_;
            });
            batch.swap(tx_pcm_);
            end = remote_end_pending_.load();
        }
        if (!batch.empty()) {
            const size_t max_samples = 16000 * 15;
            if (collected.size() < max_samples) {
                const size_t keep = std::min(batch.size(), max_samples - collected.size());
                collected.insert(collected.end(), batch.begin(), batch.begin() + static_cast<ptrdiff_t>(keep));
            }
        }
        const auto now = steady_now_ms();
        if (!checked_prebuf) {
            checked_prebuf = true;
            // If speech was already captured during Realtime fallback / wake pre-roll (>450 ms),
            // seed last_word from recent speech so VAD silence ends promptly instead of stalling 3.5-5.5s.
            if (!is_followup && !remote && collected.size() >= 7200) {
                const int64_t pre_speech = last_speech_ms_.load();
                if (pre_speech > 0 && now - pre_speech < 10000) {
                    last_word = pre_speech;
                }
            }
        }
        if (remote) {
            if (end) break;
            if (now - start > 20000) return {};
            continue;
        }
        const auto activity = last_speech_ms_.load();
        if (activity >= start) last_word = std::max(last_word, activity);
        if (last_word && now - last_word >= silence_stop_ms && now - start >= 650) break;
        const auto voice_activity = last_voice_ms_.load();
        const int64_t since_voice_ms = (voice_activity >= start) ? (now - voice_activity) : -1;
        if (is_followup) {
            if (!last_word && now - start >= init_wait_ms) return {};
            if (now - start >= 12500) break;
        } else {
            if ((!last_word && speech_window_expired(now - start, since_voice_ms, false, init_wait_ms, 5500, 1200)) ||
                now - start >= 12500) break;
        }
    }
    if (!running_ || session_abort_ || mic_muted_) return {};
    if (is_followup && !last_word) return {};
    return collected;
}

std::string AssistantManager::chat_completion(const AssistantConfig& cfg, const std::string& text) {
    using json::Value;
    const bool hosted = cfg.routing == "cloud";
    HttpClientRequest base_req;
    if (!local_voice::make_chat_request(cfg, text, base_req))
        return hosted ? "Проверьте провайдера, модель и ключ API." : "Укажите адрес ПК с портом и название модели.";

    // Enable full OpenAI-compatible function calling for hosted cloud models (e.g. DeepSeek)
    // so users can control music, weather, timers, volume, Zigbee, and smart home directly.
    const bool use_tools = hosted && static_cast<bool>(cb_.execute_tool);
    if (!use_tools) {
        base_req.abort_req = &session_abort_;
        auto response = http_perform(base_req);
        if (hosted) {
            if (response.status_code == 401 || response.status_code == 403)
                return "Провайдер отклонил запрос. Проверьте ключ и доступ к модели.";
            if (response.status_code == 429 || response.status_code == 402)
                return "Проверьте лимиты и баланс у провайдера.";
            if (response.status_code == 400 || response.status_code == 404)
                return "Проверьте название модели и поддержку Chat Completions.";
        }
        if (!response.ok || response.status_code != 200 || response.truncated)
            return hosted ? "Облачная модель недоступна." : "Модель на ПК недоступна. Проверьте адрес, порт и название модели.";
        Value value;
        if (json::Parser::parse(response.body, value)) {
            auto answer = trim_str(local_voice::chat_answer(value));
            if (!answer.empty()) return answer;
        }
        return "Модель не вернула текст ответа.";
    }

    Value all_decls = build_tool_decls(cfg, "openai",
                                       cb_.get_plugin_tools ? cb_.get_plugin_tools() : Value::make_arr());
    // Convert Gemini-style declarations (UPPERCASE schema types) -> OpenAI Chat Completions tools[]
    std::vector<std::string> all_names;
    if (all_decls.is_arr()) {
        for (const auto& d : all_decls.arr_val) {
            if (const auto* n = d.get("name"); n && n->is_str()) {
                all_names.push_back(n->as_str());
            }
        }
    }
    Value tools = filter_agent_tool_decls_openai(all_decls, all_names);

    Value body;
    if (!json::Parser::parse(base_req.body, body) || !body.is_obj()) {
        return "Не удалось подготовить запрос к облачной модели.";
    }
    Value messages = body.get("messages") && body.get("messages")->is_arr()
        ? *body.get("messages")
        : Value::make_arr();
    // Inject richer Russian system prompt with station tools & runtime context
    if (!messages.arr_val.empty() && messages.arr_val[0].is_obj() &&
        messages.arr_val[0].get("role") && messages.arr_val[0].get("role")->as_str() == "system") {
        std::string sp = "Ты — голосовой помощник " + cfg.name +
            " умной колонки OpenStation Max. Отвечай по-русски кратко (1-3 предложения, без markdown). "
            "Обязательно используй переданные инструменты (tools): music_control для музыки, get_weather для погоды, "
            "web_search/fetch_url для новостей и фактов, set_volume, manage_timer, set_alarm, zigbee_list_devices, "
            "zigbee_control, zigbee_rename_device, ha_get_states, ha_call_service, smart_home_scene, tv_hdmi_cec, "
            "manage_apps, shell_exec. Никогда не говори, что у тебя нет доступа к интернету или устройствам.";
        if (cb_.get_runtime_context) {
            const std::string ctx = cb_.get_runtime_context();
            if (!ctx.empty()) sp += "\n" + ctx;
        }
        messages.arr_val[0]["content"] = Value::make_str(std::move(sp));
    }

    bool tools_supported = tools.is_arr() && !tools.arr_val.empty();
    std::map<std::string, int> seen_calls;
    constexpr int kMaxCloudToolRounds = 6;
    for (int round = 0; round < kMaxCloudToolRounds; ++round) {
        if (session_abort_.load() || !running_.load()) return "";
        const bool final_round = (round == kMaxCloudToolRounds - 1);
        Value req_body = body;
        req_body["messages"] = messages;
        if (tools_supported && !final_round) {
            req_body["tools"] = tools;
            req_body["tool_choice"] = Value::make_str("auto");
        } else {
            req_body.obj_val.erase("tools");
            req_body.obj_val.erase("tool_choice");
        }

        HttpClientRequest req = base_req;
        req.body = req_body.dump(-1);
        req.max_body_bytes = 256 * 1024;
        req.abort_req = &session_abort_;
        auto response = http_perform(req);

        // If a custom/older cloud model rejects `tools`, retry transparently without tools once.
        if (response.status_code == 400 && tools_supported && round == 0 &&
            (response.body.find("tool") != std::string::npos || response.body.find("function") != std::string::npos)) {
            LOGW("Assistant", "Cloud model rejected tools (HTTP 400); retrying text-only");
            tools_supported = false;
            --round;
            continue;
        }
        if (response.status_code == 401 || response.status_code == 403)
            return "Провайдер отклонил запрос. Проверьте ключ и доступ к модели.";
        if (response.status_code == 429 || response.status_code == 402)
            return "Проверьте лимиты и баланс у провайдера.";
        if (response.status_code == 400 || response.status_code == 404)
            return "Проверьте название модели и поддержку Chat Completions.";
        if (!response.ok || response.status_code != 200 || response.truncated)
            return "Облачная модель недоступна.";

        Value value;
        if (!json::Parser::parse(response.body, value) || !value.is_obj()) {
            return "Модель не вернула текст ответа.";
        }
        const auto* choices = value.get("choices");
        if (!choices || !choices->is_arr() || choices->arr_val.empty()) {
            return "Модель не вернула текст ответа.";
        }
        const auto* msg = choices->arr_val.front().get("message");
        if (!msg || !msg->is_obj()) return "Модель не вернула текст ответа.";

        const auto* tcs = msg->get("tool_calls");
        if (!tools_supported || final_round || !tcs || !tcs->is_arr() || tcs->arr_val.empty()) {
            auto answer = trim_str(local_voice::chat_answer(value));
            return answer.empty() ? "Готово." : answer;
        }

        messages.push(*msg);
        for (const auto& tc : tcs->arr_val) {
            if (session_abort_.load() || !running_.load()) return "";
            const std::string call_id = tc.get("id") ? tc.get("id")->as_str() : "call_0";
            const auto* fn = tc.get("function");
            const std::string tool_name = (fn && fn->get("name")) ? fn->get("name")->as_str() : "";
            const std::string raw_args = (fn && fn->get("arguments")) ? fn->get("arguments")->as_str() : "{}";
            const std::string sig = tool_name + "|" + trim_str(raw_args);
            Value tool_res = Value::make_obj();
            if (++seen_calls[sig] >= 3) {
                tool_res["ok"] = Value::make_bool(false);
                tool_res["error"] = Value::make_str("duplicate_tool_call");
            } else {
                Value args_obj = Value::make_obj();
                Value parsed_a;
                if (!raw_args.empty() && json::Parser::parse(raw_args, parsed_a) && parsed_a.is_obj()) {
                    args_obj = std::move(parsed_a);
                }
                LOGI("Assistant", "Cloud tool call [%s]: %s", call_id.c_str(), tool_name.c_str());
                SessionToolCallScope scope;
                tool_res = cb_.execute_tool(tool_name, args_obj, &session_abort_);
                if (tool_res.is_obj()) {
                    if (tool_name == "stop_assistant" ||
                        (tool_name == "music_control" && !compound_command(text) &&
                         tool_res.get("stopSession") && tool_res.get("stopSession")->as_bool(false))) {
                        return "";
                    }
                    tool_res.obj_val.erase("__liveImageB64");
                    tool_res.obj_val.erase("__liveImageMime");
                }
            }
            std::string out_str = tool_res.dump(-1);
            utf8_truncate(out_str, 8000);
            Value tr = Value::make_obj();
            tr["role"] = Value::make_str("tool");
            tr["tool_call_id"] = Value::make_str(call_id);
            tr["content"] = Value::make_str(std::move(out_str));
            messages.push(std::move(tr));
        }
    }
    return "Готово.";
}

// Return false when the turn should proceed directly into the Gemini Live WebSocket.
bool AssistantManager::route_turn(uint64_t sid, TriggerSource& src, std::string& text,
                                  AssistantConfig& cfg, bool announcement, SessionStyle style) {
    using namespace local_voice;
    auto route = [&](const std::string& label) {
        std::lock_guard<std::mutex> lk(hist_mu_);
        last_route_=label;
    };
    // Home events stay local. Other OpenAI requests bypass saved Gemini routing.
    if (uses_openai(cfg) && style != SessionStyle::Home) {
        route("live");
        return false;
    }
    const bool service = announcement || style!=SessionStyle::Normal;
    const bool oauth_route = (cfg.routing == "chatgpt_oauth");
    const bool live_route = (cfg.routing != "pc" && cfg.routing != "cloud" && !oauth_route);
    const bool gemini = !cfg.gemini_api_key.empty() && live_route;
    if (gemini && style!=SessionStyle::Home) {
        route("live");
        return false;
    }
    const bool started_with_voice = src == TriggerSource::WakeWord || src == TriggerSource::Manual;
    bool auto_followup = false;
    ArtistRequestContext cloud_artist;
    for (unsigned turn=0; turn<8 && running_ && !session_abort_; ++turn) {
        route(oauth_route ? "chatgpt_oauth_codex"
                          : (cfg.routing == "pc" || cfg.routing == "cloud" ? cfg.routing : "local"));
        std::string answer;
        bool sleep_after_turn = false;
        if (service) {
            answer=text;
            if (style==SessionStyle::Greet) {
                const std::string prefix="Поприветствуй пользователя и скажи: ";
                if (answer.find(prefix)==0) answer.erase(0,prefix.size());
            }
        } else {
            if (src!=TriggerSource::Text) {
                const bool oauth_logged = oauth_route && cb_.is_chatgpt_oauth_logged_in && cb_.is_chatgpt_oauth_logged_in();
                const bool giga_am_avail = cfg.giga_am_asr_enabled && GigaAmAsr::model_files_available();
                const bool deepseek_stt = !giga_am_avail && deepseek_voice::selected(cfg);
                const bool whisper_stt = !giga_am_avail && !deepseek_stt && deepseek_voice::whisper_supported(cfg);
                if (cfg.gemini_api_key.empty() && live_route) {
                    answer="Добавьте ключ Gemini API в веб-панели для общения с ассистентом.";
                } else if (oauth_route && !oauth_logged) {
                    answer="Выполните вход в ChatGPT через веб-панель в разделе Алиса.";
                } else if (deepseek_stt && !cloud_chat::valid_key(cfg.cloud_api_key)) {
                    answer="Укажите ключ DeepSeek в веб-панели.";
                } else if (!giga_am_avail && cfg.routing == "cloud" && cfg.cloud_provider == "deepseek" &&
                           !deepseek_stt && cfg.gemini_api_key.empty() && !oauth_logged) {
                    answer="Включите распознавание речи DeepSeek или GigaAM v4 в веб-панели или добавьте ключ Gemini.";
                } else if (!giga_am_avail && !deepseek_stt && !whisper_stt && !cb_.transcribe_audio && !(oauth_logged && cb_.transcribe_oauth_audio)) {
                    answer="Облачное распознавание речи недоступно.";
                } else {
                    const int fu_ms = std::clamp(cfg.follow_up_sec, 1, 10) * 1000;
                    std::vector<int16_t> pcm = capture_voice_for_chat(src, auto_followup, fu_ms, cfg.vad_silence_ms);
                    if (session_abort_ || !running_ || mic_muted_) return true;
                    if (pcm.empty()) {
                        if (auto_followup) return true; // clean silent exit after follow-up window
                        answer="Не расслышала команду.";
                    } else {
                        set_state(AssistantState::Thinking);
                        std::string stt_err;
                        bool stt_ok = false;
                        if (giga_am_avail) {
                            stt_ok = GigaAmAsr::shared().recognize(pcm, text, stt_err, &session_abort_) && !trim_str(text).empty();
                            if (!stt_ok) LOGW("Assistant", "GigaAM v4 STT failed: %s", stt_err.c_str());
                        }
                        if (!stt_ok && !session_abort_ && deepseek_stt) {
                            stt_ok = deepseek_voice::transcribe(cfg, pcm, text, stt_err, &session_abort_);
                        } else if (!stt_ok && !session_abort_ && oauth_logged && cb_.transcribe_oauth_audio) {
                            stt_ok = cb_.transcribe_oauth_audio(pcm, text, stt_err, &session_abort_) && !trim_str(text).empty();
                        }
                        if (!deepseek_stt && !stt_ok && !session_abort_ && !cfg.gemini_api_key.empty() && cb_.transcribe_audio) {
                            std::string g_err;
                            stt_ok = cb_.transcribe_audio(pcm, text, g_err) && !trim_str(text).empty();
                            if (!stt_ok && stt_err.empty()) stt_err = g_err;
                        }
                        if (!deepseek_stt && !stt_ok && !session_abort_ && whisper_stt) {
                            std::string w_err;
                            stt_ok = deepseek_voice::transcribe_whisper(cfg, pcm, text, w_err, &session_abort_) && !trim_str(text).empty();
                            if (!stt_ok && stt_err.empty()) stt_err = w_err;
                        }
                        if (!stt_ok) {
                            LOGW("Assistant", "STT failed: %s", stt_err.c_str());
                            if (auto_followup) return true;
                            answer = giga_am_avail ? "Не удалось локально разобрать речь."
                                : deepseek_stt ? stt_err
                                : (!oauth_logged && cfg.gemini_api_key.empty())
                                ? "Для голосового ввода нужен вход в ChatGPT, ключ Gemini API или GigaAM v4."
                                : "Не удалось разобрать речь.";
                        }
                    }
                }
                if (session_abort_ || !running_ || mic_muted_) return true;
                if (!text.empty()) {
                    // UI history only here; conversation_ is recorded right after snapshot_context() below
                    // so we never send a duplicate user message to Codex and also remember text turns.
                    append_history("user", text, false);
                    emit_event("message","user",text);
                }
            }
            if (answer.empty()) {
                if (cb_.is_alarm_ringing && cb_.is_alarm_ringing() && short_alarm_stop(text, cfg.kws_keywords)) {
                    dispatch_ringing_stop(true, cb_.quick_command, [&] { stop_session("local_stop_alarm"); });
                    return true;
                }
                if (short_voice_stop(text,cfg.kws_keywords) && steady_now_ms() < named_reply_stop_until_ms_.load()) {
                    stop_session("local_stop_reply");
                    return true;
                }
                initial_wake_command_.store(false);
                set_state(AssistantState::Thinking);
                { std::lock_guard<std::mutex> lk(hist_mu_); last_user_text_=text; }
                const auto lower=utf8_to_lower_ru(text);
                const auto name=cfg.wake_phrase=="yandex" && is_alisa_name(cfg.name) ?
                    std::string("яндекс") : utf8_to_lower_ru(cfg.name);
                auto intent=parse(lower,name);
                const bool compound = (oauth_route || gemini || cfg.routing == "cloud") && compound_command(text);
                if (compound) intent.kind = Kind::Unknown;
                if (intent.kind==Kind::Remember) {
                    const auto pos=lower.rfind(intent.text);
                    if (pos!=std::string::npos) intent.text=text.substr(pos,intent.text.size());
                }
                if (session_abort_ || !running_) return true;
                // A text-only cloud completion cannot control a real player.
                // Route explicit requests locally, after successful transcription.
                const auto artist = !compound && cfg.routing == "cloud" && cb_.execute_tool
                    ? cloud_artist.resolve(text, cfg.kws_keywords, cb_.is_music_playing && cb_.is_music_playing(), steady_now_ms())
                    : std::string();
                const auto video = compound ? VideoRequest{} : parse_video_request(text,cfg.kws_keywords);
                if (video && cb_.execute_tool && (oauth_route || gemini || cfg.routing=="cloud")) {
                    SessionToolCallScope tool_scope;
                    const auto result=cb_.execute_tool("play_video",video_request_args(video),&session_abort_);
                    if (result.get("error")) answer=result.get("error")->as_str();
                    else if (result.get("message")) answer=result.get("message")->as_str();
                    else return true;
                } else if (!artist.empty()) {
                    SessionToolCallScope tool_scope;
                    const auto result = cb_.execute_tool("music_control", artist_play_args(artist), &session_abort_);
                    answer = artist_play_error(result);
                    if (answer.empty()) return true;
                } else if (intent.kind==Kind::Media) {
                    if (uses_internet(intent.media.command) && !gemini && cfg.routing!="cloud" && !oauth_route)
                        answer="Эта команда требует интернета.";
                    else if (cb_.quick_command) { cb_.quick_command(intent.media); answer="Готово"; }
                } else if (intent.kind==Kind::Invalid) answer=intent.text;
                else if (intent.kind!=Kind::Unknown && cb_.local_command) {
                    answer=cb_.local_command(intent);
                    if (intent.kind==Kind::Scene && !answer.empty()) sleep_after_turn = true;
                }
                if (!compound && answer.empty() && intent.kind==Kind::Unknown && cb_.match_manual_scene) {
                    const std::string cand = local_voice::scene_candidate_phrase(lower, name);
                    if (!cand.empty()) {
                        answer = cb_.match_manual_scene(cand);
                        if (!answer.empty()) sleep_after_turn = true;
                    }
                }
                if (is_goodnight_or_farewell_sleep_phrase(text, name)) {
                    sleep_after_turn = true;
                }
                if (session_abort_ || !running_) return true;
                if (answer.empty() && oauth_route) {
                    route("chatgpt_oauth_codex");
                    if (!cb_.is_chatgpt_oauth_logged_in || !cb_.is_chatgpt_oauth_logged_in() || !cb_.chatgpt_oauth_turn) {
                        answer = "Выполните вход в ChatGPT через веб-панель в разделе Алиса.";
                    } else {
                        const std::string instructions = build_session_prompt(cfg, style);
                        const json::Value tools = openai_rt::convert_tool_decls(
                            build_tool_decls(cfg, "openai", cb_.get_plugin_tools ? cb_.get_plugin_tools() : json::Value::make_arr()));
                        const auto history_snap = snapshot_context();
                        {
                            std::lock_guard<std::mutex> lk(hist_mu_);
                            const std::string clean_u = trim_str(text);
                            if (!clean_u.empty()) conversation_.append("user", clean_u, 0);
                        }
                        std::string oa_err;
                        if (!cb_.chatgpt_oauth_turn(cfg, instructions, history_snap, text, tools, answer, oa_err, &session_abort_)) {
                            LOGW("Assistant", "ChatGPT OAuth turn failed: %s", oa_err.c_str());
                            answer = oa_err.empty() ? "Не удалось получить ответ от ChatGPT." : oa_err;
                        }
                    }
                } else if (answer.empty() && (cfg.routing=="pc" || cfg.routing=="cloud")) {
                    route(cfg.routing);
                    answer=chat_completion(cfg,text);
                } else if (answer.empty()) {
                    answer="Добавьте ключ Gemini API, чтобы ассистент отвечал на любые вопросы.";
                }
            }
        }
        if (!running_ || session_abort_) return true;
        if (!service) {
            { std::lock_guard<std::mutex> lk(hist_mu_); last_model_text_=answer; }
            append_history("model", answer, oauth_route);
            emit_event("message","model",answer);
        }
        if (cb_.show_screen_text && !(cb_.is_reply_marquee_disabled && cb_.is_reply_marquee_disabled())) {
            auto line=answer;
            utf8_truncate(line,100);
            cb_.show_screen_text(line,0,220,235,3500);
        }
        if (answer=="Готово" || !cb_.speak_local) return true;
        initial_wake_command_.store(false);
        set_state(AssistantState::Speaking);
        const uint64_t id=sid*16+turn+1;
        if (cb_.speak_local(id,answer,cfg.routing=="pc" || cfg.routing=="cloud" || oauth_route)) {
            std::unique_lock<std::mutex> lk(tx_mu_);
            tx_cv_.wait_for(lk,std::chrono::seconds(45),[&] {
                return !running_ || session_abort_ || speech_done_==id || state_==AssistantState::Listening;
            });
        }
        const bool interrupted_listen = (state_ == AssistantState::Listening);
        if (speech_done_!=id && cb_.clear_playback) cb_.clear_playback();
        if (service || session_abort_ || !running_) return true;
        if (interrupted_listen) {
            auto_followup = false;
            src = TriggerSource::Manual;
            text.clear();
            continue;
        }
        if (oauth_route && !mic_muted_.load() &&
            dialogue::listen(dialogue::decide(text, answer, recovery_wake_prefix(text, cfg.kws_keywords)),
                             cfg.follow_up_sec, sleep_after_turn, started_with_voice)) {
            // Brief acoustic tail guard before opening follow-up window
            std::this_thread::sleep_for(std::chrono::milliseconds(180));
            {
                std::lock_guard<std::mutex> lk(tx_mu_);
                tx_pcm_.clear();
            }
            auto_followup = true;
            src = TriggerSource::Manual;
            text.clear();
            continue;
        }
        return true;
    }
    return true;
}

void AssistantManager::session_worker(uint64_t sid,
                                      TriggerSource src,
                                      std::string initial_text,
                                      AssistantConfig cfg_snap,
                                      bool announcement,
                                      std::vector<ContextTurn> replay_context,
                                      SessionStyle style) {
    // Either an explicit one-shot question or the TV-selected primary
    // voice. Announcements, typed prompts and remote capture stay unchanged.
    if (live_voice_sid_.load()==sid) {
        const bool trial=live_read_only_sid_.load()==sid;
        const auto ticket=live_permission_ticket_.load();
        const bool eligible=src==TriggerSource::WakeWord && !announcement &&
            style==SessionStyle::Normal && initial_text.empty() && uses_chatgpt_oauth(cfg_snap) &&
            !cfg_snap.full_voice_barge_in();
        if (eligible && take_live_trial(sid,cfg_snap)) return;
        if (trial || !eligible || !running_ || session_abort_ || mic_muted_ ||
            ticket<=0 || LiveHelper::primary_ticket()!=ticket) {
            if (trial && !eligible && ticket==LiveHelper::trial_ticket(false))
                (void)LiveHelper::trial_ticket(true);
            if (!session_abort_.load()) {
                std::lock_guard<std::mutex> lk(hist_mu_);
                last_error_="Сеанс GPT Live недоступен. Команда не выполнялась.";
            }
            finish_voice_session(sid);
            return;
        }
        // Only an untouched primary request can fall back to Realtime.
        live_voice_sid_=0;
        live_permission_ticket_=0;
    }
    run_turn(sid, src, std::move(initial_text), cfg_snap, announcement, std::move(replay_context), style);
}

std::string AssistantManager::build_warm_gemini_key(const AssistantConfig& c,
                                                    bool use_proxy,
                                                    bool google_search) const {
    AssistantProfile profile;
    bool profile_active = false;
    {
        std::lock_guard<std::mutex> lk(profile_mu_);
        profile_active = profile_override_active_;
        if (profile_active) profile = profile_override_;
    }
    const std::string plugin_instr = cb_.get_plugin_instructions ? cb_.get_plugin_instructions() : std::string();
    const std::string plugin_tools = cb_.get_plugin_tools ? cb_.get_plugin_tools().dump(-1) : std::string();
    std::string key;
    key.reserve(512 + c.system_prompt.size() + plugin_instr.size());
    auto add = [&](const std::string& s) {
        key.append(std::to_string(s.size()));
        key.push_back(':');
        key.append(s);
        key.push_back('|');
    };
    add(c.gemini_api_key);
    add(c.gemini_model);
    add(c.voice_name);
    add(c.name);
    add(c.system_prompt);
    add(c.agent_mode ? "1" : "0");
    add(c.agent_orchestrator ? "1" : "0");
    add(c.agent_model);
    add(gemini_live4_fallback_.load() ? "1" : "0");
    add(c.routing);
    add(google_search ? "1" : "0");
    (void)use_proxy;
    add(c.gemini_proxy_host);
    add(affective_dialog_disabled_.load() ? "1" : "0");
    add(search_quota_unsupported_.load() ? "1" : "0");
    add(profile_active ? "1" : "0");
    if (profile_active) {
        add(profile.id);
        add(profile.name);
        add(profile.voice_name);
        add(profile.system_prompt);
        add(std::to_string(static_cast<int>(profile.temperature * 100.0)));
        add(profile.affective_dialog ? "1" : "0");
        add(profile.human_speech ? "1" : "0");
        for (const auto& w : profile.vocabulary) add(w);
    }
    add(plugin_instr);
    add(plugin_tools);
    return key;
}

void AssistantManager::invalidate_warm_gemini(bool reset_backoff) {
    {
        std::lock_guard<std::mutex> lk(warm_mu_);
        ++rt_generation_;
        rt_cancel_ = true;
        if (rt_io_) rt_io_->request_abort();
        if (next_rt_.ws) next_rt_.ws->request_abort();
        warm_invalidate_req_.store(true);
        if (reset_backoff) {
            warm_fail_count_ = 0;
            warm_next_try_ms_ = 0;
        }
    }
    warm_cv_.notify_all();
}

void AssistantManager::start_warm_worker() {
    if (warm_thread_.joinable()) return;
    warm_stop_.store(false);
    warm_yield_.store(false);
    warm_thread_ = std::thread(&AssistantManager::warm_gemini_loop, this);
}

void AssistantManager::stop_warm_worker() {
    warm_stop_.store(true);
    invalidate_warm_gemini(false);
    {
        std::lock_guard<std::mutex> lk(warm_abort_mu_);
        if (warm_abort_target_) warm_abort_target_->request_abort();
    }
    if (warm_thread_.joinable()) {
        warm_thread_.join();
    }
    prepare_live_trial({}, false);
    std::unique_ptr<TlsWsClient> old;
    {
        std::lock_guard<std::mutex> lk(warm_mu_);
        old = std::move(warm_.ws);
        next_rt_ = {};
        warm_.key.clear();
        warm_ready_flag_.store(false, std::memory_order_relaxed);
    }
    if (old) old->close();
}

bool AssistantManager::take_warm_gemini(const std::string& key,
                                        bool& use_proxy_out,
                                        bool& google_search_out,
                                        bool& affective_out,
                                        std::string& baked_ctx_out,
                                        std::string& baked_dt_out,
                                        std::unique_ptr<TlsWsClient>& ws_out) {
    constexpr int64_t kMaxWarmAgeMs = 8LL * 60LL * 1000LL;
    std::unique_ptr<TlsWsClient> expired_ws;
    bool taken = false;
    {
        std::unique_lock<std::mutex> lk(warm_mu_);
        if (warm_probing_) {
            warm_cv_.wait_for(lk, std::chrono::milliseconds(60), [this] {
                return !warm_probing_ || warm_stop_.load() || !running_.load();
            });
        }
        if (warm_.ws && warm_.ws->is_connected()) {
            const int64_t age = steady_now_ms() - warm_.created_ms;
            if (warm_.key != key || age < 0 || age >= kMaxWarmAgeMs) {
                expired_ws = std::move(warm_.ws);
                warm_.key.clear();
                warm_ready_flag_.store(false, std::memory_order_relaxed);
            } else {
                ws_out = std::move(warm_.ws);
                use_proxy_out = warm_.use_proxy;
                google_search_out = warm_.google_search;
                affective_out = warm_.affective_in_setup;
                baked_ctx_out = std::move(warm_.runtime_ctx);
                baked_dt_out = std::move(warm_.baked_dt);
                warm_.key.clear();
                warm_ready_flag_.store(false, std::memory_order_relaxed);
                warm_hits_.fetch_add(1);
                taken = true;
            }
        }
    }
    if (expired_ws) expired_ws->close();
    return taken;
}

bool AssistantManager::prepare_next_realtime(const AssistantConfig& c, ReadyRealtime& slot) {
    std::string key, model, err;
    std::vector<std::string> hosts;
    if (!cb_.mint_chatgpt_realtime_key(c, key, model, hosts, err, &rt_cancel_) ||
        key.empty() || (!hosts.empty() && (hosts.size() != 1 || !hosts.front().empty())) ||
        rt_cancel_ || warm_stop_ || !running_ || mic_muted_ || is_active()) return false;
    auto cfg = c;
    cfg.openai_model = model.empty() ? c.openai_oauth_realtime_model : model;
    if (cfg.openai_model != c.openai_oauth_realtime_model) return false;
    if (!slot.ws->connect(openai_rt::kHost, openai_rt::kPort, openai_rt::ws_path(cfg),
        kCaBundlePath, err, 5000, "", false, {{"Authorization","Bearer " + key}})) return false;
    WsFrame greeting;
    json::Value event;
    if (rt_cancel_ || warm_stop_ || slot.ws->recv_frame(greeting, 2000, err) != WsRecvStatus::Frame ||
        greeting.opcode != 1 || !json::Parser::parse(greeting.payload, event) ||
        !event.get("type") || event.get("type")->as_str() != "session.created") return false;
    const auto now = steady_now_ms();
    slot.health.ready_ms = slot.health.confirmed_ms = now;
    if (auto* session = event.get("session")) {
        if (auto* exp = session->get("expires_at"); exp && exp->is_num())
            slot.health.expires_at = exp->as_i64();
    }
    if (slot.health.expired(now, std::time(nullptr))) return false;
    slot.hello = std::move(greeting.payload);
    slot.voice = c.openai_oauth_voice;
    slot.model = cfg.openai_model;
    return true;
}

bool AssistantManager::check_realtime(ReadyRealtime& slot, bool idle) {
    auto& health = slot.health;
    const auto now = steady_now_ms();
    if (!slot.ws->is_connected() || health.expired(now,std::time(nullptr)) || !health.alive(now))
        return false;
    // No application messages in standby. Match only our own control frame.
    if (idle && health.ping_due(now) && !slot.ws->send_ping(health.ping(now))) return false;
    std::string err;
    for (int i=0; i<4; ++i) {
        WsFrame frame;
        // A zero timeout only drains decrypted bytes. Allow the nested
        // millisecond deadlines to reach poll() and collect the peer's pong.
        auto status = slot.ws->recv_frame(frame, 6, err, true);
        if (status == WsRecvStatus::Timeout) return slot.ws->is_connected();
        if (status != WsRecvStatus::Frame) return false;
        if (frame.opcode == 0x0a) {
            if (!health.pong(frame.payload,steady_now_ms())) return false;
            continue;
        }
        // Some Realtime deployments also announce an empty conversation.
        json::Value event;
        if (frame.opcode != 1 || !json::Parser::parse(frame.payload,event) || !event.get("type") ||
            event.get("type")->as_str() != "conversation.created") return false;
    }
    return false;
}

void AssistantManager::warm_gemini_loop() {
    constexpr int64_t kMaxWarmAgeMs = 8LL * 60LL * 1000LL;
    constexpr int64_t kWarmPingIntervalMs = 25LL * 1000LL;
    constexpr int kBackoffMs[] = {5000, 15000, 30000, 60000, 120000};

    auto close_standby = [&](const char* reason) {
        std::unique_ptr<TlsWsClient> old;
        {
            std::lock_guard<std::mutex> lk(warm_mu_);
            if (!warm_.ws) return;
            old = std::move(warm_.ws);
            warm_.key.clear();
            warm_ready_flag_.store(false, std::memory_order_relaxed);
        }
        if (reason) LOGI("Assistant", "Standby Gemini Live closed (%s)", reason);
        if (old->is_connected()) old->send_close(1000);
        old->close();
    };

    // Slight startup grace so network/Smart DNS/audio finish coming up first.
    {
        std::unique_lock<std::mutex> lk(warm_mu_);
        warm_cv_.wait_for(lk, std::chrono::milliseconds(1500), [this] {
            return warm_stop_.load() || !running_.load();
        });
    }

    while (!warm_stop_.load() && running_.load()) {
        uint64_t generation;
        {
            std::lock_guard<std::mutex> lock(warm_mu_);
            generation = rt_generation_;
        }
        AssistantConfig c;
        {
            std::lock_guard<std::mutex> lk(cfg_mu_);
            c = cfg_;
        }
        prepare_live_trial(c,uses_chatgpt_oauth(c) && is_voice_mode(c.mode) && c.enabled &&
                            c.wake_word_enabled && !c.full_voice_barge_in() && !mic_muted_);
        const bool rt_enabled = uses_chatgpt_oauth(c) && is_voice_mode(c.mode) &&
            c.openai_oauth_proxy == "direct" && c.enabled && c.wake_word_enabled &&
            !mic_muted_ && c.fast_realtime_followup && cb_.mint_chatgpt_realtime_key &&
            cb_.is_chatgpt_oauth_logged_in && cb_.is_chatgpt_oauth_logged_in();
        ReadyRealtime slot;
        bool probe = false, connect = false;
        {
            std::lock_guard<std::mutex> lock(warm_mu_);
            if (generation != rt_generation_) continue;
            const auto now = steady_now_ms();
            if (next_rt_.ws && (!rt_enabled || rt_cancel_ ||
                next_rt_.health.expired(now,std::time(nullptr)))) {
                if (rt_enabled && !rt_cancel_ && now-next_rt_.health.ready_ms < realtime_standby::max_age_ms)
                    rt_backoff_.failed(now,true); // server deadline earlier than normal rotation
                slot = std::move(next_rt_);
            } else if (rt_enabled && !is_active() && !warm_yield_ && running_ && !warm_stop_) {
                if (next_rt_.ws) {
                    // Keep the last confirmed health visible to status readers.
                    const auto health = next_rt_.health;
                    slot = std::move(next_rt_);
                    next_rt_.health = health;
                    rt_probing_ = probe = true;
                } else if (rt_backoff_.allowed(now)) {
                    slot.ws = std::make_unique<TlsWsClient>();
                    rt_connecting_ = connect = true;
                }
                if (probe || connect) {
                    rt_io_ = slot.ws.get();
                    rt_cancel_ = false;
                }
            }
        }
        if (probe || connect) {
            const bool ready = probe ? check_realtime(slot,true) : prepare_next_realtime(c,slot);
            {
                std::lock_guard<std::mutex> lock(warm_mu_);
                rt_io_ = nullptr;
                rt_connecting_ = rt_probing_ = false;
                if (generation == rt_generation_ && !rt_cancel_ && !mic_muted_ && !warm_stop_ && running_) {
                    if (ready && (probe || !is_active())) {
                        next_rt_ = std::move(slot);
                        if (connect) LOGI("Assistant","Realtime transport ready (no turn data)");
                    } else if (!ready && (probe || !is_active())) {
                        rt_backoff_.failed(steady_now_ms(),probe);
                        LOGW("Assistant","Realtime standby unavailable, background retry deferred");
                    }
                }
            }
            warm_cv_.notify_all();
        }
        if (slot.ws) slot.ws->close();
        const bool config_eligible =
            c.enabled && !uses_openai(c) && !c.gemini_api_key.empty() &&
            c.wake_word_enabled && !mic_muted_.load() && c.routing == "live";

        if (!config_eligible) {
            warm_invalidate_req_.store(false);
            close_standby(mic_muted_.load() ? "mic_muted" : "config_ineligible");
            std::unique_lock<std::mutex> lk(warm_mu_);
            warm_cv_.wait_for(lk, std::chrono::milliseconds(500), [this] {
                return warm_stop_.load() || !running_.load() || warm_invalidate_req_.load();
            });
            continue;
        }

        // Never tear down a ready standby socket just because a session is starting/yielding —
        // take_warm_gemini() needs to claim it right after warm_yield_ / Connecting is raised.
        if (is_active() || warm_yield_.load()) {
            std::unique_lock<std::mutex> lk(warm_mu_);
            warm_cv_.wait_for(lk, std::chrono::milliseconds(250), [this] {
                return warm_stop_.load() || !running_.load() ||
                       (!is_active() && !warm_yield_.load());
            });
            continue;
        }

        std::shared_ptr<GeminiKeyPool> warm_pool;
        {
            std::lock_guard<std::mutex> kplk(key_pool_mu_);
            warm_pool = gemini_key_pool_;
        }
        GeminiKeyPool::Pick warm_pick;
        if (warm_pool) {
            warm_pool->configure(c.gemini_api_key, c.gemini_fallback_keys);
            warm_pick = warm_pool->pick_key();
            if (!warm_pick.key.empty()) c.gemini_api_key = warm_pick.key;
        }
        const bool has_proxy_cfg = !c.gemini_proxy_host.empty();
        bool use_proxy = (use_proxy_host_.load() || is_proxy_route_preferred()) && has_proxy_cfg;
        bool google_search = c.google_search && !search_quota_unsupported_.load();
        const std::string want_key = build_warm_gemini_key(c, use_proxy, google_search);
        const int64_t now_ms = steady_now_ms();

        // Maintain existing standby connection WITHOUT holding warm_mu_ across network I/O.
        bool need_connect = false;
        bool ping_failed = false;
        bool peer_dropped = false;
        bool stale_or_recycle = false;
        std::unique_ptr<TlsWsClient> probe_ws;
        bool do_ping = false;
        {
            std::lock_guard<std::mutex> lk(warm_mu_);
            if (warm_invalidate_req_.exchange(false) && warm_.ws && warm_.key != want_key) {
                stale_or_recycle = true;
            } else if (warm_.ws) {
                if (!warm_.ws->is_connected() || warm_.key != want_key ||
                    now_ms - warm_.created_ms >= kMaxWarmAgeMs) {
                    stale_or_recycle = true;
                } else if (!warm_yield_.load()) {
                    probe_ws = std::move(warm_.ws);
                    do_ping = (now_ms - warm_.last_ping_ms >= kWarmPingIntervalMs);
                    warm_probing_ = true;
                }
            } else {
                need_connect = (now_ms >= warm_next_try_ms_);
            }
        }

        if (probe_ws) {
            {
                std::lock_guard<std::mutex> alk(warm_abort_mu_);
                warm_abort_target_ = probe_ws.get();
            }
            if (do_ping) {
                if (!probe_ws->send_ping()) {
                    ping_failed = true;
                }
            }
            if (!ping_failed && !warm_stop_.load() && running_.load()) {
                WsFrame frame;
                std::string rerr;
                const WsRecvStatus rst = probe_ws->recv_frame(frame, 20, rerr);
                if (rst == WsRecvStatus::Closed || rst == WsRecvStatus::Error) {
                    peer_dropped = true;
                } else if (rst == WsRecvStatus::Frame &&
                           (frame.opcode == 0x01 || frame.opcode == 0x02) &&
                           frame.payload.find("\"goAway\"") != std::string::npos) {
                    peer_dropped = true;
                }
            }
            {
                std::lock_guard<std::mutex> alk(warm_abort_mu_);
                if (warm_abort_target_ == probe_ws.get()) warm_abort_target_ = nullptr;
            }
            bool close_probed = (ping_failed || peer_dropped || warm_stop_.load() || !running_.load());
            {
                std::lock_guard<std::mutex> lk(warm_mu_);
                warm_probing_ = false;
                if (!close_probed && !warm_.ws && probe_ws->is_connected()) {
                    if (do_ping) warm_.last_ping_ms = now_ms;
                    warm_.ws = std::move(probe_ws);
                    warm_ready_flag_.store(true, std::memory_order_relaxed);
                } else {
                    warm_.key.clear();
                    warm_ready_flag_.store(false, std::memory_order_relaxed);
                }
            }
            warm_cv_.notify_all();
            if (probe_ws) {
                LOGI("Assistant", "Standby Gemini Live closed (%s)",
                     ping_failed ? "ping_failed" : (peer_dropped ? "peer_closed" : "stop"));
                if (probe_ws->is_connected()) probe_ws->send_close(1000);
                probe_ws->close();
                if (peer_dropped || ping_failed) {
                    std::lock_guard<std::mutex> lk(warm_mu_);
                    warm_next_try_ms_ = steady_now_ms() + 1500;
                }
                continue;
            }
        }

        if (stale_or_recycle) {
            close_standby("recycle_or_config");
            continue;
        }

        if (!need_connect) {
            std::unique_lock<std::mutex> lk(warm_mu_);
            warm_cv_.wait_for(lk, std::chrono::milliseconds(250), [this] {
                return warm_stop_.load() || !running_.load() ||
                       warm_invalidate_req_.load() || warm_yield_.load();
            });
            continue;
        }

        // Connect and pre-warm all the way past setupComplete outside warm_mu_.
        const int64_t t0 = steady_now_ms();
        auto ws = std::make_unique<TlsWsClient>();
        {
            std::lock_guard<std::mutex> alk(warm_abort_mu_);
            warm_abort_target_ = ws.get();
        }
        auto clear_abort_target = [&]() {
            std::lock_guard<std::mutex> alk(warm_abort_mu_);
            if (warm_abort_target_ == ws.get()) warm_abort_target_ = nullptr;
        };

        AssistantConfig eff = c;
        eff.google_search = google_search;
        const std::string baked_dt = now_dt_minute();
        const std::string baked_ctx = cb_.get_runtime_context ? cb_.get_runtime_context() : std::string();
        const json::Value setup_msg = build_setup_json(eff, false, false, SessionStyle::Normal);
        bool affective_in_setup = false;
        if (const auto* setup = setup_msg.get("setup"); setup && setup->is_obj()) {
            if (const auto* gc = setup->get("generationConfig"); gc && gc->is_obj()) {
                const auto* ad = gc->get("enableAffectiveDialog");
                affective_in_setup = ad && ad->as_bool(false);
            }
        }
        const std::string setup_json_str = setup_msg.dump(-1);
        const std::string ws_path = std::string(kGeminiWsPathPrefix) + url_encode_query(c.gemini_api_key);
        std::string err;
        bool connected = use_proxy
            ? connect_best_proxy(*ws, c.gemini_proxy_host, ws_path, kCaBundlePath, err, 8000)
            : ws->connect(kGeminiHost, kGeminiPort, ws_path, kCaBundlePath, err, 8000);

        bool setup_ok = false;
        bool tried_alt = false;
        auto attempt_setup = [&]() -> bool {
            if (!connected) return false;
            if (!ws->send_text(setup_json_str)) return false;
            const int64_t deadline = steady_now_ms() + 10000;
            while (!warm_stop_.load() && running_.load() && !warm_yield_.load() &&
                   !mic_muted_.load() && !is_active() && ws->is_connected() &&
                   steady_now_ms() < deadline) {
                WsFrame frame;
                std::string rerr;
                const WsRecvStatus rst = ws->recv_frame(frame, 100, rerr);
                if (rst == WsRecvStatus::Timeout) continue;
                if (rst != WsRecvStatus::Frame) {
                    err = rerr.empty() ? ("close_" + std::to_string(frame.close_code)) : rerr;
                    if (warm_pool && warm_pick.index >= 0 &&
                        (frame.close_code == 1011 || frame.close_code == 1013 ||
                         GeminiKeyPool::is_quota_error(0, err))) {
                        warm_pool->report_quota_error(warm_pick.index, GeminiKeyPool::is_daily_quota_error(err));
                    }
                    if (frame.close_code == 1008 && !gemini_live4_fallback_.load() &&
                        (c.gemini_model.empty() || c.gemini_model == "gemini-4-live" || c.gemini_model == "models/gemini-4-live")) {
                        LOGW("Assistant", "Gemini Live pre-warm model rejected (close 1008); falling back to gemini-3.8-live");
                        gemini_live4_fallback_.store(true);
                    }
                    return false;
                }
                if (frame.opcode == 0x01 || frame.opcode == 0x02) {
                    const auto events = parse_gemini_server_json(frame.payload);
                    for (const auto& ev : events) {
                        if (ev.kind == live::LiveEvent::Kind::Ready) {
                            if (warm_pool && warm_pick.index >= 0) warm_pool->report_success(warm_pick.index);
                            return true;
                        }
                    }
                }
            }
            return false;
        };

        setup_ok = attempt_setup();
        if (!setup_ok && has_proxy_cfg && !tried_alt &&
            !warm_stop_.load() && running_.load() && !warm_yield_.load() && !mic_muted_.load() && !is_active()) {
            tried_alt = true;
            ws->close();
            use_proxy = !use_proxy;
            err.clear();
            connected = use_proxy
                ? connect_best_proxy(*ws, c.gemini_proxy_host, ws_path, kCaBundlePath, err, 8000)
                : ws->connect(kGeminiHost, kGeminiPort, ws_path, kCaBundlePath, err, 8000);
            setup_ok = attempt_setup();
        }
        clear_abort_target();

        if (!setup_ok) {
            ws->close();
            if (!warm_stop_.load() && running_.load() && !warm_yield_.load() && !mic_muted_.load()) {
                std::lock_guard<std::mutex> lk(warm_mu_);
                const int idx = std::min(warm_fail_count_, static_cast<int>(sizeof(kBackoffMs) / sizeof(kBackoffMs[0])) - 1);
                const int delay_ms = kBackoffMs[idx];
                warm_fail_count_++;
                warm_next_try_ms_ = steady_now_ms() + delay_ms;
                LOGW("Assistant", "Gemini Live pre-warm failed (%s); retry in %ds",
                     err.empty() ? "aborted/timeout" : err.c_str(), delay_ms / 1000);
            }
            continue;
        }

        const std::string final_key = build_warm_gemini_key(c, use_proxy, google_search);
        const int64_t ready_ms = steady_now_ms();
        bool stored = false;
        std::unique_ptr<TlsWsClient> displaced_ws;
        {
            std::lock_guard<std::mutex> lk(warm_mu_);
            if (!warm_stop_.load() && running_.load() && !warm_yield_.load() &&
                !mic_muted_.load() && !is_active()) {
                use_proxy_host_.store(use_proxy);
                displaced_ws = std::move(warm_.ws);
                warm_.ws = std::move(ws);
                warm_.key = final_key;
                warm_.runtime_ctx = baked_ctx;
                warm_.baked_dt = baked_dt;
                warm_.use_proxy = use_proxy;
                warm_.proxy_host = c.gemini_proxy_host;
                warm_.google_search = google_search;
                warm_.affective_in_setup = affective_in_setup;
                warm_.created_ms = ready_ms;
                warm_.last_ping_ms = ready_ms;
                warm_fail_count_ = 0;
                warm_next_try_ms_ = 0;
                warm_ready_flag_.store(true, std::memory_order_relaxed);
                stored = true;
            }
        }
        if (displaced_ws) displaced_ws->close();
        if (!stored) {
            if (ws->is_connected()) ws->send_close(1000);
            ws->close();
        } else {
            LOGI("Assistant", "Gemini Live pre-warmed and ready (via=%s, total=%lldms)",
                 use_proxy ? c.gemini_proxy_host.c_str() : "direct",
                 static_cast<long long>(ready_ms - t0));
        }
    }
}

void AssistantManager::run_turn(uint64_t sid, TriggerSource src, std::string initial_text,
                                AssistantConfig cfg_snap, bool announcement,
                                std::vector<ContextTurn> replay_context, SessionStyle style) {
    bool openai = uses_openai(cfg_snap);
    bool openai_oauth_realtime = false;
    std::string oauth_rt_key;
    std::string oauth_rt_model;
    std::vector<std::string> oauth_rt_hosts;
    const auto realtime_start_ms = steady_now_ms();
    std::unique_ptr<TlsWsClient> ws_owner;
    bool prepared_direct = false;
    ReadyRealtime standby;
    bool standby_used = false;
    bool initial_service_text_pending = src == TriggerSource::Text && style != SessionStyle::Normal;
    const char* prov = active_provider_label(cfg_snap);
    LOGI("Assistant", "Session #%llu started (src=%s, provider=%s, model=%s, voice=%s)",
         static_cast<unsigned long long>(sid),
         src == TriggerSource::WakeWord ? "wake" : (src == TriggerSource::Text ? "text" : "manual"),
         prov,
         active_model(cfg_snap).c_str(),
         active_voice(cfg_snap).c_str());

    if (running_.load() && !session_abort_.load() &&
        uses_chatgpt_oauth(cfg_snap) && style != SessionStyle::Home &&
        cb_.is_chatgpt_oauth_logged_in && cb_.is_chatgpt_oauth_logged_in() &&
        cb_.mint_chatgpt_realtime_key) {
        std::string rt_err;
        uint64_t claim_generation = 0;
        {
            std::unique_lock<std::mutex> lock(warm_mu_);
            // Do not wait for a token or a TLS handshake. A socket health
            // check normally takes one short recv and can finish first.
            if (rt_probing_) warm_cv_.wait_for(lock, std::chrono::milliseconds(12),
                [this] { return !rt_probing_ || session_abort_ || !running_; });
            if (rt_io_) {
                rt_cancel_ = true;
                rt_io_->request_abort();
            }
            if (next_rt_.ws && cfg_snap.fast_realtime_followup && cfg_snap.openai_oauth_proxy == "direct" &&
                style == SessionStyle::Normal && !announcement && !rt_cancel_ && !session_abort_ && !mic_muted_ &&
                next_rt_.voice == cfg_snap.openai_oauth_voice &&
                next_rt_.model == cfg_snap.openai_oauth_realtime_model) {
                claim_generation = rt_generation_;
                standby = std::move(next_rt_);
            } else if (next_rt_.ws) {
                // A preview or a different voice must not leave a second
                // authenticated socket idle during the foreground turn.
                rt_cancel_ = true;
                next_rt_.ws->request_abort();
            }
        }
        if (standby.ws) {
            const bool healthy = check_realtime(standby,false);
            std::unique_lock<std::mutex> lock(warm_mu_);
            const bool current = rt_generation_ == claim_generation && !rt_cancel_ && !session_abort_ &&
                                 !mic_muted_ && running_ && !warm_stop_;
            if (healthy && current) {
                ws_owner = std::move(standby.ws);
                oauth_rt_model = standby.model;
                standby_used = true;
            } else {
                if (current) rt_backoff_.failed(steady_now_ms(),true);
                lock.unlock();
                standby = {};
            }
        }
        // A direct route is known before minting the per-turn secret. Overlap
        // connection setup with the normal foreground login flow.
        std::future<bool> transport;
        if (!standby_used && cfg_snap.openai_oauth_proxy == "direct") {
            ws_owner = std::make_unique<TlsWsClient>();
            try {
                transport = std::async(std::launch::async, [client = ws_owner.get()] {
                    return client->prepare_direct(openai_rt::kHost, openai_rt::kPort, kCaBundlePath, 2500);
                });
            } catch (const std::system_error&) {
                // A failed worker launch leaves the original serial login intact.
            }
        }
        const bool minted = standby_used || (cb_.mint_chatgpt_realtime_key(cfg_snap, oauth_rt_key, oauth_rt_model,
            oauth_rt_hosts, rt_err, &session_abort_) && !oauth_rt_key.empty());
        const auto mint_ms = steady_now_ms() - realtime_start_ms;
        if (transport.valid()) {
            while (minted && running_.load() && !session_abort_.load() &&
                   transport.wait_for(std::chrono::milliseconds(25)) != std::future_status::ready) {}
            if (!minted || session_abort_.load() || !running_.load()) ws_owner->request_abort();
            try { prepared_direct = transport.get(); } catch (...) { prepared_direct = false; }
            if (!prepared_direct || !minted) ws_owner.reset();
        }
        if (minted) {
            LOGI("Assistant", "Realtime direct prepared=%d auth=%lldms ready=%lldms", int(prepared_direct),
                 static_cast<long long>(mint_ms), static_cast<long long>(steady_now_ms() - realtime_start_ms));
            openai = true;
            openai_oauth_realtime = true;
            cfg_snap.openai_voice = cfg_snap.openai_oauth_voice;
            cfg_snap.openai_model = oauth_rt_model.empty() ? cfg_snap.openai_oauth_realtime_model : oauth_rt_model;
            {
                std::lock_guard<std::mutex> lk(hist_mu_);
                last_route_ = "chatgpt_oauth_realtime";
            }
            LOGI("Assistant", "ChatGPT OAuth Realtime voice ready (model=%s, voice=%s, proxyHosts=%zu)",
                 cfg_snap.openai_model.c_str(), cfg_snap.openai_voice.c_str(), oauth_rt_hosts.size());
        } else if (!session_abort_.load()) {
            LOGW("Assistant", "ChatGPT OAuth Realtime unavailable (%s); falling back to Codex voice loop",
                 rt_err.c_str());
        }
    }

    auto finish_routed_turn = [&]() {
        if (remote_recording_.exchange(false) && cb_.stop_remote_capture) cb_.stop_remote_capture();
        remote_end_pending_.store(false);
        remote_turn_.store(false);
        { std::lock_guard<std::mutex> lk(tx_mu_); tx_pcm_.clear(); tx_texts_.clear(); }
        invalidate_full_barge();
        initial_wake_command_.store(false);
        if (!preserve_dialogue_on_exit_.load()) {
            std::lock_guard<std::mutex> lk(hist_mu_);
            conversation_.clear();
        }
        wake_suppress_until_ms_.store(steady_now_ms()+450);
        wake_word_.set_paused(mic_muted_.load());
        set_state(AssistantState::Idle);
    };

    const bool routed_text = !openai && cfg_snap.routing != "live" && !announcement && style == SessionStyle::Normal;
    if (!openai_oauth_realtime && route_turn(sid, src, initial_text, cfg_snap, announcement, style)) {
        finish_routed_turn();
        return;
    }
    struct WarmYieldGuard {
        std::atomic<bool>& yield;
        std::mutex& mu;
        std::condition_variable& cv;
        int64_t& next_try_ms;
        explicit WarmYieldGuard(std::atomic<bool>& y, std::mutex& m, std::condition_variable& c, int64_t& n)
            : yield(y), mu(m), cv(c), next_try_ms(n) { yield.store(true); }
        ~WarmYieldGuard() {
            {
                std::lock_guard<std::mutex> lk(mu);
                next_try_ms = std::max(next_try_ms, steady_now_ms() + 400);
            }
            yield.store(false);
            cv.notify_all();
        }
    } warm_guard(warm_yield_, warm_mu_, warm_cv_, warm_next_try_ms_);

    const int64_t session_t0_ms = steady_now_ms();
    // OpenAI uses direct route cleanly.
    const bool has_proxy_cfg = openai ? false : !cfg_snap.gemini_proxy_host.empty();
    if (openai && !cfg_snap.openai_proxy_host.empty()) {
        LOGW("Assistant", "openaiProxyHost '%s' is not supported in this build; using the direct route",
             cfg_snap.openai_proxy_host.c_str());
    }
    bool cur_use_proxy = openai ? false : ((use_proxy_host_.load() || is_proxy_route_preferred()) && has_proxy_cfg);
    bool cur_google_search = openai ? false : (cfg_snap.google_search && !search_quota_unsupported_.load());
    bool retried_route = false;
    bool retried_search = false;
    bool used_warm = false;
    bool retried_warm = false;
    bool warm_affective = false;
    std::string warm_baked_ctx;
    std::string warm_baked_dt;

    std::shared_ptr<GeminiKeyPool> session_key_pool;
    GeminiKeyPool::Pick gemini_pick;
    int gemini_key_rotations = 0;
    if (!openai) {
        {
            std::lock_guard<std::mutex> kplk(key_pool_mu_);
            session_key_pool = gemini_key_pool_;
        }
        if (session_key_pool) {
            session_key_pool->configure(cfg_snap.gemini_api_key, cfg_snap.gemini_fallback_keys);
            gemini_pick = session_key_pool->pick_key();
            if (!gemini_pick.key.empty()) {
                cfg_snap.gemini_api_key = gemini_pick.key;
                if (gemini_pick.using_fallback) {
                    LOGI("Assistant", "Gemini Live session using fallback key #%d (primary in cooldown)", gemini_pick.index);
                }
            }
        }
    }

    const bool warm_eligible = !openai && !announcement && style == SessionStyle::Normal &&
                               src != TriggerSource::Remote;
    if (warm_eligible) {
        const std::string wk = build_warm_gemini_key(cfg_snap, cur_use_proxy, cur_google_search);
        bool wu = cur_use_proxy;
        bool wg = cur_google_search;
        if (take_warm_gemini(wk, wu, wg, warm_affective, warm_baked_ctx, warm_baked_dt, ws_owner)) {
            cur_use_proxy = wu;
            cur_google_search = wg;
            used_warm = true;
        }
    }
    if (!ws_owner) {
        ws_owner = std::make_unique<TlsWsClient>();
    }
    TlsWsClient& ws = *ws_owner;
    WsUpgradeInfo upgrade_info;
    std::string ws_path = openai ? openai_rt::ws_path(cfg_snap)
                                 : std::string(kGeminiWsPathPrefix) + url_encode_query(cfg_snap.gemini_api_key);
    std::vector<std::pair<std::string, std::string>> extra_headers =
        openai_oauth_realtime && !standby_used
            ? std::vector<std::pair<std::string, std::string>>{{"Authorization", "Bearer " + oauth_rt_key}}
            : (openai ? openai_rt::handshake_headers(cfg_snap)
                      : std::vector<std::pair<std::string, std::string>>());
    std::string err;
    bool fallback_to_codex = false;
    std::string codex_fallback_reason;

    std::atomic<bool> session_alive{true};
    // Runs for the whole session: an aborted session must keep tool_abort_ set while
    // the remaining tools of the batch are skipped, and the tool budget must keep ticking
    // even after the socket was pulled.
    std::thread abort_watcher([&]() {
        while (session_alive.load()) {
            if (session_abort_.load() || !running_.load()) {
                ws.request_abort();
                tool_abort_.store(true);
            }
            const int64_t deadline = tool_deadline_ms_.load();
            if (deadline != 0 && steady_now_ms() >= deadline) {
                tool_abort_.store(true);
                tool_deadline_ms_.store(0);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
        }
    });

    auto cleanup_watcher = [&]() {
        session_alive.store(false);
        if (abort_watcher.joinable()) abort_watcher.join();
    };

    // OpenAI adapter: one per connection, recreated after every reconnect.
    std::unique_ptr<openai_rt::Session> proto;
    {
        std::lock_guard<std::mutex> elk(echo_mu_);
        echo_tracker_.reset();
    }
    uint32_t seen_barge_seq = barge_in_seq_.load();
    uint64_t cur_hold_start_48k = 0;   // engine total when the current response's first chunk was queued
    uint64_t prev_hold_start_48k = 0;  // ... of the previous response (0 = none pending)
    uint32_t prev_hold_id = 0;

    // Search runs off-thread. The session remains the sole WebSocket reader and
    // preserves every data/terminal frame until normal event dispatch resumes.
    struct DeferredFrame { WsRecvStatus status; WsFrame frame; std::string error; };
    std::deque<DeferredFrame> search_frames;
    size_t search_frame_bytes = 0;
    auto receive_frame = [&](WsFrame& frame, int timeout, std::string& error) {
        if (search_frames.empty()) return ws.recv_frame(frame, timeout, error);
        auto item = std::move(search_frames.front());
        search_frames.pop_front();
        search_frame_bytes -= item.frame.payload.size();
        frame = std::move(item.frame);
        error = std::move(item.error);
        return item.status;
    };
    auto execute_search = [&](const std::string& name, const json::Value& args) {
        auto task = std::async(std::launch::async, [&]() {
            SessionToolCallScope tool_scope;
            if (name == "__short_music") return cb_.short_music_command
                ? cb_.short_music_command(args.get("action")->as_str(), args.get("dialogueContext")->as_bool(), &tool_abort_)
                : json::Value::make_obj();
            return cb_.execute_tool ? cb_.execute_tool(name, args, &tool_abort_) : json::Value::make_obj();
        });
        while (task.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
            if (session_abort_.load() || name_interrupt_pending_.load() || !running_.load())
                tool_abort_.store(true);
            WsFrame frame;
            std::string error;
            // recv_frame answers ping control frames internally. No concurrent TLS readers.
            const auto status = ws.recv_frame(frame, 20, error);
            if (status == WsRecvStatus::Timeout) continue;
            search_frame_bytes += frame.payload.size();
            search_frames.push_back({status, std::move(frame), std::move(error)});
            if (status == WsRecvStatus::Closed || status == WsRecvStatus::Error ||
                search_frame_bytes > 4 * 1024 * 1024 || search_frames.size() > 256) {
                tool_abort_.store(true);
                break;
            }
        }
        try { return task.get(); }
        catch (...) {
            auto failure = json::Value::make_obj();
            failure["ok"] = json::Value::make_bool(false);
            failure["error"] = json::Value::make_str("Поиск сейчас недоступен.");
            return failure;
        }
    };

    bool retried_affective = false;
    bool affective_in_setup = false;
    bool retried_live_model = false;

    bool setup_complete = false;
    bool model_turn_done = false;
    bool awaiting_playback_drain = false;
    bool stop_after_turn = false;
    auto follow_up = dialogue::FollowUp::End;
    bool voice_input = src != TriggerSource::Text;
    bool greeting = false;
    bool self_stop_requested = false;
    bool had_interaction = false;
    std::string search_question; // current user turn only; never use a stale previous question
    uint64_t active_context_turn = 0; // the sent/transcribed user request, not a queued UI prompt
    std::vector<std::pair<std::string, std::string>> pending_context_receipts;
    CommandTranscriptGate command_gate;
    GeminiSessionEvents gemini_events;
    bool command_has_context = !replay_context.empty();
    ArtistRequestContext artist_context;
    // Keep the interruption target for the entire ASR turn, even if the final
    // transcript arrives later than the short acoustic stop grace window.
    bool input_interrupted_reply = steady_now_ms() < named_reply_stop_until_ms_.load();
    auto begin_context_input = [&]() {
        if (openai) command_gate.reset();
        { std::lock_guard<std::mutex> lock(hist_mu_); command_has_context = !conversation_.snapshot().empty(); }
        search_question.clear();
        active_context_turn = 0;
        pending_context_receipts.clear();
    };
    bool go_away_received = false;
    QuietSpeech quiet_speech;
    bool reply_started = false;
    bool response_tag_open = false;
    bool barge_suppress_old_turn = false;
    int64_t barge_suppress_deadline_ms = 0;
    bool reported_first_audio = false;
    bool resume_after_tool = false;
    int64_t model_audio_ms = 0; // last audio chunk from the model in this session
    int64_t turn_closed_ms = 0; // when the client closed the user's turn; 0 while open

    auto session_start_tp = std::chrono::steady_clock::now();
    auto setup_deadline_tp = session_start_tp + std::chrono::seconds(10);
    auto listen_idle_since = session_start_tp;
    auto listen_unconfirmed_since = session_start_tp;
    auto last_pcm_flush_tp = session_start_tp;
    int64_t initial_speech_ms = last_speech_ms_.load();
    int64_t initial_voice_ms = last_voice_ms_.load();
    bool audio_sent_since_end = false;
    // Foreground mint or cold TLS setup may take longer than the entire
    // request. Its end cannot serve as the start of the already captured turn.
    const int64_t initial_audio_boundary_ms = src == TriggerSource::WakeWord
        ? realtime_start_ms - wake_capture_preroll_ms(cfg_snap.pre_roll_ms) : steady_now_ms();
    int64_t last_audio_end_ms = initial_audio_boundary_ms;

    // OpenAI adapter frames go out in order; the first failed send stops the batch.
    auto send_frames = [&](const std::vector<std::string>& frames) -> bool {
        for (auto& f : frames) {
            if (!ws.send_text(f)) return false;
        }
        return true;
    };

    MusicSpeechGate music_speech;
    auto send_client_text = [&](const std::string& t) -> bool {
        music_speech.reset();
        music_speech.transcript(t);
        if (openai) {
            if (!proto) return false;
            std::vector<std::string> tx;
            proto->send_text(t, tx);
            return send_frames(tx);
        }
        using json::Value;
        Value part = Value::make_obj();
        part["text"] = Value::make_str(t);
        Value parts = Value::make_arr();
        parts.push(std::move(part));
        Value turn = Value::make_obj();
        turn["role"] = Value::make_str("user");
        turn["parts"] = std::move(parts);
        Value turns = Value::make_arr();
        turns.push(std::move(turn));
        Value cc = Value::make_obj();
        cc["turns"] = std::move(turns);
        cc["turnComplete"] = Value::make_bool(true);
        Value msg = Value::make_obj();
        msg["clientContent"] = std::move(cc);
        return ws.send_text(msg.dump(-1));
    };

    auto send_audio_pcm = [&](const int16_t* samples, size_t n) -> bool {
        if (!samples || n == 0) return true;
        if (openai) {
            if (!proto) return false;
            std::vector<std::string> tx;
            proto->on_audio_16k(samples, n, tx);
            return send_frames(tx);
        }
        using json::Value;
        std::string b64 = b64::encode(reinterpret_cast<const uint8_t*>(samples), n * sizeof(int16_t));
        Value aud = Value::make_obj();
        aud["data"] = Value::make_str(std::move(b64));
        aud["mimeType"] = Value::make_str("audio/pcm;rate=16000");
        Value ri = Value::make_obj();
        ri["audio"] = std::move(aud);
        Value msg = Value::make_obj();
        msg["realtimeInput"] = std::move(ri);
        return ws.send_text(msg.dump(-1));
    };

    // Gemini Live keeps an automatic-VAD turn open indefinitely unless the client
    // explicitly ends the audio stream after silence. OpenAI manual turn mode:
    // commit the user's audio and ask for the response (deferred while one is active).
    auto send_audio_stream_end = [&](bool* out_committed = nullptr) -> bool {
        if (out_committed) *out_committed = false;
        if (openai) {
            if (!proto) return false;
            std::vector<std::string> tx;
            // The pre-roll includes the name even if the user paused to
            // hear the wake tone. A pending first item must not elicit "yes?".
            const bool gate = cfg_snap.openai_transcription &&
                (had_interaction || src==TriggerSource::WakeWord);
            LOGI("Assistant", "OpenAI voice commit: audio=%lldms gate=%d",
                 static_cast<long long>(proto->appended_ms()), gate ? 1 : 0);
            music_speech.reset();
            const bool committed = proto->end_turn(tx, gate);
            if (out_committed) *out_committed = committed;
            for (const auto& frame : tx) {
                json::Value msg;
                if (json::Parser::parse(frame, msg) && msg.get("type") &&
                    msg.get("type")->as_str() == "input_audio_buffer.commit") begin_context_input();
            }
            return send_frames(tx);
        }
        using json::Value;
        Value ri = Value::make_obj();
        ri["audioStreamEnd"] = Value::make_bool(true);
        begin_context_input();
        Value msg = Value::make_obj();
        msg["realtimeInput"] = std::move(ri);
        if (out_committed) *out_committed = true;
        return ws.send_text(msg.dump(-1));
    };

    std::string live_user_item_id, last_user_item_id;
    auto flush_live_user = [&]() {
        std::string u;
        {
            std::lock_guard<std::mutex> lk(hist_mu_);
            u = trim_str(live_user_text_);
            if (!u.empty()) {
                last_user_text_ = u;
                last_user_item_id = live_user_item_id;
            }
            live_user_text_.clear();
        }
        if (!u.empty()) {
            active_context_turn = append_history("user", u, !announcement);
            if (active_context_turn && !pending_context_receipts.empty()) {
                std::lock_guard<std::mutex> hlk(hist_mu_);
                for (const auto& receipt : pending_context_receipts)
                    conversation_.record_tool_receipt(active_context_turn, receipt.first, receipt.second);
                pending_context_receipts.clear();
            }
            emit_event("message", "user", u);
            if (cb_.on_final_user_text) cb_.on_final_user_text(u);

            // ToolCalls owns Bluetooth changes. Transcript flushing must be
            // side-effect free even for partial transcripts and questions.
            const auto wake_pfx = recovery_wake_prefix(u, cfg_snap.kws_keywords);
            self_stop_requested = is_assistant_stop_request(utf8_to_lower_ru(u), wake_pfx);
            if (self_stop_requested || is_goodnight_or_farewell_sleep_phrase(u, wake_pfx)) {
                stop_after_turn = true;
            }
            if (!announcement && cb_.match_manual_scene) {
                const std::string cand = local_voice::scene_candidate_phrase(utf8_to_lower_ru(u), wake_pfx);
                if (!cand.empty() && !cb_.match_manual_scene(cand).empty()) {
                    stop_after_turn = true;
                }
            }
        }
    };

    auto flush_live_model = [&]() {
        std::string m;
        {
            std::lock_guard<std::mutex> lk(hist_mu_);
            m = trim_str(live_model_text_);
            if (!m.empty()) last_model_text_ = m;
            live_model_text_.clear();
        }
        if (!m.empty()) {
            append_history("model", m, !announcement);
            emit_event("message", "model", m);
        }
        return m;
    };

    bool fatal_error = false;
    std::string pending_voice_greeting, command_error_reply;
    bool command_error_mode = false;
    bool command_retry_requested = false, retry_prompt_active = false;
    while (running_.load() && !session_abort_.load()) {
        AssistantConfig eff_cfg = cfg_snap;
        eff_cfg.google_search = cur_google_search;
        const bool warm_active = used_warm && !retried_warm && !retried_route && !retried_search &&
                                 !command_error_mode && !announcement && style == SessionStyle::Normal &&
                                 src != TriggerSource::Remote && !openai;
        // A pre-warmed socket can be consumed at most once; subsequent reconnect passes must open cold.
        if (warm_active) used_warm = false;
        std::string setup_json_str;
        affective_in_setup = false;
        if (warm_active) {
            affective_in_setup = warm_affective;
        } else if (!openai) {
            const json::Value setup_msg = build_setup_json(
                eff_cfg, announcement || command_error_mode, src == TriggerSource::Remote, style);
            if (const auto* setup = setup_msg.get("setup"); setup && setup->is_obj()) {
                if (const auto* gc = setup->get("generationConfig"); gc && gc->is_obj()) {
                    const auto* ad = gc->get("enableAffectiveDialog");
                    affective_in_setup = ad && ad->as_bool(false);
                }
            }
            setup_json_str = setup_msg.dump(-1);
        }
        std::string connect_host = cur_use_proxy ? cfg_snap.gemini_proxy_host : "";
        err.clear();
        bool connected = false;
        const bool from_standby = standby_used;
        if (standby_used) {
            standby_used = false;
            connected = ws.is_connected();
            LOGI("Assistant", "ChatGPT OAuth Realtime WS connected via standby after %lldms",
                 static_cast<long long>(steady_now_ms() - realtime_start_ms));
        } else if (warm_active) {
            connected = ws.is_connected();
        } else if (openai_oauth_realtime) {
            const std::vector<std::string> hosts =
                oauth_rt_hosts.empty() ? std::vector<std::string>{""} : oauth_rt_hosts;
            for (const auto& h : hosts) {
                if (session_abort_.load() || !running_.load()) break;
                upgrade_info = WsUpgradeInfo{};
                err.clear();
                if (ws.connect(openai_rt::kHost, openai_rt::kPort, ws_path, kCaBundlePath, err, 8000,
                               h, false, extra_headers, &upgrade_info, /*fetch_error_body=*/true)) {
                    connected = true;
                    LOGI("Assistant", "ChatGPT OAuth Realtime WS connected via '%s' after %lldms",
                         h.empty() ? "direct" : h.c_str(), static_cast<long long>(steady_now_ms() - realtime_start_ms));
                    break;
                }
                LOGW("Assistant", "ChatGPT OAuth Realtime WS via '%s' failed (http=%d): %s",
                     h.empty() ? "direct" : h.c_str(), upgrade_info.status, openai_rt::scrub_secrets(err).c_str());
                if (upgrade_info.status == 400 || upgrade_info.status == 401 || upgrade_info.status == 404) break;
            }
        } else if (openai) {
            connected = ws.connect(openai_rt::kHost, openai_rt::kPort, ws_path, kCaBundlePath, err, 8000,
                                   "", false, extra_headers, &upgrade_info, /*fetch_error_body=*/true);
        } else {
            connected = cur_use_proxy
                ? connect_best_proxy(ws, connect_host, ws_path, kCaBundlePath, err, 8000)
                : ws.connect(kGeminiHost, kGeminiPort, ws_path, kCaBundlePath, err, 8000);
        }
        if (!connected) {
            if (session_abort_.load() || !running_.load()) {
                break;
            }
            if (!openai && session_key_pool && gemini_pick.index >= 0 &&
                gemini_key_rotations < std::max(1, gemini_pick.total_keys - 1) &&
                GeminiKeyPool::is_quota_error(upgrade_info.status, err)) {
                const int failed_idx = gemini_pick.index;
                if (session_key_pool->report_quota_error(failed_idx, GeminiKeyPool::is_daily_quota_error(err))) {
                    const auto next_pick = session_key_pool->pick_key(GeminiKeyPool::wall_now_sec(), failed_idx);
                    if (!next_pick.key.empty() && next_pick.index != failed_idx) {
                        LOGW("Assistant", "Gemini connect quota error on key #%d (%s); rotating to key #%d",
                             failed_idx, err.c_str(), next_pick.index);
                        gemini_pick = next_pick;
                        ++gemini_key_rotations;
                        cfg_snap.gemini_api_key = gemini_pick.key;
                        ws_path = std::string(kGeminiWsPathPrefix) + url_encode_query(cfg_snap.gemini_api_key);
                        continue;
                    }
                }
            }
            if (openai_oauth_realtime && !had_interaction) {
                fallback_to_codex = true;
                codex_fallback_reason = upgrade_info.status != 0
                    ? ("Realtime WS HTTP " + std::to_string(upgrade_info.status))
                    : ("Realtime WS: " + openai_rt::scrub_secrets(err));
                LOGW("Assistant", "ChatGPT OAuth Realtime WS failed (%s); falling back to Codex voice loop",
                     codex_fallback_reason.c_str());
                break;
            }
            if (!retried_route && has_proxy_cfg) {
                retried_route = true;
                cur_use_proxy = !cur_use_proxy;
                LOGW("Assistant", "Gemini connect via '%s' failed (%s); retrying via '%s'",
                     connect_host.empty() ? kGeminiHost : connect_host.c_str(),
                     err.c_str(),
                     cur_use_proxy ? cfg_snap.gemini_proxy_host.c_str() : kGeminiHost);
                continue;
            }
            if (openai && upgrade_info.status != 0) {
                // The edge answered with an HTTP error instead of the upgrade: classify by
                // the body code first (geo block vs key vs quota vs Cloudflare).
                const auto ei = openai_rt::classify_upgrade_failure(upgrade_info, err);
                LOGW("Assistant", "OpenAI upgrade rejected (HTTP %d, kind=%d): %s",
                     upgrade_info.status, static_cast<int>(ei.kind), ei.detail.c_str());
                set_error(ei.text, src != TriggerSource::Text);
            } else {
                set_error(std::string("Подключение к ") + prov + ": " +
                              (openai ? openai_rt::scrub_secrets(err) : err),
                          src != TriggerSource::Text);
            }
            fatal_error = true;
            break;
        }

        auto wake_addresses = cfg_snap.kws_keywords + "\n" + cfg_snap.name;
        if (cfg_snap.wake_phrase == "yandex") wake_addresses += "\nЯндекс";
        else if (is_alisa_name(cfg_snap.name)) wake_addresses += "\nАлиса\nАлис";
        if (openai) {
            // No client setup frame: the server speaks first (session.created), the
            // adapter answers with session.update once it sees it.
            openai_rt::SessionParams params;
            params.voice = cfg_snap.openai_voice;
            params.announcement = announcement || command_error_mode;
            params.transcription = cfg_snap.openai_transcription;
            if (src==TriggerSource::WakeWord && params.transcription) {
                params.wake_addresses = wake_addresses;
            }
            params.turn_mode = cfg_snap.openai_turn_mode;
            params.vad_silence_ms = cfg_snap.vad_silence_ms;
            params.instructions = build_session_prompt(cfg_snap, style);
            if (style == SessionStyle::Normal && !announcement && !command_error_mode) {
                params.instructions +=
                    "\nЖивой разговор. Дай договорить. Если предстоит поиск, прогноз погоды или долгая проверка, "
                    "сразу скажи одну короткую естественную реплику и в том же ответе вызывай инструмент. "
                    "Например, «Угу, сейчас посмотрю» или «Так, проверю прогноз». Меняй формулировку по смыслу. "
                    "Не обещай результат заранее. Одной реплики достаточно на всю цепочку. Затем сразу сообщи результат. "
                    "На быстрый вопрос отвечай сразу. Для громкости, музыки, остановки, управления экраном, "
                    "тихих команд и просьбы ответить дословно никаких вводных слов. "
                    "Не произноси имя активации и служебные статусы.\n";
            }
            params.tools = openai_rt::convert_tool_decls(build_tool_decls(cfg_snap, "openai",
                                                                          cb_.get_plugin_tools ? cb_.get_plugin_tools() : json::Value::make_arr()));
            if (command_error_mode) params.instructions = "Произнеси только переданную короткую фразу ошибки, дословно. Не добавляй объяснений.";
            params.keywords = openai_rt::clean_keywords(transcription_keywords(cfg_snap));
            params.event_id_prefix = "evt" + std::to_string(sid);
            proto.reset(new openai_rt::Session(params));
            proto->reset_resampler();
            seen_barge_seq = barge_in_seq_.load();
            LOGI("Assistant", "OpenAI Realtime connected wss://%s%s (voice=%s)",
                 openai_rt::kHost, ws_path.c_str(), cfg_snap.openai_voice.c_str());
        } else if (!warm_active) {
            // Send BidiGenerateContentSetup
            if (!ws.send_text(setup_json_str)) {
                ws.close();
                if (!session_abort_.load() && running_.load() && !retried_route && has_proxy_cfg) {
                    retried_route = true;
                    cur_use_proxy = !cur_use_proxy;
                    LOGW("Assistant", "Failed to send Gemini setup; retrying via '%s'",
                         cur_use_proxy ? cfg_snap.gemini_proxy_host.c_str() : kGeminiHost);
                    continue;
                }
                if (!session_abort_.load() && running_.load()) {
                    set_error("Не удалось отправить setup в Gemini Live", src != TriggerSource::Text);
                    fatal_error = true;
                }
                break;
            }
        }

        setup_complete = warm_active;
        bool retry_warm_cold = false;
        bool retry_alternate = false;
        bool retry_without_search = false;
        bool retry_without_affective = false;
        bool retry_fallback_model = false;
        bool retry_rotate_key = false;
        bool switch_voice_now = false;
        bool switch_persona_now = false;
        bool profile_switch = false; // persona/profile override changed by a plugin tool
        bool silent_turn = false;
        bool model_spoke_this_turn = false;
        bool session_done = false;
        model_turn_done = false;
        awaiting_playback_drain = false;
        stop_after_turn = false;
        had_interaction = false;
        go_away_received = false;
        barge_suppress_old_turn = false;
        barge_suppress_deadline_ms = 0;
        search_frames.clear();
        search_frame_bytes = 0;
        // The adapter must receive the saved session.created AFTER resetting
        // the connection queues. Never replay it on later reconnects.
        if (!standby.hello.empty()) {
            WsFrame hello;
            hello.opcode = 1;
            hello.payload.swap(standby.hello);
            search_frame_bytes = hello.payload.size();
            search_frames.push_back({WsRecvStatus::Frame,std::move(hello),{}});
        }
        turn_closed_ms = 0;
        model_audio_ms = 0;
        reply_started = false;
        response_tag_open = false;
        quiet_speech = {};
        quiet_reply_active_.store(false);
        music_speech.reset();
        command_gate.reset();
        gemini_events = GeminiSessionEvents{};
        artist_context.clear();
        search_question.clear();
        active_context_turn = 0;
        pending_context_receipts.clear();

        session_start_tp = std::chrono::steady_clock::now();
        setup_deadline_tp = session_start_tp + std::chrono::seconds(from_standby ? 3 : 10);
        listen_idle_since = session_start_tp;
        listen_unconfirmed_since = session_start_tp;
        last_pcm_flush_tp = session_start_tp;
        initial_speech_ms = last_speech_ms_.load();
        initial_voice_ms = last_voice_ms_.load();
        audio_sent_since_end = false;
        last_audio_end_ms = initial_audio_boundary_ms; // do not erase speech recorded during TLS/setup
        WakeInputBoundary wake_boundary;

        // Provider-neutral dispatch of one LiveEvent. Returns false to stop
        // processing the rest of the frame (the legacy handlers' early returns).
        auto reset_after_interrupt = [&]() {
            follow_up = dialogue::FollowUp::End;
            voice_input = true;
            greeting = false;
            artist_context.clear();
            input_interrupted_reply = reply_started || had_interaction ||
                steady_now_ms() < named_reply_stop_until_ms_.load();
            command_gate.reset();
            search_question.clear();
            command_error_reply.clear();
            command_retry_requested = false;
            retry_prompt_active = false;
            music_speech.reset();
            if (cb_.clear_playback) cb_.clear_playback();
            flush_live_user();
            flush_live_model();
            interrupt_context();
            response_tag_open = false;
            barge_suppress_old_turn = false;
            barge_suppress_deadline_ms = 0;
            model_turn_done = false;
            model_spoke_this_turn = false;
            awaiting_playback_drain = false;
            stop_after_turn = false;
            self_stop_requested = false;
            silent_turn = false;
            quiet_reply_active_.store(false);
            quiet_speech = {};
            reply_started = false;
            audio_sent_since_end = false;
            last_audio_end_ms = openai && uncommitted_speech_.load()
                ? last_voice_ms_.load() - 1 : steady_now_ms();
            listen_idle_since = std::chrono::steady_clock::now();
            listen_unconfirmed_since = listen_idle_since;
            turn_closed_ms = 0; // the mic is open again after an interruption
            set_state(AssistantState::Listening);
        };

        auto dispatch_event_raw = [&](const live::LiveEvent& ev) -> bool {
            using json::Value;
            switch (ev.kind) {
            case live::LiveEvent::Kind::Error: {
                if (openai) {
                    const std::string detail = proto ? proto->last_error_detail() : std::string();
                    if (ev.error_kind == live::ErrorKind::None) {
                        LOGI("Assistant", "OpenAI benign error: %s", detail.c_str());
                        return true;
                    }
                    if (ev.fatal) {
                        LOGW("Assistant", "OpenAI fatal error: %s", detail.c_str());
                        set_error(ev.text, src != TriggerSource::Text);
                        return false;
                    }
                    LOGW("Assistant", "OpenAI recoverable error: %s", detail.c_str());
                    {
                        std::lock_guard<std::mutex> lk(hist_mu_);
                        last_error_ = ev.text;
                    }
                    emit_event("error", "", ev.text);
                    return true;
                }
                const std::string& em = ev.text.empty() ? std::string("Gemini API error") : ev.text;
                // Two independent hints, as in the legacy handler: a message may match both.
                const bool geo_hint = contains_ci(em, "location") || contains_ci(em, "region") ||
                                      contains_ci(em, "country") || contains_ci(em, "unavailable");
                const bool quota_hint = contains_ci(em, "quota") || contains_ci(em, "billing") ||
                                        contains_ci(em, "plan") || GeminiKeyPool::is_quota_error(0, em);
                if (!setup_complete && !retried_route && has_proxy_cfg && geo_hint) {
                    if (cur_use_proxy) invalidate_proxy_selection(cfg_snap.gemini_proxy_host);
                    if (cb_.on_geo_blocked) cb_.on_geo_blocked();
                    LOGW("Assistant", "Pre-setup JSON error (%s); retrying via '%s'",
                         em.c_str(), !cur_use_proxy ? cfg_snap.gemini_proxy_host.c_str() : kGeminiHost);
                    retry_alternate = true;
                    return false;
                }
                if (!openai && session_key_pool && gemini_pick.index >= 0 &&
                    gemini_key_rotations < std::max(0, gemini_pick.total_keys - 1) &&
                    GeminiKeyPool::is_quota_error(0, em) && !model_spoke_this_turn) {
                    const int failed_idx = gemini_pick.index;
                    if (session_key_pool->report_quota_error(failed_idx, GeminiKeyPool::is_daily_quota_error(em))) {
                        const auto next_pick = session_key_pool->pick_key(GeminiKeyPool::wall_now_sec(), failed_idx);
                        if (!next_pick.key.empty() && next_pick.index != failed_idx) {
                            LOGW("Assistant", "Gemini API quota error on key #%d (%s); rotating to key #%d",
                                 failed_idx, em.c_str(), next_pick.index);
                            gemini_pick = next_pick;
                            ++gemini_key_rotations;
                            cfg_snap.gemini_api_key = gemini_pick.key;
                            ws_path = std::string(kGeminiWsPathPrefix) + url_encode_query(cfg_snap.gemini_api_key);
                            retry_rotate_key = true;
                            return false;
                        }
                    }
                }
                if (!setup_complete && !retried_search && cur_google_search && quota_hint) {
                    LOGW("Assistant", "Pre-setup quota error (%s); retrying without googleSearch", em.c_str());
                    retry_without_search = true;
                    return false;
                }
                set_error(em, src != TriggerSource::Text);
                return false;
            }
            case live::LiveEvent::Kind::GoingAway: {
                LOGW("Assistant", "Gemini goAway received (timeLeft=%s)", ev.text.c_str());
                go_away_received = true;
                return true;
            }
            case live::LiveEvent::Kind::ToolCalls: {
                resume_after_tool = true;
                // The history can still contain the previous turn after a flush.
                // Only a settled transcript or the current typed request can
                // authorize settings changes. A timed-out prefix cannot.
                const bool settled = command_gate.text.empty() || command_gate.ready(openai, steady_now_ms());
                const std::string request = settled ?
                    (command_gate.text.empty() ? search_question : command_gate.text) : std::string();
                const auto wake_name = recovery_wake_prefix(request, cfg_snap.kws_keywords);
                flush_live_user();
                had_interaction = true;
                model_turn_done = false;
                set_state(AssistantState::Thinking);
                if (!openai && ev.calls.empty()) return true; // legacy: no functionCalls array -> nothing to answer
                if (proto) proto->mark_tools_running(true);

                json::Value fresps = json::Value::make_arr();
                std::vector<std::pair<std::string, json::Value>> results;
                std::vector<std::pair<std::string, std::string>> pending_media_images;
                std::string screenshot;
                const bool compound = compound_command(request) || ev.calls.size() > 1;
                // Even a pending transcript can narrow an action, never authorize one.
                const bool only_focus=screen_focus::only(settled ? request : command_gate.text);
                bool tool_error_seen = false;
                for (const auto& call : ev.calls) {
                    const std::string& id = call.id;
                    std::string name = call.name;
                    json::Value args = call.args;
                    // A late transcript may arrive after the short-command gate.
                    // Correct a single mistaken media call, never a compound turn.
                    if (!compound && ev.calls.size()==1 && args.is_obj() && !args.get("__over_budget") &&
                        !args.get("__invalid_args") && (name=="music_control" || name=="play_video" || name=="manage_apps")) {
                        const auto video=parse_video_request(request,cfg_snap.kws_keywords);
                        if (video && video.explicit_app()) {
                            name="play_video";
                            args=video_request_args(video);
                        }
                    }
                    // Text turns and late tool calls do not always pass the voice fast path.
                    // Use the user's exact absolute target once, regardless of provider units.
                    if (!compound && (name == "set_volume" || name == "set_native_alarm_volume") &&
                        args.is_obj() && !args.get("__over_budget") && !args.get("__invalid_args")) {
                        const auto alarm = parse_alarm_volume_command(request, cfg_snap.kws_keywords);
                        if (alarm.operation == VolumeOperation::Absolute) {
                            name = "set_native_alarm_volume";
                            args = volume_command_args(alarm);
                        } else if (name == "set_volume" && !mentions_alarm_volume(request)) {
                            const auto speaker = parse_volume_command(request, cfg_snap.kws_keywords);
                            if (speaker.operation == VolumeOperation::Absolute) args = volume_command_args(speaker);
                        }
                    }
                    if (name == "device_power" && args.is_obj()) {
                        const auto* dp_act = args.get("action");
                        if (dp_act && dp_act->is_str()) {
                            const std::string cec_act = reroute_tv_power_tool(request, dp_act->as_str(), wake_name);
                            if (!cec_act.empty()) {
                                LOGI("Assistant", "Rerouting device_power(%s) -> tv_hdmi_cec(%s) for TV request",
                                     dp_act->as_str().c_str(), cec_act.c_str());
                                name = "tv_hdmi_cec";
                                args = json::Value::make_obj();
                                args["action"] = json::Value::make_str(cec_act);
                            }
                        }
                    }
                    if (name == "web_search" && !search_question.empty())
                        args["original_question"] = json::Value::make_str(search_question);
                    const bool corrected_focus=only_focus && screen_focus::constrain(name,args);
                    if (corrected_focus) LOGI("Assistant","TV focus only: constrained activation");
                    // Tool arguments can contain dictated messages, URLs and access tokens.
                    LOGI("Assistant", "ToolCall: %s", name.c_str());
                    emit_event("tool_call", "tool", name);

                    json::Value res;
                    const auto* muted = args.get("muted");
                    const auto action = args.get("action") ? args.get("action")->as_str() : "";
                    bool invalid_alert = false;
                    if (name == "manage_timer" && (action == "cancel" || action == "stop")) {
                        const auto* target = args.get("target");
                        const size_t active_timers = cb_.active_timer_count ? cb_.active_timer_count() : 0;
                        const auto alert = alert_request(request, target ? target->as_str() : "", action == "stop", wake_name, active_timers);
                        invalid_alert = !alert.valid || (target && !target->is_str()) ||
                                        (action == "cancel" && request.empty());
                        // Always override provider-supplied private fields.
                        args["__alertKind"] = Value::make_str(alert.kind == AlarmTarget::Alarm ? "alarm" :
                                                             alert.kind == AlarmTarget::Timer ? "timer" : "any");
                        args["target"] = Value::make_str(alert.target);
                    }
                    const bool all_alarms = name == "manage_native_alarms" && args.get("all") && args.get("all")->as_bool();
                    if (all_alarms && !native_alarms::explicit_all(normalize_volume_phrase(request), action)) {
                        res = Value::make_obj();
                        res["ok"] = Value::make_bool(false);
                        res["error"] = Value::make_str("Уточни, нужно ли изменить все будильники.");
                    } else if (retry_prompt_active) {
                        // This response only asks for another input; it must not
                        // execute an invented or stale tool before that input.
                        res = json::Value::make_obj();
                        res["ok"] = json::Value::make_bool(false);
                        res["error"] = json::Value::make_str("Сейчас только произнеси просьбу повторить или уточнить. Дождись нового запроса.");
                    } else if (block_power_tool_for_stop(self_stop_requested, name)) {
                        res = json::Value::make_obj();
                        res["ok"] = json::Value::make_bool(false);
                        res["error"] = json::Value::make_str("Пользователь просит завершить диалог, а не выключать устройство.");
                        res["stopSession"] = json::Value::make_bool(true);
                    } else if (name == "set_volume" && mentions_alarm_volume(request)) {
                        res = Value::make_obj();
                        res["ok"] = Value::make_bool(false);
                        res["error"] = Value::make_str("Громкость будильника меняется только через set_native_alarm_volume.");
                    } else if (invalid_alert) {
                        res = Value::make_obj();
                        res["ok"] = Value::make_bool(false);
                        res["error"] = Value::make_str("Уточни, какой таймер или будильник надо отменить.");
                    } else if ((name == "bluetooth_control" &&
                                bluetooth_change_conflicts(request, action.empty() ? "discoverable" : action, wake_name)) ||
                               (name == "set_mic_mute" &&
                                (!muted || !muted->is_bool() || microphone_change_conflicts(request, muted->as_bool(), wake_name))) ||
                               (name == "set_assistant_voice" &&
                                voice_change_conflicts(request, wake_name)) ||
                               (name == "set_assistant_name" &&
                                assistant_name_change_conflicts(request, wake_name))) {
                        res = Value::make_obj();
                        res["ok"] = Value::make_bool(false);
                        res["error"] = Value::make_str(request.empty() ?
                            "Не удалось проверить команду. Предложи отправить её текстом или воспользоваться настройками." :
                            "Нет прямой просьбы о таком изменении. Ответь без переключения.");
                    } else {
                        // Never let malformed arguments execute a tool's default action.
                        const bool budgeted = openai && (args.get("__over_budget") != nullptr);
                        const bool bad_args = name.empty() || !call.args.is_obj() ||
                                              (openai && args.get("__invalid_args") != nullptr);
                        if (budgeted || bad_args) {
                            res = json::Value::make_obj();
                            res["ok"] = json::Value::make_bool(false);
                            res["error"] = json::Value::make_str(budgeted ? "лимит вызовов за сессию"
                                                                           : "invalid arguments JSON");
                        } else if (session_abort_.load() || name_interrupt_pending_.load() || !running_.load()) {
                            // The user stopped the session while an earlier tool of this
                            // batch was running: later tools must not start.
                            res = json::Value::make_obj();
                            res["ok"] = json::Value::make_bool(false);
                            res["error"] = json::Value::make_str("session aborted");
                        } else {
                            SessionToolCallScope tool_scope;
                            // Search services keepalives while waiting; other tools retain their existing budget.
                            const bool cancellable = openai || name == "web_search" || name == "manage_apps" || name == "play_video" || name == "music_control" || name == "run_agent";
                            if (cancellable) {
                                tool_abort_.store(false);
                                if (name_interrupt_pending_.load()) tool_abort_.store(true);
                                tool_deadline_ms_.store(steady_now_ms() + (name == "yandex_iot_control" ? 45000 : name == "yandex_iot_devices" ? 14000 : name == "run_agent" ? 45000 : name == "web_search" ? 25000 : (name == "manage_apps" || name == "play_video") ? 22000 : 10000));
                            }
                            res = (name == "web_search" || name == "music_control" || name == "play_video" || name == "manage_apps" || name == "run_agent") ? execute_search(name, args) :
                                (cb_.execute_tool ? cb_.execute_tool(name, args, cancellable ? &tool_abort_ : nullptr)
                                                  : json::Value::make_obj());
                            if (cancellable) tool_deadline_ms_.store(0);
                        }
                    }
                    if (profile_reload_requested_.exchange(false)) {
                        // A plugin switched the persona/profile from this tool call.
                        // Reconnect only after the tool response has been sent.
                        switch_persona_now = true;
                        profile_switch = true;
                    }
                    if (res.is_obj()) {
                        const auto* img_b64 = res.get("__liveImageB64");
                        const auto* img_mime = res.get("__liveImageMime");
                        if (img_b64 && img_b64->is_str() && !img_b64->as_str().empty()) {
                            if (!openai) {
                                pending_media_images.emplace_back(
                                    (img_mime && img_mime->is_str() && !img_mime->as_str().empty())
                                        ? img_mime->as_str()
                                        : std::string("image/jpeg"),
                                    img_b64->as_str());
                                res["imageAttached"] = json::Value::make_bool(true);
                                LOGI("Assistant", "Attached screen JPEG frame (%zu b64 chars) for %s",
                                     img_b64->as_str().size(), name.c_str());
                            } else if ((name == "look_at_screen" || name == "manage_apps") &&
                                       screenshot.empty() && img_b64->str_val.size() <= 1024 * 1024 &&
                                       img_mime && img_mime->as_str() == "image/jpeg") {
                                screenshot = img_b64->str_val;
                                res["imageAttached"] = json::Value::make_bool(true);
                                LOGI("Assistant", "Realtime TV image prepared (%zu base64 chars)", screenshot.size());
                            } else {
                                res["imageAttached"] = json::Value::make_bool(false);
                            }
                        }
                        res.obj_val.erase("__liveImageB64");
                        res.obj_val.erase("__liveImageMime");
                    }
                    if (only_focus && res.is_obj() && (name=="manage_apps" || name=="look_at_screen")) {
                        res["focusOnly"]=Value::make_bool(true);
                        if (corrected_focus || action=="inspect" || name=="look_at_screen")
                            res["focusHint"]=Value::make_str(
                                "Только выделение на этом экране. Не открывай ориентир. "
                                "Для соседней плитки сравни x в том же ряду. Передай ref нужной плитки в manage_apps(action=focus, element=ref) без app.");
                    }
                    res = ma_reply_policy(name, args, std::move(res));
                    // Only the final answer may close a compound turn. Keep emergency
                    // stop and microphone privacy controls immediate, even in a batch.
                    if (compound && name != "stop_assistant" && name != "set_mic_mute" &&
                        name != "device_power" && res.is_obj()) {
                        res.obj_val.erase("silent");
                        res.obj_val.erase("stopSession");
                        music_speech.allow_reply();
                    }
                    // Store the outcome before a silent action closes the connection.
                    // UI transcripts stay unchanged; replay receives inert receipts only.
                    if (!announcement) {
                        std::lock_guard<std::mutex> hlk(hist_mu_);
                        const std::string receipt = ConversationContext::tool_receipt(name, args, res);
                        if (active_context_turn) conversation_.record_tool_receipt(active_context_turn, id, receipt);
                        else if (pending_context_receipts.size() < 16) pending_context_receipts.emplace_back(id, receipt);
                    }
                    if (!compound && music_mutation_tool(name, args) &&
                        !(res.get("silent") && res.get("silent")->as_bool())) {
                        music_speech.allow_reply();
                        tool_error_seen = true; // includes unconfirmed/pending: another success cannot hide it
                    }
                    if (const auto* ss = res.get("stopSession"); ss && ss->as_bool(false)) {
                        // stopSession can also come from a rejected tool call.
                        // Only the device callback owns the actual microphone state.
                        stop_after_turn = true;
                    }
                    const auto* tool_ok = res.get("ok");
                    const auto* tool_error = res.get("error");
                    tool_error_seen |= (tool_ok && tool_ok->is_bool() && !tool_ok->as_bool()) ||
                                       (tool_error && !tool_error->as_str().empty());
                    if (const auto* sl = res.get("silent"); sl && sl->as_bool(false)) {
                        silent_turn = true;
                        stop_after_turn = true;
                        if (cb_.clear_playback) cb_.clear_playback();
                    }
                    if (const auto* rv = res.get("reloadVoice"); rv && rv->as_bool(false)) {
                        switch_voice_now = true;
                    }
                    if (const auto* rp = res.get("reloadPersona"); rp && rp->as_bool(false)) {
                        switch_persona_now = true;
                    }

                    json::Value fr = json::Value::make_obj();
                    if (!id.empty()) fr["id"] = json::Value::make_str(id);
                    fr["name"] = json::Value::make_str(name);
                    if (!openai && is_non_blocking_tool_name(name)) {
                        const bool use_silent = should_use_silent_scheduling(
                            name, res, model_spoke_this_turn, tool_error_seen);
                        fr["scheduling"] = json::Value::make_str(use_silent ? "SILENT" : "WHEN_IDLE");
                    }
                    json::Value resp_wrap = json::Value::make_obj();
                    resp_wrap["output"] = res;
                    fr["response"] = std::move(resp_wrap);
                    fresps.push(std::move(fr));
                    results.emplace_back(id, res);
                }

                // A successful silent action must not swallow another tool's failure.
                if (tool_error_seen) { silent_turn = false; music_speech.allow_reply(); }
                if (openai) {
                    if (proto) proto->mark_tools_running(false);
                    const bool continue_turn = !(silent_turn && stop_after_turn) &&
                                               !switch_voice_now && !switch_persona_now &&
                                               !session_abort_.load() && !name_interrupt_pending_.load() && running_.load();
                    std::vector<std::string> tx;
                    if (proto) proto->send_tool_results(results, continue_turn, tx, screenshot);
                    if (!send_frames(tx)) {
                        return false;
                    }
                } else {
                    if (!pending_media_images.empty()) {
                        for (const auto& img : pending_media_images) {
                            json::Value video = json::Value::make_obj();
                            video["mimeType"] = json::Value::make_str(img.first);
                            video["data"] = json::Value::make_str(img.second);
                            json::Value rt = json::Value::make_obj();
                            rt["video"] = std::move(video);
                            json::Value img_msg = json::Value::make_obj();
                            img_msg["realtimeInput"] = std::move(rt);
                            if (!ws.send_text(img_msg.dump(-1))) {
                                set_error("Соединение с Gemini разорвалось при отправке изображения экрана");
                                return false;
                            }
                        }
                    }

                    if (tool_error_seen) {
                        for (auto& fr : fresps.arr_val) {
                            if (fr.get("scheduling")) {
                                fr["scheduling"] = json::Value::make_str("WHEN_IDLE");
                            }
                        }
                    }
                    json::Value tr_body = json::Value::make_obj();
                    tr_body["functionResponses"] = std::move(fresps);
                    json::Value tr_msg = json::Value::make_obj();
                    tr_msg["toolResponse"] = std::move(tr_body);
                    if (!ws.send_text(tr_msg.dump(-1))) {
                        set_error("Соединение с Gemini разорвалось при отправке ответа инструмента");
                        return false;
                    }
                }
                if (switch_voice_now || switch_persona_now) {
                    if (cb_.clear_playback) cb_.clear_playback();
                    return false;
                }
                if (silent_turn && stop_after_turn) {
                    if (cb_.clear_playback) cb_.clear_playback();
                    session_done = true;
                    return false;
                }
                return true;
            }
            case live::LiveEvent::Kind::Interrupted: {
                LOGI("Assistant", "Server signaled interruption -> clearing playback");
                reset_after_interrupt();
                return true;
            }
            case live::LiveEvent::Kind::UserTextDelta: {
                const std::string& delta = ev.text;
                if (!delta.empty()) {
                    if (openai && src==TriggerSource::WakeWord && !had_interaction &&
                        ev.user_text_final && turn_closed_ms>0)
                        set_state(AssistantState::Thinking);
                    silent_turn = false;
                    model_spoke_this_turn = false;
                    had_interaction = true;
                    listen_idle_since = std::chrono::steady_clock::now();
                    listen_unconfirmed_since = listen_idle_since;
                    if (!ev.item_id.empty() && ev.item_id != live_user_item_id) {
                        flush_live_user();
                        live_user_item_id = ev.item_id;
                    }
                    {
                        std::string to_emit = delta;
                        {
                            std::lock_guard<std::mutex> lk(hist_mu_);
                            // OpenAI transcribes every item twice: streaming deltas and then the
                            // final transcript (.completed). The final text replaces what the deltas
                            // built up (equal, longer or re-punctuated), it never appends to it.
                            if (ev.user_text_final && live_user_text_.empty()) {
                                if ((!ev.item_id.empty() ? ev.item_id == last_user_item_id : same_words(delta, last_user_text_))) to_emit.clear(); // same item, not merely same words
                                else live_user_text_ = delta;
                            } else if (ev.user_text_final) {
                                if (delta.size() >= live_user_text_.size() &&
                                    delta.compare(0, live_user_text_.size(), live_user_text_) == 0) {
                                    to_emit = delta.substr(live_user_text_.size());
                                } else {
                                    to_emit.clear(); // differs from the stream: the history keeps the final text
                                }
                                live_user_text_ = delta;
                            } else {
                                live_user_text_ += delta;
                            }
                            if (!live_user_text_.empty()) {
                                last_user_text_ = trim_str(live_user_text_);
                                search_question = last_user_text_;
                            } else if (ev.user_text_final) search_question = delta;
                        }
                        if (!to_emit.empty()) emit_event("transcript_delta", "user", to_emit);
                    }
                }
                return true;
            }
            case live::LiveEvent::Kind::ModelTurnBegin: {
                initial_wake_command_.store(false);
                flush_live_user();
                had_interaction = true;
                model_turn_done = false;
                if (openai || !response_tag_open) {
                    std::lock_guard<std::mutex> lk(hist_mu_);
                    conversation_.refresh_played(cb_.played_hold_frames_48k);
                    // Tag every chunk of this response so the engine can tell how much of it was written.
                    prev_hold_start_48k = cur_hold_start_48k;
                    prev_hold_id = cur_hold_id_.load();
                    cur_hold_start_48k = cb_.total_hold_written_48k ? cb_.total_hold_written_48k() : 0;
                    cur_hold_id_.store(++hold_seq_);
                    conversation_.begin_reply(cur_hold_id_.load());
                    response_tag_open = true;
                }
                return true;
            }
            case live::LiveEvent::Kind::ModelAudio: {
                std::lock_guard<std::mutex> playback_lock(playback_mu_);
                if (name_interrupt_pending_.load() || session_abort_.load()) return true;
                { std::lock_guard<std::mutex> lk(tx_mu_); if (pending_full_.active) return true; }
                wake_input_phase_.store(false);
                std::vector<uint8_t> pcm_bytes = ev.audio;
                const int rate = ev.audio_rate;
                if (!silent_turn && rate > 0 && !pcm_bytes.empty() && cb_.play_pcm) {
                    model_spoke_this_turn = true;
                    size_t frames = pcm_bytes.size() / 2;
                    if (frames > 0 && !session_abort_.load()) {
                        if (!reply_started) {
                            if (cfg_snap.echo_guard) {
                                std::lock_guard<std::mutex> input_lock(tx_mu_);
                                if (!name_interrupt_pending_.load() && full_protected_epoch_.load() == 0) tx_pcm_.clear();
                            }
                            quiet_reply_active_.store(cfg_snap.quiet_whisper_reply && quiet_speech.detected());
                            LOGI("Assistant","Reply audio: quiet=%d gain=%.2f active=%d voiced=%d unvoiced=%d",
                                 quiet_reply_active_.load() ? 1 : 0, quiet_reply_active_.load() ? 0.35 : 1.0,
                                 quiet_speech.active_frames(), quiet_speech.voiced_frames(), quiet_speech.unvoiced_frames());
                            reply_started = true;
                            {
                                // A new response is about to play: re-arm the barge-in gate (the
                                // latch from the previous reply must not survive the tail).
                                std::lock_guard<std::mutex> blk(barge_mu_);
                                barge_in_.reset();
                            }
                        }
                        model_audio_ms = steady_now_ms();
                        if (!reported_first_audio && openai) {
                            reported_first_audio = true;
                            LOGI("Assistant","Realtime first audio: session_ms=%lld after_input_ms=%lld",
                                 static_cast<long long>(model_audio_ms - realtime_start_ms),
                                 turn_closed_ms>0 ? static_cast<long long>(model_audio_ms-turn_closed_ms) : -1LL);
                        }
                        turn_closed_ms = 0;
                        set_state(AssistantState::Speaking);
                        if (quiet_reply_active_) {
                            // Change only this response, before it reaches the speaker and echo reference.
                            for (size_t i = 0; i < frames; ++i) {
                                int16_t sample = 0;
                                std::memcpy(&sample, pcm_bytes.data() + i * 2, 2);
                                sample = static_cast<int16_t>(std::clamp<long>(
                                    std::lround(static_cast<double>(sample) * 0.35), -32768L, 32767L));
                                std::memcpy(pcm_bytes.data() + i * 2, &sample, 2);
                            }
                        }
                        cb_.play_pcm(reinterpret_cast<const int16_t*>(pcm_bytes.data()), frames, rate, 1,
                                     cur_hold_id_.load());
                        std::lock_guard<std::mutex> lk(hist_mu_);
                        conversation_.audio(cur_hold_id_.load(), uint64_t(frames) * 48000 / rate);
                    }
                }
                return true;
            }
            case live::LiveEvent::Kind::ModelTextDelta: {
                const std::string& delta = ev.text;
                if (!delta.empty()) {
                    model_spoke_this_turn = true;
                    flush_live_user();
                    had_interaction = true;
                    {
                        std::lock_guard<std::mutex> lk(hist_mu_);
                        // The first delta of a new Realtime response often
                        // arrives without a space after the spoken preamble.
                        if (resume_after_tool && !live_model_text_.empty() &&
                            live_model_text_.back()!=' ' && live_model_text_.back()!='\n' &&
                            delta.front()!=' ' && delta.front()!='\n') live_model_text_ += ' ';
                        resume_after_tool = false;
                        live_model_text_ += delta;
                        last_model_text_ = trim_str(live_model_text_);
                    }
                    emit_event("transcript_delta", "model", delta);
                }
                return true;
            }
            case live::LiveEvent::Kind::TurnDropped: {
                // The adapter refused to answer the committed turn (an echo of the station's
                // own reply or silence): nothing was created, the microphone stays open.
                flush_live_user();
                flush_live_model();
                const bool wake_wait=src==TriggerSource::WakeWord && !had_interaction;
                model_turn_done = !wake_wait;
                turn_closed_ms = 0;
                if (wake_wait) {
                    // Preserve audio which began during the transcription
                    // round-trip. Start the five-second wait after the name.
                    audio_sent_since_end = proto && proto->appended();
                    if (ev.text=="wake only") {
                        listen_idle_since = listen_unconfirmed_since = std::chrono::steady_clock::now();
                    }
                } else {
                    audio_sent_since_end = false;
                    last_audio_end_ms = steady_now_ms();
                }
                // Empty/echo input is not a new conversation turn. Preserve the
                // deadline anchored to playback end instead of granting another window.
                set_state(AssistantState::Listening);
                if (!ev.text.empty()) LOGI("Assistant", "OpenAI turn dropped: %s", ev.text.c_str());
                return true;
            }
            case live::LiveEvent::Kind::TurnDone: {
                // Gemini can report generationComplete and turnComplete in
                // separate frames. Don't revoke an invitation on the second one.
                if (!openai && model_turn_done && !model_spoke_this_turn) return true;
                {
                    std::lock_guard<std::mutex> lk(hist_mu_);
                    conversation_.complete(cur_hold_id_.load());
                }
                response_tag_open = false;
                flush_live_user();
                const auto reply = flush_live_model();
                // Only the final response can invite the next voice turn. The
                // output queue must still drain, even when the answer is final.
                follow_up = dialogue::FollowUp::End;
                if (ev.text.empty()) {
                    if (retry_prompt_active) follow_up = dialogue::FollowUp::Retry;
                    else if (greeting) follow_up = dialogue::FollowUp::Greeting;
                    else follow_up = dialogue::decide(search_question, reply,
                            recovery_wake_prefix(search_question, cfg_snap.kws_keywords));
                }
                greeting = false;
                model_turn_done = true;
                turn_closed_ms = 0;
                awaiting_playback_drain = !silent_turn;
                silent_turn = false;
                model_spoke_this_turn = false;
                audio_sent_since_end = false;
                last_audio_end_ms = steady_now_ms();
                listen_idle_since = std::chrono::steady_clock::now();
                // OpenAI only: an empty reply must not keep the microphone held; the turn end
                // is also the activity confirmation (transcripts only arrive after a commit).
                if (openai) {
                    // The common completion path already reopened the mic.
                    listen_unconfirmed_since = listen_idle_since;
                    if (!ev.text.empty()) {
                        LOGW("Assistant", "OpenAI response ended: %s", ev.text.c_str());
                        std::lock_guard<std::mutex> lk(hist_mu_);
                        last_error_ = "OpenAI: ответ не получен (" + ev.text + ")";
                    }
                }
                return true;
            }
            case live::LiveEvent::Kind::Ready:
            case live::LiveEvent::Kind::Closed:
                break;
            }
            return true;
        };

        auto flush_music_speech = [&]() -> bool {
            for (const auto& ev : music_speech.release()) if (!dispatch_event_raw(ev)) return false;
            return true;
        };
        auto dispatch_music_event = [&](const live::LiveEvent& ev) -> bool {
            using Kind = live::LiveEvent::Kind;
            if (ev.kind == Kind::UserTextDelta) {
                // Gemini has no final flag; use the accumulated transcript at reply start.
                if (ev.user_text_final) music_speech.transcript(ev.text);
                if (!dispatch_event_raw(ev)) return false;
                return music_speech.holding() || flush_music_speech();
            }
            if (ev.kind == Kind::ModelTurnBegin && !openai) {
                std::lock_guard<std::mutex> lock(hist_mu_);
                if (!live_user_text_.empty()) { music_speech.reset(); music_speech.transcript(live_user_text_); }
            }
            if (ev.kind == Kind::ToolCalls) {
                music_speech.tools(ev.calls);
                if (!music_speech.holding() && !flush_music_speech()) return false;
            }
            if (ev.kind == Kind::ModelAudio || ev.kind == Kind::ModelTextDelta) {
                if (music_speech.holding()) {
                    if (music_speech.stash(ev)) return true;
                    set_error("Слишком длинный ответ перед выполнением команды", false);
                    session_done = true;
                    return false;
                }
                if (!flush_music_speech()) return false;
            }
            // A response without a tool is a question/clarification or an ordinary answer.
            if (ev.kind == Kind::TurnDone && !flush_music_speech()) return false;
            if (ev.kind == Kind::Interrupted || ev.kind == Kind::TurnDropped || ev.kind == Kind::Error)
                music_speech.discard();
            return dispatch_event_raw(ev);
        };

        auto route_short_command = [&](const std::string& text, bool typed = false) -> bool {
            if (announcement || command_error_mode || (!cb_.short_music_command && !cb_.execute_tool)) return false;
            if (compound_command(text)) {
                initial_wake_command_.store(false);
                input_interrupted_reply = false;
                artist_context.clear();
                return false;
            }
            const bool ringing = cb_.is_alarm_ringing && cb_.is_alarm_ringing();
            if (ringing && short_alarm_stop(text, cfg_snap.kws_keywords)) {
                flush_live_user();
                music_speech.discard();
                dispatch_ringing_stop(true, cb_.quick_command, [&] { stop_session("transcript_stop_alarm"); });
                silent_turn = true;
                session_done = true;
                return true;
            }
            if (!ringing && short_voice_stop(text, cfg_snap.kws_keywords)) {
                const bool stop_reply = input_interrupted_reply ||
                    (!initial_wake_command_.load() && cb_.is_playback_or_tail_active && cb_.is_playback_or_tail_active());
                flush_live_user();
                music_speech.discard();
                if (!stop_reply) {
                    json::Value args = json::Value::make_obj();
                    args["action"] = json::Value::make_str("stop");
                    tool_abort_.store(session_abort_.load() || name_interrupt_pending_.load());
                    tool_deadline_ms_.store(steady_now_ms() + 10000);
                    const auto result = execute_search("music_control", args);
                    tool_deadline_ms_.store(0);
                    LOGI("Assistant", "Transcript stop music: ok=%d", result.get("ok") && result.get("ok")->as_bool());
                }
                LOGI("Assistant", "Transcript stop target: %s", stop_reply ? "assistant (music unchanged)" : "music");
                stop_session(stop_reply ? "transcript_stop_reply" : "transcript_stop_music");
                silent_turn = true;
                session_done = true;
                return true;
            }
            input_interrupted_reply = false;
            initial_wake_command_.store(false);
            // The final transcript owns the action. Drop held speculative
            // model tools on a match, even if a state confirmation times out.
            if (!ringing && cb_.request_room_light && (typed || command_gate.final)) {
                if (auto light = native_home::room_light_intent(text, wake_addresses)) {
                    const auto valid = [this, sid, interruption=barge_in_seq_.load(), generation=quick_epoch_.load()] {
                        return running_.load() && !session_abort_.load() && !name_interrupt_pending_.load() &&
                               sid == session_seq_.load() && interruption == barge_in_seq_.load() &&
                               generation == quick_epoch_.load();
                    };
                    if (!valid()) return true;
                    auto done = [this, on=*light](bool ok) {
                        append_history("model", ok ? (on ? "Свет включён." : "Свет выключен.") :
                            "Не удалось подтвердить состояние света в этой комнате.", false);
                    };
                    if (cb_.request_room_light({*light, valid, done})) {
                        flush_live_user();
                        music_speech.discard();
                        silent_turn = true;
                        session_done = true;
                        return true;
                    }
                }
            }
            const auto alarm_cmd = parse_alarm_volume_command(text, cfg_snap.kws_keywords);
            const bool alarm_volume = alarm_cmd.operation == VolumeOperation::Absolute;
            const auto volume = alarm_volume ? alarm_cmd :
                parse_volume_command(text, cfg_snap.kws_keywords, cfg_snap.voice_volume_step);
            if (volume.operation != VolumeOperation::None && cb_.execute_tool) {
                flush_live_user();
                music_speech.discard();
                if (cb_.clear_playback) cb_.clear_playback();
                json::Value result = json::Value::make_obj();
                const auto args = volume_command_args(volume);
                std::string volume_history_note;
                if (volume.operation == VolumeOperation::Clarify) {
                    command_error_reply = "Уточни громкость: до какого процента или на сколько изменить?";
                    command_retry_requested = true;
                    volume_history_note = command_error_reply;
                } else {
                    tool_abort_.store(session_abort_.load() || name_interrupt_pending_.load());
                    tool_deadline_ms_.store(steady_now_ms() + 10000);
                    result = execute_search(alarm_volume ? "set_native_alarm_volume" : "__voice_volume", args);
                    tool_deadline_ms_.store(0);
                    if (session_abort_.load() || name_interrupt_pending_.load()) return true;
                    const bool ok = result.get("ok") && result.get("ok")->as_bool();
                    const long long applied = static_cast<long long>(
                        result.get("volumePercent") ? result.get("volumePercent")->as_int(-1) : -1);
                    LOGI("Assistant", "Transcript volume: args=%s ok=%d applied=%lld", args.dump(-1).c_str(), ok, applied);
                    if (ok) {
                        volume_history_note = applied >= 0
                            ? ((alarm_volume ? "Громкость будильника " : "Громкость ") + std::to_string(applied) + "%")
                            : "Громкость изменена.";
                    } else {
                        command_error_reply = alarm_volume ? "Не удалось подтвердить громкость будильника." :
                                                           "Не удалось изменить громкость.";
                        volume_history_note = command_error_reply;
                    }
                }
                if (!volume_history_note.empty()) {
                    append_history("model", volume_history_note, volume.operation != VolumeOperation::Clarify &&
                                   result.get("ok") && result.get("ok")->as_bool());
                }
                {
                    std::lock_guard<std::mutex> lock(hist_mu_);
                    live_model_text_.clear();
                    if (!volume_history_note.empty()) last_model_text_ = volume_history_note;
                    if (active_context_turn && result.get("ok"))
                        conversation_.record_tool_receipt(active_context_turn, "local-volume",
                            ConversationContext::tool_receipt(alarm_volume ? "set_native_alarm_volume" : "set_volume", args, result));
                }
                if (!volume_history_note.empty()) emit_event("reply", "model", volume_history_note);
                // Discard the model's speculative number, audio and tool calls.
                // Success is visible on the volume OSD; only errors need speech.
                silent_turn = true;
                session_done = true;
                return true;
            }
            // Parse the unmodified final transcript before the music artist
            // resolver. A consumed video request must not execute a second
            // speculative provider call or start another music service.
            if (cb_.execute_tool) {
                const auto video=parse_video_request(text,cfg_snap.kws_keywords);
                if (video) {
                    artist_context.clear();
                    flush_live_user();
                    music_speech.discard();
                    if (cb_.clear_playback) cb_.clear_playback();
                    set_state(AssistantState::Thinking);
                    const auto args=video_request_args(video);
                    tool_abort_.store(session_abort_.load() || name_interrupt_pending_.load());
                    tool_deadline_ms_.store(steady_now_ms()+22000);
                    const auto result=execute_search("play_video",args);
                    tool_deadline_ms_.store(0);
                    if (session_abort_.load() || name_interrupt_pending_.load()) return true;
                    const bool verified=result.get("playbackVerified") && result.get("playbackVerified")->as_bool();
                    const bool opened=result.get("opened") && result.get("opened")->as_bool();
                    const auto label=result.get("appLabel") ? result.get("appLabel")->as_str() : "Плеер";
                    std::string note;
                    if (verified) note=label+" воспроизводит выбранное видео.";
                    else if (opened && !video.play()) note="Поиск открыт в "+label+".";
                    else if (result.get("message")) note=result.get("message")->as_str();
                    else note=result.get("error") ? result.get("error")->as_str() : "Не удалось открыть плеер.";
                    if (!opened || (video.play() && result.get("stage") &&
                                    result.get("stage")->as_str()=="search_opened"))
                        command_error_reply=note;
                    append_history("model",note,true);
                    {
                        std::lock_guard<std::mutex> lock(hist_mu_);
                        live_model_text_.clear();
                        last_model_text_=note;
                        if (active_context_turn)
                            conversation_.record_tool_receipt(active_context_turn,"video-request",
                                ConversationContext::tool_receipt("play_video",args,result));
                    }
                    emit_event("reply","model",note);
                    LOGI("Assistant","Video request: opened=%d verified=%d",int(opened),int(verified));
                    silent_turn=true;
                    session_done=true;
                    return true;
                }
            }
            // Only a settled, current transcript enters this path. Discard the
            // provider's speculative play_my_wave tool just like a short command.
            if (cb_.execute_tool) {
                const auto artist = artist_context.resolve(text, cfg_snap.kws_keywords,
                    cb_.is_music_playing && cb_.is_music_playing(), steady_now_ms());
                if (!artist.empty()) {
                    flush_live_user();
                    music_speech.discard();
                    if (cb_.clear_playback) cb_.clear_playback();
                    set_state(AssistantState::Thinking);
                    const auto args = artist_play_args(artist);
                    tool_abort_.store(session_abort_.load() || name_interrupt_pending_.load());
                    tool_deadline_ms_.store(steady_now_ms() + 10000);
                    auto result = execute_search("music_control", args);
                    tool_deadline_ms_.store(0);
                    if (session_abort_.load() || name_interrupt_pending_.load()) return true;
                    {
                        std::lock_guard<std::mutex> lock(hist_mu_);
                        live_model_text_.clear();
                        if (active_context_turn)
                            conversation_.record_tool_receipt(active_context_turn, "artist-play",
                                ConversationContext::tool_receipt("music_control", args, result));
                    }
                    command_error_reply = artist_play_error(result);
                    silent_turn = true;
                    session_done = true;
                    return true;
                }
            }
            if (!cb_.short_music_command) return false;
            const auto command = short_music_command(text, cfg_snap.kws_keywords);
            if (command == ShortMusicCommand::None) return false;
            json::Value args = json::Value::make_obj();
            args["action"] = json::Value::make_str(short_music_action(command));
            args["dialogueContext"] = json::Value::make_bool(command_has_context);
            tool_abort_.store(session_abort_.load() || name_interrupt_pending_.load());
            tool_deadline_ms_.store(steady_now_ms() + 10000);
            auto result = execute_search("__short_music", args);
            tool_deadline_ms_.store(0);
            if (session_abort_.load() || name_interrupt_pending_.load()) return true;
            if (result.get("handled") && !result.get("handled")->as_bool()) return false;
            flush_live_user();
            music_speech.discard();
            if (cb_.clear_playback) cb_.clear_playback();
            {
                std::lock_guard<std::mutex> lock(hist_mu_);
                live_model_text_.clear();
                if (active_context_turn)
                    conversation_.record_tool_receipt(active_context_turn, "local-short",
                        ConversationContext::tool_receipt("music_control", args, result));
            }
            const bool ok = result.get("ok") && result.get("ok")->as_bool();
            LOGI("Assistant", "State-aware command: action=%s ok=%d context=%d", short_music_action(command), ok, command_has_context);
            if (!ok) command_error_reply = result.get("shortReply") ? result.get("shortReply")->as_str() : "Не удалось выполнить команду.";
            silent_turn = true;
            session_done = true;
            return true;
        };
        auto flush_command_gate = [&]() -> bool {
            command_gate.resolved = true;
            if (command_gate.text.empty() || !command_gate.ready(openai, steady_now_ms()))
                artist_context.clear();
            if (!command_gate.text.empty() && command_gate.ready(openai, steady_now_ms()) &&
                route_short_command(command_gate.text)) {
                command_gate.held.clear();
                command_gate.bytes = 0;
                return !session_done && !session_abort_.load();
            }
            auto pending = std::move(command_gate.held);
            command_gate.bytes = 0;
            for (const auto& event : pending) {
                if (!dispatch_music_event(event)) return false;
                if (event.kind == live::LiveEvent::Kind::TurnDone && !openai) {
                    command_gate.reset();
                    search_question.clear();
                    command_has_context = true;
                }
            }
            return true;
        };
        auto resolve_command_gate = [&]() -> bool {
            if (command_gate.resolved) return true;
            const int64_t now_ms = steady_now_ms();
            const bool playback_active = cb_.is_playback_or_tail_active && cb_.is_playback_or_tail_active();
            if (!command_gate.release_due(openai, playback_active, now_ms)) return true;
            return flush_command_gate();
        };
        auto dispatch_event = [&](const live::LiveEvent& ev) -> bool {
            using K = live::LiveEvent::Kind;
            if (barge_suppress_old_turn && steady_now_ms() >= barge_suppress_deadline_ms) {
                barge_suppress_old_turn = false;
                barge_suppress_deadline_ms = 0;
            }
            if (!openai && barge_suppress_old_turn) {
                if (ev.kind == K::ModelAudio || ev.kind == K::ModelTextDelta || ev.kind == K::ModelTurnBegin) {
                    return true;
                }
                if (ev.kind == K::TurnDone) {
                    LOGI("Assistant", "Consumed stale TurnDone after local Gemini barge-in");
                    barge_suppress_old_turn = false;
                    barge_suppress_deadline_ms = 0;
                    response_tag_open = false;
                    awaiting_playback_drain = false;
                    silent_turn = false;
                    model_turn_done = true;
                    turn_closed_ms = 0;
                    command_gate.reset();
                    search_question.clear();
                    music_speech.discard();
                    set_state(AssistantState::Listening);
                    return true;
                }
                if (ev.kind == K::Interrupted || ev.kind == K::ToolCalls) {
                    barge_suppress_old_turn = false;
                    barge_suppress_deadline_ms = 0;
                }
            }
            const bool gate_enabled = !announcement && !command_error_mode && (cb_.short_music_command || cb_.execute_tool) && (!openai || cfg_snap.openai_transcription);
            if (ev.kind == K::Interrupted || ev.kind == K::TurnDropped) {
                artist_context.clear();
                command_gate.reset();
                search_question.clear();
            }
            if (gate_enabled && ev.kind == K::UserTextDelta) {
                command_gate.input(ev, steady_now_ms());
                if (!dispatch_music_event(ev)) return false;
                return resolve_command_gate();
            }
            if (gate_enabled && !command_gate.resolved && CommandTranscriptGate::output(ev.kind)) {
                if (!command_gate.stash(ev, steady_now_ms())) {
                    if (!flush_command_gate()) return false;
                    return dispatch_music_event(ev);
                }
                return resolve_command_gate();
            }
            const bool ok = dispatch_music_event(ev);
            if (ev.kind == K::TurnDone && !openai) {
                command_gate.reset();
                search_question.clear();
                command_has_context = true;
            }
            return ok;
        };

        // A final transcript can arrive between audio batches. Never release
        // the first answer on a prefix while the mic already has a second part.
        auto update_wake_continuation = [&](int64_t now) {
            if (!proto || !proto->transcript_gate_pending() || src != TriggerSource::WakeWord ||
                had_interaction || turn_closed_ms <= 0 || cfg_snap.openai_turn_mode == "server_vad" ||
                !use_factory_speech(cfg_snap) || state_.load() != AssistantState::Listening) return;
            const auto voice = last_voice_ms_.load();
            const bool resumed = voice > turn_closed_ms && uncommitted_speech_.load();
            const bool possible = WakeInputBoundary::possible(now, wake_energy_ms_.load(), turn_closed_ms,
                                                              factory_speech_.speech_or_onset());
            proto->set_wake_continuation(resumed, possible);
        };

        // The gated final and response.create normally arrive together.
        // Consume a local command before paying for the model response.
        // Authentication, item deletion and all other frames keep their order.
        auto send_after_gate = [&](std::vector<live::LiveEvent>& events, const std::vector<std::string>& tx) {
            if (CommandTranscriptGate::before_create(events, tx)) {
                if (!dispatch_event(events.front())) return false;
                events.clear();
                if (session_done || session_abort_.load()) return false;
            }
            return send_frames(tx);
        };
        auto handle_server_json = [&](const std::string& raw) -> bool {
            std::vector<live::LiveEvent> events;
            if (openai) {
                if (!proto) return false;
                std::vector<std::string> tx;
                const auto received_ms = steady_now_ms();
                update_wake_continuation(received_ms);
                events = proto->on_server_frame(raw, received_ms, tx);
                if (!send_after_gate(events, tx)) return false;
            } else {
                events = gemini_events.parse(raw, command_gate.held);
                if (events.empty()) {
                    // Legacy behaviour: only a non-JSON frame is worth a warning; valid
                    // frames without recognised fields are ignored silently.
                    json::Value probe;
                    if (!json::Parser::parse(raw, probe) || !probe.is_obj()) {
                        LOGW("Assistant", "Non-JSON server frame (%zu bytes)", raw.size());
                    }
                    return true;
                }
            }
            for (const auto& ev : events) {
                if (ev.kind == live::LiveEvent::Kind::Ready) {
                    if (setup_complete) continue; // duplicate Ready must not replay history
                    setup_complete = true;
                    if (from_standby) {
                        std::lock_guard<std::mutex> lock(warm_mu_);
                        ++warm_hits_;
                        rt_backoff_ = {};
                    }
                    if (!openai && session_key_pool && gemini_pick.index >= 0) {
                        session_key_pool->report_success(gemini_pick.index);
                    }
                    if (!announcement && !command_error_mode && !replay_context.empty()) {
                        if (openai) {
                            std::vector<std::string> tx;
                            proto->restore_context(replay_context, tx);
                            if (!send_frames(tx)) return false;
                        } else {
                            const std::string seed = gemini_context_frame(replay_context);
                            if (!seed.empty() && !ws.send_text(seed)) {
                                set_error("Соединение с Gemini разорвалось при восстановлении контекста", src != TriggerSource::Text);
                                return false;
                            }
                        }
                        LOGI("Assistant", "Conversation context restored: %zu turns", replay_context.size());
                    }
                    {
                        std::lock_guard<std::mutex> handoff(native_interrupt_mu_);
                        native_session_open_ = openai && !announcement && !command_error_mode;
                    }
                    if (src == TriggerSource::Remote && !openai) {
                        using json::Value;
                        Value ri = Value::make_obj();
                        ri["activityStart"] = Value::make_obj();
                        Value start = Value::make_obj();
                        start["realtimeInput"] = std::move(ri);
                        if (!ws.send_text(start.dump(-1))) {
                            set_error("Ошибка начала записи с пульта", false);
                            return false;
                        }
                    }
                    use_proxy_host_.store(cur_use_proxy);
                    had_interaction = (src == TriggerSource::Text) || !pending_voice_greeting.empty();
                    listen_idle_since = std::chrono::steady_clock::now();
                    listen_unconfirmed_since = listen_idle_since;
                    last_pcm_flush_tp = listen_idle_since;
                    LOGI("Assistant", "%s session ready (warm=%d, via=%s, voice=%s, ready_ms=%lld)", prov,
                         int(from_standby),
                         cur_use_proxy ? cfg_snap.gemini_proxy_host.c_str() : "direct",
                         active_voice(cfg_snap).c_str(),
                         static_cast<long long>(steady_now_ms() - session_t0_ms));
                    if (!pending_voice_greeting.empty()) {
                        set_state(AssistantState::Thinking);
                        send_client_text(pending_voice_greeting);
                        pending_voice_greeting.clear();
                        if (command_error_mode || retry_prompt_active) {
                            stop_after_turn = command_error_mode;
                            music_speech.allow_reply();
                            command_gate.resolved = true;
                        }
                    } else if (src == TriggerSource::Text) {
                        set_state(AssistantState::Thinking);
                    } else {
                        set_state(AssistantState::Listening);
                    }
                    return true;
                }
                if (!dispatch_event(ev)) return false;
            }
            return true;
        };

        // A handler asked to stop: only a real protocol/send failure is fatal (an
        // aborted session or a pending reconnect is not).
        auto fail_frame = [&]() {
            if (from_standby && !setup_complete && !ws.is_connected() && !session_abort_) {
                retry_warm_cold = true;
                return;
            }
            if (!retry_warm_cold && !retry_alternate && !retry_without_search && !retry_without_affective &&
                !retry_fallback_model &&
                !switch_voice_now && !switch_persona_now && !session_done && !silent_turn &&
                !session_abort_.load()) {
                if (openai && running_.load() && state_.load() != AssistantState::Idle) {
                    set_error(std::string("Соединение с ") + prov + " потеряно", src != TriggerSource::Text);
                }
                fatal_error = true;
            }
        };

        // Protocol side of a local interruption. Gemini is interrupted by its server;
        // OpenAI manual turn mode needs an explicit response.cancel plus audio truncation.
        auto run_barge_in_handler = [&]() -> bool {
            reset_after_interrupt();
            if (cb_.clear_playback) cb_.clear_playback();
            if (!openai || !proto) return true;
            if (!proto->cancel_pending()) {
                const uint32_t cur_id = cur_hold_id_.load();
                const uint64_t played_cur = (cb_.played_hold_frames_48k && cur_id != 0)
                    ? cb_.played_hold_frames_48k(cur_id) : 0;
                const uint64_t played_prev = (cb_.played_hold_frames_48k && prev_hold_id != 0)
                    ? cb_.played_hold_frames_48k(prev_hold_id) : 0;
                std::vector<std::string> tx;
                proto->on_local_barge_in_played(played_cur, played_prev, prev_hold_id != 0, tx);
                if (!send_frames(tx)) return false;
            }
            return true;
        };

        auto poll_barge_in = [&]() -> bool {
            uint32_t full_sequence = 0;
            uint64_t full_epoch = 0;
            int64_t full_trigger_ms = 0;
            {
                std::lock_guard<std::mutex> lk(tx_mu_);
                if (setup_complete && pending_full_.active && pending_full_.published &&
                    pending_full_.sid == sid && pending_full_.epoch == full_capture_epoch_.load()) {
                    full_sequence = pending_full_.sequence;
                    full_epoch = pending_full_.epoch;
                    full_trigger_ms = pending_full_.trigger_ms;
                    pending_full_.published = false; // this worker owns the handoff
                }
            }
            if (full_sequence) {
                if (full_epoch != full_capture_epoch_.load() || session_abort_.load()) return true;
                auto advance_activity = [full_trigger_ms](std::atomic<int64_t>& stamp) {
                    auto previous = stamp.load();
                    while (previous < full_trigger_ms && !stamp.compare_exchange_weak(previous, full_trigger_ms)) {}
                };
                advance_activity(last_voice_ms_);
                advance_activity(last_speech_ms_);
                if (openai) uncommitted_speech_.store(true);
                if (openai && proto) {
                    std::vector<std::string> tx;
                    proto->clear_input_buffer(tx);
                    if (!send_frames(tx)) { invalidate_full_barge(); return false; }
                }
                if (!run_barge_in_handler()) { invalidate_full_barge(); return false; }
                if (!openai) {
                    // Suppress in-flight audio/text/turnComplete chunks from the interrupted
                    // Gemini turn until TurnDone/Interrupted arrives or the grace window elapses.
                    barge_suppress_old_turn = true;
                    barge_suppress_deadline_ms = steady_now_ms() + 1400;
                }
                {
                    std::lock_guard<std::mutex> lk(tx_mu_);
                    if (pending_full_.active && pending_full_.sid == sid &&
                        pending_full_.epoch == full_epoch && full_epoch == full_capture_epoch_.load() &&
                        !session_abort_.load() && !mic_muted_.load() && !remote_turn_.load()) {
                        tx_pcm_ = std::move(pending_full_.pcm);
                        pending_full_ = {};
                        full_protected_epoch_.store(tx_pcm_epoch_.load());
                        seen_barge_seq = full_sequence;
                    }
                }
            }
            if (!openai) return true;
            const uint32_t seq = barge_in_seq_.load();
            if (seq == seen_barge_seq) return true;
            seen_barge_seq = seq;
            // Drop old input before sending the preserved name + continuation.
            const bool named = name_interrupt_pending_.exchange(false);
            if (!named) return true;
            if (proto) {
                std::vector<std::string> tx;
                proto->clear_input_buffer(tx);
                if (!send_frames(tx)) return false;
            }
            return run_barge_in_handler();
        };

        // OpenAI adapter timers: ToolCalls after the transcript wait, cancel and response watchdogs.
        auto process_due = [&]() -> bool {
            if (!resolve_command_gate()) return false;
            if (!openai || !proto) return true;
            std::vector<std::string> tx;
            const auto due_ms = steady_now_ms();
            update_wake_continuation(due_ms);
            auto due = proto->take_due(due_ms, tx);
            if (!send_after_gate(due, tx)) return false;
            for (const auto& ev : due) {
                if (!dispatch_event(ev)) return false;
            }
            return true;
        };

        if (warm_active) {
            bool warm_ok = true;
            if (!replay_context.empty()) {
                const std::string seed = gemini_context_frame(replay_context);
                if (!seed.empty() && !ws.send_text(seed)) warm_ok = false;
                if (warm_ok) LOGI("Assistant", "Conversation context restored: %zu turns", replay_context.size());
            }
            const std::string cur_dt = now_dt_minute();
            const std::string cur_ctx = cb_.get_runtime_context ? cb_.get_runtime_context() : std::string();
            if (warm_ok && (cur_dt != warm_baked_dt || cur_ctx != warm_baked_ctx)) {
                const std::string upd = gemini_runtime_update_frame(cur_dt, cur_ctx);
                if (!upd.empty() && !ws.send_text(upd)) warm_ok = false;
            }
            if (!warm_ok) {
                LOGW("Assistant", "Warm Gemini socket failed on seed frame; retrying cold connect");
                ws.close();
                retried_warm = true;
                used_warm = false;
                continue;
            }
            use_proxy_host_.store(cur_use_proxy);
            had_interaction = (src == TriggerSource::Text) || !pending_voice_greeting.empty();
            listen_idle_since = std::chrono::steady_clock::now();
            listen_unconfirmed_since = listen_idle_since;
            last_pcm_flush_tp = listen_idle_since;
            LOGI("Assistant", "%s session ready (warm=1, via=%s, voice=%s, ready_ms=%lld)", prov,
                 cur_use_proxy ? cfg_snap.gemini_proxy_host.c_str() : "direct",
                 active_voice(cfg_snap).c_str(),
                 static_cast<long long>(steady_now_ms() - session_t0_ms));
            if (!pending_voice_greeting.empty()) {
                set_state(AssistantState::Thinking);
                send_client_text(pending_voice_greeting);
                pending_voice_greeting.clear();
                if (command_error_mode || retry_prompt_active) {
                    stop_after_turn = command_error_mode;
                    music_speech.allow_reply();
                    command_gate.resolved = true;
                }
            } else if (src == TriggerSource::Text) {
                set_state(AssistantState::Thinking);
            } else {
                set_state(AssistantState::Listening);
            }
        }

        while (running_.load() && !session_abort_.load() && ws.is_connected()) {
            // 1. Poll / read incoming frames cleanly without stalling outgoing TX
            if (!poll_barge_in()) {
                fail_frame();
                break;
            }
            WsFrame frame;
            std::string rerr;
            WsRecvStatus rst = receive_frame(frame, 20, rerr);
            while (true) {
                if (rst == WsRecvStatus::Frame) {
                    if (frame.opcode == 0x01 || frame.opcode == 0x02) {
                        // Handle a queued barge-in before dispatching a stale reply delta.
                        if (!poll_barge_in()) {
                            fail_frame();
                            break;
                        }
                        if (!handle_server_json(frame.payload)) {
                            fail_frame();
                            break;
                        }
                    }
                    // Drain any buffered decrypted frames immediately with 0ms timeout
                    rst = receive_frame(frame, 0, rerr);
                    continue;
                }
                if (rst == WsRecvStatus::Closed) {
                    if (from_standby && !setup_complete &&
                        realtime_standby::retry_close(frame.close_code,frame.close_reason)) {
                        retry_warm_cold = true;
                        break;
                    }
                    std::string close_reason = (frame.payload.size() > 2) ? frame.payload.substr(2) : "";
                    if (!frame.close_reason.empty()) close_reason = frame.close_reason;
                    if (openai) {
                        const auto ei = openai_rt::classify_close(frame.close_code, close_reason, !setup_complete);
                        LOGI("Assistant", "OpenAI WebSocket closed (code=%u, reason=%s, kind=%d, fatal=%d)",
                             frame.close_code, close_reason.c_str(), static_cast<int>(ei.kind), ei.fatal ? 1 : 0);
                        if ((ei.fatal || !setup_complete) && !session_abort_.load() && running_.load()) {
                            set_error(ei.text, src != TriggerSource::Text);
                            fatal_error = true;
                        } else if (ei.kind != live::ErrorKind::None && !session_abort_.load()) {
                            LOGW("Assistant", "OpenAI close: %s", ei.detail.c_str());
                            {
                                std::lock_guard<std::mutex> lk(hist_mu_);
                                last_error_ = ei.text;
                            }
                            emit_event("error", "", ei.text);
                        }
                        session_done = true;
                        break;
                    }
                    LOGI("Assistant", "Gemini WebSocket closed cleanly (code=%u, reason=%s)",
                         frame.close_code, close_reason.c_str());
                    if (warm_active && !had_interaction && !model_spoke_this_turn &&
                        !retried_warm && !session_abort_.load() && running_.load()) {
                        LOGW("Assistant", "Warm Gemini socket closed (code=%u) before first reply; retrying cold connect",
                             frame.close_code);
                        retry_warm_cold = true;
                        break;
                    }
                    // Pre-setup rejection of gemini-4-live (1008/1007/not found): transparently
                    // fall back to gemini-3.8-live so keys without 4-live access keep working.
                    const std::string req_gmodel = eff_cfg.gemini_model.empty() ? "gemini-4-live" : eff_cfg.gemini_model;
                    const bool is_live4_req = (req_gmodel == "gemini-4-live" || req_gmodel == "models/gemini-4-live") &&
                                              !gemini_live4_fallback_.load();
                    const bool can_fallback_model =
                        !setup_complete && !retried_live_model && is_live4_req &&
                        !session_abort_.load() && running_.load() &&
                        (frame.close_code == 1008 ||
                         contains_ci(close_reason, "not found") ||
                         contains_ci(close_reason, "not supported") ||
                         contains_ci(close_reason, "not available") ||
                         contains_ci(close_reason, "permission") ||
                         contains_ci(close_reason, "model"));
                    if (can_fallback_model) {
                        LOGW("Assistant", "Gemini model '%s' rejected pre-setup (code=%u, reason=%s); falling back to gemini-3.8-live",
                             req_gmodel.c_str(), frame.close_code, close_reason.c_str());
                        gemini_live4_fallback_.store(true);
                        retried_live_model = true;
                        retry_fallback_model = true;
                        break;
                    }
                    bool can_fallback =
                        !setup_complete && !retried_route && has_proxy_cfg &&
                        !session_abort_.load() && running_.load() &&
                        (frame.close_code == 1007 || frame.close_code == 1006 || frame.close_code == 0 ||
                         contains_ci(close_reason, "location") || contains_ci(close_reason, "region") ||
                         contains_ci(close_reason, "country"));
                    // 1007 right after a setup that carried enableAffectiveDialog: retry once
                    // without the field instead of failing the live session.
                    if (!setup_complete && affective_in_setup && !retried_affective &&
                        frame.close_code == 1007 && !session_abort_.load() && running_.load()) {
                        retried_affective = true;
                        affective_dialog_disabled_.store(true);
                        LOGW("Assistant", "Gemini 1007 with enableAffectiveDialog; retrying without it");
                        // Same route, setup without the field (works without a proxy too).
                        retry_without_affective = true;
                        break;
                    }
                    if (can_fallback) {
                        if (cur_use_proxy) invalidate_proxy_selection(cfg_snap.gemini_proxy_host);
                        if (cb_.on_geo_blocked) cb_.on_geo_blocked();
                        LOGW("Assistant", "Pre-setup close (code=%u) via '%s'; retrying via '%s'",
                             frame.close_code,
                             cur_use_proxy ? cfg_snap.gemini_proxy_host.c_str() : kGeminiHost,
                             !cur_use_proxy ? cfg_snap.gemini_proxy_host.c_str() : kGeminiHost);
                        retry_alternate = true;
                        break;
                    }
                    if (!openai && session_key_pool && gemini_pick.index >= 0 &&
                        gemini_key_rotations < std::max(0, gemini_pick.total_keys - 1) &&
                        !model_spoke_this_turn && !session_abort_.load() && running_.load() &&
                        (frame.close_code == 1011 || frame.close_code == 1013 ||
                         GeminiKeyPool::is_quota_error(0, close_reason))) {
                        const int failed_idx = gemini_pick.index;
                        if (session_key_pool->report_quota_error(failed_idx, GeminiKeyPool::is_daily_quota_error(close_reason))) {
                            const auto next_pick = session_key_pool->pick_key(GeminiKeyPool::wall_now_sec(), failed_idx);
                            if (!next_pick.key.empty() && next_pick.index != failed_idx) {
                                LOGW("Assistant", "Gemini Live quota close (code=%u, reason=%s) on key #%d; rotating to key #%d",
                                     frame.close_code, close_reason.c_str(), failed_idx, next_pick.index);
                                gemini_pick = next_pick;
                                ++gemini_key_rotations;
                                cfg_snap.gemini_api_key = gemini_pick.key;
                                ws_path = std::string(kGeminiWsPathPrefix) + url_encode_query(cfg_snap.gemini_api_key);
                                retry_rotate_key = true;
                                break;
                            }
                        }
                    }
                    bool can_disable_search =
                        !setup_complete && !retried_search && cur_google_search &&
                        !session_abort_.load() && running_.load() &&
                        (frame.close_code == 1011 ||
                         contains_ci(close_reason, "quota") || contains_ci(close_reason, "billing") ||
                         contains_ci(close_reason, "plan"));
                    if (can_disable_search) {
                        LOGW("Assistant", "Pre-setup close (code=%u, reason=%s); retrying without googleSearch",
                             frame.close_code, close_reason.c_str());
                        retry_without_search = true;
                        break;
                    }
                    if (!setup_complete || (frame.close_code != 1000 && frame.close_code != 0)) {
                        set_error("Gemini close " + std::to_string(frame.close_code) +
                                      (close_reason.empty() ? "" : (": " + close_reason)),
                                  src != TriggerSource::Text);
                        fatal_error = true;
                    }
                    session_done = true;
                    break;
                }
                if (rst == WsRecvStatus::Error) {
                    if (from_standby && !setup_complete) {
                        retry_warm_cold = true;
                        break;
                    }
                    if (warm_active && !had_interaction && !model_spoke_this_turn &&
                        !retried_warm && !session_abort_.load() && running_.load()) {
                        LOGW("Assistant", "Warm Gemini socket read error (%s) before first reply; retrying cold connect",
                             rerr.c_str());
                        retry_warm_cold = true;
                        break;
                    }
                    if (!setup_complete && !retried_route && has_proxy_cfg && !session_abort_.load() && running_.load()) {
                        LOGW("Assistant", "Pre-setup WebSocket read error (%s); retrying via '%s'",
                             rerr.c_str(), !cur_use_proxy ? cfg_snap.gemini_proxy_host.c_str() : kGeminiHost);
                        retry_alternate = true;
                        break;
                    }
                    if (!session_abort_.load() && running_.load()) {
                        set_error("WebSocket чтение: " + (openai ? openai_rt::scrub_secrets(rerr) : rerr),
                                  src != TriggerSource::Text);
                        fatal_error = true;
                    }
                    break;
                }
                break; // Timeout
            }
            if (!fatal_error && !retry_warm_cold && !retry_alternate && !retry_without_search && !retry_without_affective &&
                !retry_fallback_model && !retry_rotate_key &&
                !switch_voice_now && !switch_persona_now && !session_done &&
                (!poll_barge_in() || !process_due())) {
                fail_frame();
            }
            if (fatal_error || retry_warm_cold || retry_alternate || retry_without_search || retry_without_affective ||
                retry_fallback_model || retry_rotate_key ||
                switch_voice_now || switch_persona_now || session_done || session_abort_.load() ||
                !ws.is_connected()) break;

            auto now = std::chrono::steady_clock::now();

            if (!setup_complete) {
                if (now >= setup_deadline_tp) {
                    if (from_standby) {
                        retry_warm_cold = true;
                        break;
                    }
                    if (!retried_route && has_proxy_cfg && running_.load() && !session_abort_.load()) {
                        LOGW("Assistant", "setupComplete timeout via '%s'; retrying via '%s'",
                             cur_use_proxy ? cfg_snap.gemini_proxy_host.c_str() : kGeminiHost,
                             !cur_use_proxy ? cfg_snap.gemini_proxy_host.c_str() : kGeminiHost);
                        retry_alternate = true;
                    } else {
                        set_error(openai ? "Таймаут готовности сессии OpenAI (session.updated)"
                                         : "Таймаут setupComplete от Gemini Live",
                                  src != TriggerSource::Text);
                        fatal_error = true;
                    }
                    break;
                }
                continue;
            }

            // 2. Send pending text turns (initial UI text prompt or mid-session text turn)
            while (true) {
                std::string t;
                {
                    std::lock_guard<std::mutex> lk(tx_mu_);
                    if (tx_texts_.empty()) break;
                    t = std::move(tx_texts_.front());
                    tx_texts_.pop_front();
                }
                const bool service_text = initial_service_text_pending;
                initial_service_text_pending = false;
                model_turn_done = false;
                awaiting_playback_drain = false;
                if (openai) {
                    // Cancel active OpenAI response/input buffer before submitting text.
                    if (proto && (proto->response_active() || proto->cancel_pending() ||
                                  proto->tools_pending() || proto->transcript_gate_pending())) {
                        if (!run_barge_in_handler()) {
                            fail_frame();
                            break;
                        }
                    }
                    if (proto && proto->appended()) {
                        std::vector<std::string> tx;
                        proto->clear_input_buffer(tx);
                        if (!send_frames(tx)) {
                            fail_frame();
                            break;
                        }
                    }
                    audio_sent_since_end = false;
                }
                { std::lock_guard<std::mutex> lock(hist_mu_); command_has_context = !conversation_.snapshot().empty(); }
                // Barge-in clears the previous turn's flags. Set the new
                // request only after that reset has completed.
                voice_input = false;
                greeting = service_text && style == SessionStyle::Greet;
                const auto t_wake = recovery_wake_prefix(t, cfg_snap.kws_keywords);
                self_stop_requested = !service_text &&
                    is_assistant_stop_request(t, t_wake);
                if (self_stop_requested || (!service_text && is_goodnight_or_farewell_sleep_phrase(t, t_wake))) {
                    stop_after_turn = true;
                }
                if (!service_text && !announcement && cb_.match_manual_scene) {
                    const std::string cand = local_voice::scene_candidate_phrase(utf8_to_lower_ru(t), t_wake);
                    if (!cand.empty() && !cb_.match_manual_scene(cand).empty()) {
                        stop_after_turn = true;
                    }
                }
                command_gate.reset();
                command_gate.resolved = true;
                if (!announcement && !service_text) {
                    std::lock_guard<std::mutex> hlk(hist_mu_);
                    pending_context_receipts.clear();
                    active_context_turn = conversation_.append("user", t);
                }
                set_state(AssistantState::Thinking);
                artist_context.clear();
                search_question = service_text ? std::string() : t;
                if (!service_text && route_short_command(t, true)) break;
                if (!send_client_text(t)) {
                    set_error(std::string("Ошибка отправки текста в ") + prov + " Live", src != TriggerSource::Text);
                    fatal_error = true;
                    break;
                }
            }
            if (fatal_error || session_done) break;

            // 3. Send buffered 16 kHz PCM audio (chunked in ~100 ms frames)
            bool speaking_now = (cb_.is_playback_or_tail_active && cb_.is_playback_or_tail_active());
            const bool waiting_reply = turn_closed_ms > 0 && model_audio_ms < turn_closed_ms &&
                                      last_voice_ms_.load() <= turn_closed_ms;
            if (waiting_reply) {
                std::lock_guard<std::mutex> lk(tx_mu_);
                if (!pending_full_.active && !name_interrupt_pending_.load() && full_protected_epoch_.load() == 0) {
                    // A soft consonant can precede the activity decision when
                    // the user continues after a pause. Never send this buffer
                    // unless the user actually resumes before the reply.
                    const bool wake_gate=openai && proto && proto->transcript_gate_pending() &&
                        src==TriggerSource::WakeWord && !had_interaction;
                    keep_continuation_prefix(tx_pcm_, (!openai || wake_gate) &&
                                             state_.load() == AssistantState::Listening, wake_gate);
                }
            }
            // Typed requests and the playback tail are local-only. A real
            // interruption goes through reset_after_interrupt before this gate.
            if (!routed_text && !announcement && !command_error_mode && voice_input &&
                !awaiting_playback_drain && !waiting_reply) {
                std::vector<int16_t> pcm_batch;
                uint64_t batch_epoch = 0;
                {
                    std::lock_guard<std::mutex> lk(tx_mu_);
                    bool time_due = !tx_pcm_.empty() &&
                                    (now - last_pcm_flush_tp >= std::chrono::milliseconds(110));
                    if (!pending_full_.active && !name_interrupt_pending_.load() && (tx_pcm_.size() >= kTxChunkSamples || time_due)) {
                        batch_epoch = tx_pcm_epoch_.load();
                        pcm_batch.swap(tx_pcm_);
                        last_pcm_flush_tp = now;
                    }
                }
                if (!pcm_batch.empty()) {
                    if (cfg_snap.quiet_whisper_reply && !reply_started && !speaking_now &&
                        !remote_turn_ && src != TriggerSource::Text) {
                        quiet_speech.observe(pcm_batch.data(), pcm_batch.size(),
                                             last_noise_rms_.load(std::memory_order_relaxed));
                    }
                    size_t off = 0;
                    while (off < pcm_batch.size()) {
                        if (batch_epoch != tx_pcm_epoch_.load() || name_interrupt_pending_.load() ||
                            session_abort_.load() || mic_muted_.load()) break;
                        size_t n = std::min(kTxChunkSamples, pcm_batch.size() - off);
                        if (!send_audio_pcm(pcm_batch.data() + off, n)) {
                            if (cur_use_proxy && !session_abort_.load()) invalidate_proxy_selection(cfg_snap.gemini_proxy_host);
                            set_error(std::string("Ошибка отправки аудио в ") + prov + " Live", src != TriggerSource::Text);
                            fatal_error = true;
                            break;
                        }
                        off += n;
                    }
                    if (fatal_error) break;
                    if (off > 0) {
                        audio_sent_since_end = true;
                        if (off == pcm_batch.size() && batch_epoch != 0) {
                            uint64_t expected = batch_epoch;
                            full_protected_epoch_.compare_exchange_strong(expected, 0);
                        }
                    }
                }
                if (src != TriggerSource::Remote && !remote_turn_.load() &&
                    !(proto && proto->transcript_gate_pending())) {
                    const int64_t now_ms = steady_now_ms();
                    const int64_t activity_ms = last_voice_ms_.load();
                    const bool local_vad = openai && use_factory_speech(cfg_snap) &&
                        cfg_snap.openai_turn_mode != "server_vad";
                    const bool first_wake = src == TriggerSource::WakeWord && !had_interaction;
                    const auto phase = factory_speech_.phase();
                    const bool finish_locally = local_vad && audio_sent_since_end &&
                        state_.load() == AssistantState::Listening && !speaking_now &&
                        phase != FactoryVad::Phase::Talking && activity_ms > last_audio_end_ms &&
                        activity_ms > model_audio_ms && now_ms - activity_ms >= 80 &&
                        (!proto || proto->appended_ms() >= 200) &&
                        !(first_wake && wake_boundary.hold(now_ms, activity_ms, wake_energy_ms_.load(),
                                                           phase == FactoryVad::Phase::Starting));
                    if (finish_locally || (!local_vad && should_send_audio_stream_end(audio_sent_since_end,
                                                     state_.load() == AssistantState::Listening,
                                                     speaking_now,
                                                     activity_ms,
                                                     last_audio_end_ms,
                                                     model_audio_ms,
                                                     now_ms,
                                                     cfg_snap.vad_silence_ms, !openai))) {
                        const bool speech_evidence = !openai || uncommitted_speech_.load();
                        bool end_committed = false;
                        if (!speech_evidence) {
                            if (proto && proto->appended_ms() > 2000) {
                                std::vector<std::string> tx;
                                proto->clear_input_buffer(tx);
                                if (!send_frames(tx)) {
                                    set_error(std::string("Ошибка очистки буфера ") + prov, src != TriggerSource::Text);
                                    fatal_error = true;
                                    break;
                                }
                                audio_sent_since_end = false;
                            }
                            last_audio_end_ms = now_ms; // re-arm: no new end until fresh activity
                        } else if (send_audio_stream_end(&end_committed)) {
                            full_protected_epoch_.store(0);
                            if (openai && (!end_committed || (proto && proto->appended()))) {
                                if (proto && proto->appended()) {
                                    std::vector<std::string> tx;
                                    proto->clear_input_buffer(tx);
                                    if (!send_frames(tx)) {
                                        set_error(std::string("Ошибка очистки буфера ") + prov, src != TriggerSource::Text);
                                        fatal_error = true;
                                        break;
                                    }
                                }
                                last_audio_end_ms = now_ms;
                                audio_sent_since_end = false;
                                uncommitted_speech_.store(false);
                            } else {
                                last_audio_end_ms = now_ms;
                                turn_closed_ms = now_ms;
                                audio_sent_since_end = false;
                                uncommitted_speech_.store(false);
                                // The mic worker can observe the next syllable while
                                // the socket thread is still writing the commit.
                                if (local_vad && first_wake && last_voice_ms_.load() > now_ms)
                                    uncommitted_speech_.store(true);
                                if (openai && end_committed) {
                                    listen_unconfirmed_since = std::chrono::steady_clock::now();
                                    if (!(src==TriggerSource::WakeWord && !had_interaction &&
                                          proto && proto->transcript_gate_pending()))
                                        set_state(AssistantState::Thinking);
                                }
                            }
                        } else {
                            set_error(std::string("Ошибка закрытия аудиопотока ") + prov + " Live", src != TriggerSource::Text);
                            fatal_error = true;
                            break;
                        }
                    }
                }
                bool send_remote_end = false;
                {
                    std::lock_guard<std::mutex> lk(tx_mu_);
                    if (tx_pcm_.empty() && remote_end_pending_.exchange(false)) send_remote_end = true;
                }
                if (send_remote_end) {
                    bool sent = false;
                    if (openai) {
                        std::vector<std::string> tx;
                        music_speech.reset();
                        if (proto) proto->end_turn(tx);
                        if (!tx.empty()) begin_context_input();
                        if (tx.empty()) {
                            LOGI("Assistant", "Remote turn too short to commit, closing session");
                            if (proto) proto->clear_input_buffer(tx);
                            if (!send_frames(tx)) {
                                set_error("Ошибка завершения записи с пульта", false);
                                fatal_error = true;
                            } else {
                                session_done = true;
                            }
                            break;
                        }
                        sent = proto && send_frames(tx);
                    } else {
                        using json::Value;
                        Value ri = Value::make_obj();
                        ri["activityEnd"] = Value::make_obj();
                        Value msg = Value::make_obj();
                        msg["realtimeInput"] = std::move(ri);
                        sent = ws.send_text(msg.dump(-1));
                    }
                    if (!sent) {
                        set_error("Ошибка завершения записи с пульта", false);
                        fatal_error = true;
                        break;
                    }
                    uncommitted_speech_.store(false);
                    stop_after_turn = true;
                    set_state(AssistantState::Thinking);
                }
            }

            // 4. Transition Speaking -> Listening / End once speaker finishes playing
            if (!poll_barge_in()) {
                fail_frame();
                break;
            }
            if (awaiting_playback_drain) {
                if (!speaking_now) {
                    awaiting_playback_drain = false;
                    quiet_reply_active_.store(false);
                    quiet_speech = {};
                    reply_started = false;
                    retry_prompt_active = false;
                    const bool must_close = routed_text || stop_after_turn || go_away_received ||
                                            mic_muted_.load() || src == TriggerSource::Remote;
                    if (!dialogue::listen(follow_up, cfg_snap.follow_up_sec, must_close, voice_input)) {
                        LOGI("Assistant", "Session complete after playback (forced=%d voice=%d)",
                             int(must_close), int(voice_input));
                        session_done = true;
                        break;
                    }
                    LOGI("Assistant", "Awaiting a reply (%ds)", cfg_snap.follow_up_sec);
                    voice_input = true;
                    follow_up = dialogue::FollowUp::End;
                    if (openai && proto) {
                        turn_closed_ms = 0; // previous input has already been answered
                        if (uncommitted_speech_.load() && proto->appended_ms() >= 200) {
                            const int64_t since_speech_ms = steady_now_ms() - last_speech_ms_.load();
                            if (since_speech_ms >= 600) {
                                std::vector<std::string> tx;
                                music_speech.reset();
                                proto->end_turn(tx, cfg_snap.openai_transcription);
                                if (!tx.empty()) begin_context_input();
                                if (!send_frames(tx)) {
                                    fail_frame();
                                    break;
                                }
                                uncommitted_speech_.store(false);
                                turn_closed_ms = steady_now_ms();
                                audio_sent_since_end = false;
                            }
                        } else {
                            uncommitted_speech_.store(false);
                            if (proto->appended()) {
                                std::vector<std::string> tx;
                                proto->clear_input_buffer(tx);
                                if (!send_frames(tx)) {
                                    fail_frame();
                                    break;
                                }
                            }
                        }
                    }
                    if (openai) {
                        std::lock_guard<std::mutex> elk(echo_mu_);
                        if (echo_tracker_.gain > 0.0f) {
                            LOGI("Assistant", "Echo tracker after reply: gain=%.4f ref_peak=%.0f "
                                              "(near-end needs raw >= %.0f, learned=%d)",
                                 echo_tracker_.gain, echo_tracker_.reference_peak(),
                                 EchoTracker::kExcess * echo_tracker_.gain * echo_tracker_.reference_peak(),
                                 echo_tracker_.learned);
                        }
                    }
                    listen_idle_since = now;
                    listen_unconfirmed_since = now;
                    {
                        std::lock_guard<std::mutex> blk(barge_mu_);
                        barge_in_.reset();
                    }
                    {
                        std::lock_guard<std::mutex> plk(pre_mu_);
                        pre_head_ = 0;
                        pre_count_ = 0;
                    }
                    {
                        std::lock_guard<std::mutex> tlk(tx_mu_);
                        if (!pending_full_.active && !name_interrupt_pending_.load() && full_protected_epoch_.load() == 0) {
                            tx_pcm_.clear();
                            const auto at = steady_now_ms();
                            if ((!openai || turn_closed_ms == 0) && !cfg_snap.full_voice_barge_in() &&
                                cfg_snap.follow_up_sec > 0 && !mic_muted_ && !session_abort_ &&
                                !remote_turn_ && session_seq_.load() == sid &&
                                followup_onset_.take(tx_pcm_, at, openai ? 160 : 60)) {
                                if (openai) uncommitted_speech_.store(true);
                                last_speech_ms_.store(at);
                                last_voice_ms_.store(at);
                                ++preserved_followups_;
                                last_followup_prefix_ms_.store(static_cast<int>(tx_pcm_.size() / 16));
                                LOGI("Assistant", "Follow-up speech preserved: %zu ms", tx_pcm_.size() / 16);
                            }
                        }
                        followup_onset_.clear();
                    }
                    initial_speech_ms = last_speech_ms_.load();
                    initial_voice_ms = last_voice_ms_.load();
                    set_state(openai && turn_closed_ms > 0 ? AssistantState::Thinking : AssistantState::Listening);
                } else {
                    listen_idle_since = now;
                }
            } else if (state_.load() == AssistantState::Listening) {
                const int64_t cur_speech_ms = last_speech_ms_.load();
                const int64_t cur_voice_ms = last_voice_ms_.load();
                const int64_t now_ms = steady_now_ms();
                if (!speaking_now && (cur_speech_ms > initial_speech_ms || (!openai && cur_voice_ms > initial_voice_ms))) {
                    initial_speech_ms = std::max(initial_speech_ms, cur_speech_ms);
                    initial_voice_ms = std::max(initial_voice_ms, cur_voice_ms);
                    listen_idle_since = now;
                }
                const bool recent_speech = (cur_speech_ms > 0 && (now_ms - cur_speech_ms) <= 4500) ||
                                           (cur_voice_ms > 0 && (now_ms - cur_voice_ms) <= 4500);
                const int64_t recent_activity_ms = std::max(cur_speech_ms, cur_voice_ms);
                const int64_t since_recent_voice_ms =
                    (!speaking_now && recent_activity_ms > 0 && now_ms >= recent_activity_ms)
                        ? (now_ms - recent_activity_ms)
                        : -1;
                const bool awaiting_model = awaiting_live_answer(turn_closed_ms, model_audio_ms, now_ms);
                const bool pending = uncommitted_speech_.load();
                const auto elapsed = now - listen_unconfirmed_since;
                const bool initial_wake = openai && src == TriggerSource::WakeWord && !had_interaction;
                const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
                const int wait_sec = openai_listening_wait_sec(cfg_snap.follow_up_sec, had_interaction, initial_wake);
                const bool starting = initial_wake && !speaking_now && !pending &&
                    cfg_snap.openai_turn_mode != "server_vad" && use_factory_speech(cfg_snap) &&
                    WakeInputBoundary::finish_onset(now_ms, elapsed_ms, wait_sec, wake_energy_ms_.load(),
                                                    factory_speech_.speech_or_onset());
                const bool finishing = starting || finishing_live_input(
                    openai, speaking_now, pending, speech_run_frames_.load(), cur_voice_ms,
                    last_audio_end_ms, model_audio_ms, now_ms, cfg_snap.vad_silence_ms, elapsed_ms, wait_sec);
                const bool listen_expired = openai
                    ? openai_listening_deadline_expired(now - listen_idle_since, now - listen_unconfirmed_since,
                                                       cfg_snap.follow_up_sec, had_interaction,
                                                       pending, finishing, initial_wake)
                    : listening_deadline_expired_with_speech_grace(
                          now - listen_idle_since, now - listen_unconfirmed_since,
                          cfg_snap.follow_up_sec, had_interaction,
                          !speaking_now && (recent_speech || awaiting_model),
                          since_recent_voice_ms, 1500, finishing);
                // An already submitted turn has a bounded response window
                // independent of the shorter follow-up input deadline.
                const bool wait_for_answer = (!openai && waiting_reply && awaiting_model) ||
                    (initial_wake && proto && proto->transcript_gate_pending());
                if (!remote_recording_.load() && listen_expired && !wait_for_answer) {
                    LOGI("Assistant", "Listening timeout (idle=%llds, unconfirmed=%llds), closing session",
                         static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(now - listen_idle_since).count()),
                         static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(now - listen_unconfirmed_since).count()));
                    session_done = true;
                    break;
                }
            }

            if (now - session_start_tp >= std::chrono::seconds(std::max(15, cfg_snap.max_session_sec))) {
                LOGI("Assistant", "Reached maxSessionSec (%ds), closing session", cfg_snap.max_session_sec);
                session_done = true;
                break;
            }
            // OpenAI sessions expire server-side after 60 min: leave before the server drops the socket.
            if (openai && proto && proto->expires_at() != 0 && std::time(nullptr) >= proto->expires_at() - 5) {
                LOGI("Assistant", "OpenAI session expires_at reached, closing session");
                session_done = true;
                break;
            }
        }

        bool name_at_close = false;
        {
            std::lock_guard<std::mutex> handoff(native_interrupt_mu_);
            native_session_open_ = false;
            name_at_close = name_interrupt_pending_.exchange(false);
        }
        auto remint_oauth_realtime = [&]() -> bool {
            if (!openai_oauth_realtime) return true;
            cfg_snap.openai_voice = cfg_snap.openai_oauth_voice;
            if (!cb_.mint_chatgpt_realtime_key) return false;
            std::string new_ek, new_model, rt_err;
            std::vector<std::string> new_hosts;
            if (!cb_.mint_chatgpt_realtime_key(cfg_snap, new_ek, new_model, new_hosts, rt_err, &session_abort_) ||
                new_ek.empty()) {
                LOGW("Assistant", "ChatGPT OAuth Realtime reconnect key mint failed: %s", rt_err.c_str());
                return false;
            }
            oauth_rt_key = std::move(new_ek);
            cfg_snap.openai_model = new_model.empty() ? cfg_snap.openai_oauth_realtime_model : new_model;
            ws_path = openai_rt::ws_path(cfg_snap);
            extra_headers = {{"Authorization", "Bearer " + oauth_rt_key}};
            if (!new_hosts.empty()) oauth_rt_hosts = std::move(new_hosts);
            return true;
        };
        if (name_at_close && running_.load() && !session_abort_.load()) {
            // A wake hit racing the end of a typed request starts a voice turn.
            voice_input = true;
            greeting = false;
            src = TriggerSource::WakeWord;
            flush_live_user();
            flush_live_model();
            interrupt_context();
            replay_context = snapshot_context();
            seen_barge_seq = barge_in_seq_.load();
            ws.close();
            if (!remint_oauth_realtime()) break;
            fatal_error = false;
            continue;
        }
        if (!command_error_reply.empty() && running_.load() && !session_abort_.load()) {
            pending_voice_greeting = "Произнеси дословно: «" + command_error_reply + "»";
            command_error_reply.clear();
            retry_prompt_active = command_retry_requested;
            command_error_mode = !command_retry_requested;
            command_retry_requested = false;
            replay_context.clear();
            search_frames.clear();
            search_frame_bytes = 0;
            music_speech.reset();
            command_gate.reset();
            search_question.clear();
            { std::lock_guard<std::mutex> lock(tx_mu_); tx_pcm_.clear(); }
            ws.close();
            if (!remint_oauth_realtime()) break;
            fatal_error = false;
            continue;
        }
        if ((switch_voice_now || switch_persona_now) && running_.load() && !session_abort_.load()) {
            flush_live_user();
            flush_live_model();
            interrupt_context();
            replay_context = snapshot_context();
            LOGI("Assistant", "Reconnecting WebSocket cleanly for live voice/persona change...");
            if (ws.is_connected()) ws.send_close(1000);
            ws.close();
            {
                std::lock_guard<std::mutex> lk(cfg_mu_);
                if (!cfg_.enabled || cfg_.mode != cfg_snap.mode ||
                    (!openai_oauth_realtime && active_api_key(cfg_).empty()) ||
                    ((!openai || openai_oauth_realtime) && (cfg_.routing != cfg_snap.routing || cfg_.listener != cfg_snap.listener))) break;
                cfg_snap = cfg_;
            }
            cfg_snap = apply_session_profile(cfg_snap, announcement, style);
            if (!remint_oauth_realtime()) break;
            AssistantProfile prof;
            bool prof_active = false;
            std::string prof_greeting;
            if (profile_switch) {
                std::lock_guard<std::mutex> lk(profile_mu_);
                prof_active = profile_override_active_;
                if (prof_active) prof = profile_override_;
                prof_greeting.swap(pending_persona_greeting_);
            }
            if (profile_switch && prof_active) {
                pending_voice_greeting =
                    "[Системное событие] Персонаж сменён: теперь ты — «" + prof.name + "». " +
                    (prof_greeting.empty()
                         ? std::string("Коротко поприветствуй пользователя одной фразой в новом образе.")
                         : "Поприветствуй пользователя в новом образе одной фразой, близко к этой: " + prof_greeting);
            } else if (profile_switch) {
                pending_voice_greeting =
                    "[Системное событие] Персонаж выключен, ты снова «" + cfg_snap.name +
                    "». Коротко подтверди это пользователю 1 фразой.";
            } else if (switch_voice_now && switch_persona_now) {
                pending_voice_greeting =
                    "[Системное событие] Имя ассистента изменено на «" + cfg_snap.name +
                    "», а голос переключён на " + active_voice(cfg_snap) +
                    ". Подтверди это пользователю 1–2 короткими фразами.";
            } else if (switch_persona_now) {
                pending_voice_greeting =
                    "[Системное событие] Имя ассистента изменено на «" + cfg_snap.name +
                    "» (ключевое слово отклика: «" + cfg_snap.kws_keywords +
                    "»). Коротко подтверди смену имени пользователю 1 фразой.";
            } else {
                pending_voice_greeting =
                    "[Системное событие] Голос ассистента только что переключён на " + active_voice(cfg_snap) +
                    ". Подтверди смену голоса пользователю 1–2 короткими фразами этим новым голосом.";
            }
            fatal_error = false;
            retried_route = false;
            continue;
        }
        if (retry_warm_cold && running_.load() && !session_abort_.load()) {
            ws.close();
            if (from_standby) {
                // Before session.updated no user data or tools have run.
                // Use a fresh credential once. Never replay a live turn.
                {
                    std::lock_guard<std::mutex> lock(warm_mu_);
                    rt_backoff_.failed(steady_now_ms(),true);
                }
                if (!remint_oauth_realtime()) {
                    fallback_to_codex = true;
                    codex_fallback_reason = "Realtime reconnect unavailable";
                    break;
                }
            }
            fatal_error = false;
            retried_warm = true;
            used_warm = false;
            continue;
        }
        if (retry_without_affective && running_.load() && !session_abort_.load()) {
            ws.close();
            continue;
        }
        if (retry_fallback_model && running_.load() && !session_abort_.load()) {
            ws.close();
            fatal_error = false;
            continue;
        }
        if (retry_rotate_key && running_.load() && !session_abort_.load()) {
            ws.close();
            fatal_error = false;
            used_warm = false;
            continue;
        }
        if (retry_alternate && !retried_route && has_proxy_cfg && running_.load() && !session_abort_.load()) {
            ws.close();
            retried_route = true;
            cur_use_proxy = !cur_use_proxy;
            continue;
        }
        if (retry_without_search && !retried_search && cur_google_search && running_.load() && !session_abort_.load()) {
            ws.close();
            if (cur_use_proxy) use_proxy_host_.store(true);
            search_quota_unsupported_.store(true);
            retried_search = true;
            cur_google_search = false;
            continue;
        }
        break;
    }

    flush_live_user();
    flush_live_model();

    if (ws.is_connected()) {
        ws.send_close(1000);
    }
    if (openai && proto) {
        std::lock_guard<std::mutex> dlk(diag_mu_);
        const auto& d = proto->diag();
        last_openai_diag_.responses = d.responses;
        last_openai_diag_.tool_calls = d.tool_calls;
        last_openai_diag_.barges = d.barges;
        last_openai_diag_.truncates = d.truncates;
        last_openai_diag_.gated_turns = d.gated_turns;
        last_openai_diag_.dropped_echo = d.dropped_echo;
        last_openai_diag_.dropped_empty = d.dropped_empty;
        last_openai_diag_.last_usage_total = d.last_usage_total;
        last_openai_diag_.last_usage_cached = d.last_usage_cached;
        last_openai_diag_.last_truncate_played_ms = d.last_truncate_played_ms;
        last_openai_diag_.last_truncate_received_ms = d.last_truncate_received_ms;
        last_openai_diag_.last_truncate_end_ms = d.last_truncate_end_ms;
        last_openai_diag_.last_rate_limits = d.last_rate_limits;
        last_openai_diag_.last_error_kind = d.last_error_kind;
        last_openai_diag_.ping_count = ws.ping_count();
        last_openai_diag_.last_ping_ms = ws.last_ping_ms();
        if (d.gated_turns != 0) {
            LOGI("Assistant", "OpenAI transcript gate: barge-in turns=%llu dropped as echo=%llu dropped as empty=%llu",
                 static_cast<unsigned long long>(d.gated_turns), static_cast<unsigned long long>(d.dropped_echo),
                 static_cast<unsigned long long>(d.dropped_empty));
        }
        if (d.truncates != 0) {
            LOGI("Assistant", "OpenAI session diag: responses=%llu toolCalls=%llu barges=%llu truncates=%llu "
                              "lastTruncate played=%lldms received=%lldms end=%lldms pings=%u",
                 static_cast<unsigned long long>(d.responses), static_cast<unsigned long long>(d.tool_calls),
                 static_cast<unsigned long long>(d.barges), static_cast<unsigned long long>(d.truncates),
                 static_cast<long long>(d.last_truncate_played_ms), static_cast<long long>(d.last_truncate_received_ms),
                 static_cast<long long>(d.last_truncate_end_ms), ws.ping_count());
        }
    }
    ws.close();
    cleanup_watcher();

    if (fallback_to_codex && running_.load() && !session_abort_.load()) {
        if (cb_.mark_chatgpt_realtime_unavailable) cb_.mark_chatgpt_realtime_unavailable(codex_fallback_reason);
        route_turn(sid, src, initial_text, cfg_snap, announcement, style);
        finish_routed_turn();
        return;
    }

    finish_voice_session(sid);
}

void AssistantManager::finish_voice_session(uint64_t sid) {
    if (live_voice_sid_.load()==sid) {
        quick_epoch_.fetch_add(1);
        live_voice_sid_=0;
        live_read_only_sid_=0;
        live_permission_ticket_=0;
    }
    initial_wake_command_.store(false);
    invalidate_full_barge();

    remote_recording_.store(false);
    remote_end_pending_.store(false);
    remote_turn_.store(false);
    quiet_reply_active_.store(false);

    if (!preserve_dialogue_on_exit_.load()) {
        std::lock_guard<std::mutex> lock(hist_mu_);
        conversation_.clear(); // UI audit history is not supplied to the model.
        live_user_text_.clear(); live_model_text_.clear();
        last_user_text_.clear(); last_model_text_.clear();
        LOGI("Assistant", "Dialogue history cleared at session end");
    }
    set_state(AssistantState::Idle);

    // Small suppression guard so trailing acoustic room reverb cannot re-trigger "алиса"
    wake_suppress_until_ms_.store(steady_now_ms() + 800);
    wake_word_.set_paused(mic_muted_.load());
    warm_cv_.notify_all();
    LOGI("Assistant", "Session #%llu ended cleanly", static_cast<unsigned long long>(sid));
}

json::Value AssistantManager::get_status_json() {
    using json::Value;
    Value obj = Value::make_obj();
    obj["state"] = Value::make_str(state_str(state_.load()));
    obj["active"] = Value::make_bool(is_active());
    obj["micMuted"] = Value::make_bool(mic_muted_.load());
    obj["quietReplyActive"] = Value::make_bool(quiet_reply_active_.load());
    {
        std::lock_guard<std::mutex> lk(warm_mu_);
        const auto now = steady_now_ms();
        const bool ready = (next_rt_.ws || rt_probing_) && !rt_cancel_ && !mic_muted_ && running_ &&
            !next_rt_.health.expired(now,std::time(nullptr)) && next_rt_.health.alive(now);
        obj["realtimeStandbyReady"] = Value::make_bool(ready);
        obj["realtimeStandbyConnecting"] = Value::make_bool(rt_connecting_ && !rt_cancel_);
        obj["realtimeStandbyAgeMs"] = Value::make_int(ready ? now-next_rt_.health.ready_ms : 0);
        obj["realtimeStandbyRetryMs"] = Value::make_int(std::max<int64_t>(0,rt_backoff_.retry_ms-now));
    }
    {
        bool sp_enabled = true;
        {
            std::lock_guard<std::mutex> clk(cfg_mu_);
            sp_enabled = cfg_.speaker_recognition;
        }
        SpeakerProfileSnapshot sp_snap;
        {
            std::lock_guard<std::mutex> slk(speaker_mu_);
            sp_snap = speaker_classifier_.snapshot();
        }
        Value sp = Value::make_obj();
        sp["enabled"] = Value::make_bool(sp_enabled);
        sp["category"] = Value::make_str(sp_enabled ? speaker_category_key(sp_snap.category) : "unknown");
        sp["labelRu"] = Value::make_str(sp_enabled ? speaker_category_ru(sp_snap.category) : "выкл");
        sp["pitchHz"] = Value::make_int(static_cast<int>(std::lround(sp_snap.pitch_hz)));
        sp["confidence"] = Value::make_num(sp_snap.confidence);
        sp["voicedFrames"] = Value::make_int(sp_snap.voiced_frames);
        obj["speakerProfile"] = std::move(sp);
    }
    Value remote_mic = Value::make_obj();
    remote_mic["recording"] = Value::make_bool(remote_recording_.load());
    remote_mic["samples"] = Value::make_int(static_cast<int64_t>(remote_samples_.load()));
    obj["remoteMic"] = std::move(remote_mic);
    obj["sessionsCount"] = Value::make_int(static_cast<int64_t>(sessions_count_.load()));

    AssistantConfig c;
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        c = cfg_;
    }

    Value ww = wake_word_.get_status_json();
    ww["replyStopReady"] = Value::make_bool(factory_speech_.ready());
    ww["replyStopFrames"] = Value::make_int(static_cast<int64_t>(factory_speech_.frames()));
    ww["replyStopPeak"] = Value::make_int(factory_speech_.peak(FactorySpeech::Stop));
    ww["replyEnoughPeak"] = Value::make_int(factory_speech_.peak(FactorySpeech::Enough));
    ww["replyStopHits"] = Value::make_int(static_cast<int64_t>(factory_speech_.hits()));
    if (factory_speech_.ready()) {
        for (auto w : {FactorySpeech::Quieter, FactorySpeech::Louder}) {
            const auto& counts = factory_speech_.volume_stats(w);
            auto v = Value::make_obj();
            v["peak"] = Value::make_int(factory_speech_.peak(w));
            v["weakFrames"] = Value::make_int(counts.weak.load());
            v["quietFrames"] = Value::make_int(counts.quiet.load());
            v["startingFrames"] = Value::make_int(counts.starting.load());
            v["talkingFrames"] = Value::make_int(counts.talking.load());
            v["isolated"] = Value::make_int(counts.isolated.load());
            v["echo"] = Value::make_int(counts.echo.load());
            v["rejected"] = Value::make_int(counts.rejected.load());
            v["accepted"] = Value::make_int(counts.applied.load());
            if (w == FactorySpeech::Quieter) {
                const auto shape = factory_speech_.quiet_window();
                if (shape.duration) {
                    auto s = Value::make_obj();
                    s["frames"] = Value::make_int(shape.duration);
                    s["first"] = Value::make_int(shape.first);
                    s["last"] = Value::make_int(shape.last);
                    s["support"] = Value::make_int(shape.support);
                    s["core"] = Value::make_int(shape.core);
                    s["peak"] = Value::make_int(shape.peak);
                    s["peakAt"] = Value::make_int(shape.peak_at);
                    s["guarded"] = Value::make_bool(shape.guarded);
                    v["lastCandidate"] = std::move(s);
                }
            }
            ww[w == FactorySpeech::Quieter ? "quieter" : "louder"] = std::move(v);
        }
    }
    ww["replyStopEchoes"] = Value::make_int(static_cast<int64_t>(factory_speech_.echoes()));
    obj["liveTrialPrepared"] = Value::make_int(live_preparations_.load());
    obj["liveTrialWarmHits"] = Value::make_int(live_warm_hits_.load());
    obj["liveTrialPrerollMs"] = Value::make_int(live_preroll_ms_.load());
    obj["liveTrialReadyMs"] = Value::make_int(live_ready_ms_.load());
    obj["livePrimary"] = Value::make_bool(live_primary_.load());
    obj["livePrimaryTurns"] = Value::make_int(live_primary_count_.load());
    obj["liveActionAttempts"] = Value::make_int(live_action_count_.load());
    obj["liveTrialCount"] = Value::make_int(live_trial_count_.load());
    obj["liveTrialUnavailable"] = Value::make_int(live_trial_unavailable_.load());
    obj["liveTrialFirstAudioMs"] = Value::make_int(live_trial_first_audio_ms_.load());
    obj["preservedFollowUps"] = Value::make_int(static_cast<int64_t>(preserved_followups_.load()));
    obj["lastFollowUpPrefixMs"] = Value::make_int(last_followup_prefix_ms_.load());
    ww["recoveredDetections"] = Value::make_int(static_cast<int64_t>(recovered_wakes_.load()));
    const bool alisa_cfg = is_alisa_name(c.name);
    const bool native_spotter = is_native_spotter_active(c);
    const bool stock_active = is_stock_wake_active(c);
    ww["engine"] = Value::make_str(stock_active ? "stock" : "kws");
    if (alisa_cfg) {
        const size_t active = stock_phrase_index(c);
        Value available = Value::make_arr();
        if (native_spotter || stock_alisa_available()) available.push(Value::make_str("\xD0\xB0\xD0\xBB\xD0\xB8\xD1\x81\xD0\xB0"));
        if (stock_yandex_available()) available.push(Value::make_str("\xD1\x8F\xD0\xBD\xD0\xB4\xD0\xB5\xD0\xBA\xD1\x81"));
        ww["availablePhrases"] = std::move(available);
        ww["stockFallback"] = Value::make_bool(!native_spotter && stock_fallback_to_kws_.load(std::memory_order_relaxed));
        if (stock_active) {
            const bool stock_ready = native_spotter || stock_ready_.load(std::memory_order_relaxed);
            ww["ready"] = Value::make_bool(stock_ready);
            ww["paused"] = Value::make_bool(mic_muted_.load());
            ww["status"] = Value::make_str(stock_ready ? "stock_listening" : "stock_waiting");
            ww["detections"] = Value::make_int(
                static_cast<int64_t>(stock_wake_detections_.load(std::memory_order_relaxed)));
            const char* active_phrase = active == 1 ? "\xD1\x8F\xD0\xBD\xD0\xB4\xD0\xB5\xD0\xBA\xD1\x81"
                                                    : "\xD0\xB0\xD0\xBB\xD0\xB8\xD1\x81\xD0\xB0";
            ww["phrase"] = Value::make_str(active_phrase);
            Value phrases = Value::make_arr();
            phrases.push(Value::make_str(active_phrase));
            ww["phrases"] = std::move(phrases);
        }
    }
    const bool factory = use_factory_speech(c);
    if (factory) {
        const bool alt = c.wake_phrase == "yandex";
        const char* phrase = alt ? "яндекс" : "алиса";
        auto names = Value::make_arr();
        if (factory_speech_.supports(false)) names.push(Value::make_str("алиса"));
        if (factory_speech_.supports(true)) names.push(Value::make_str("яндекс"));
        ww["availablePhrases"] = std::move(names);
        auto active = Value::make_arr();
        active.push(Value::make_str(phrase));
        ww["phrases"] = std::move(active);
        ww["phrase"] = Value::make_str(phrase);
        ww["engine"] = Value::make_str("stock");
        ww["source"] = Value::make_str("ServicesIosdk");
        ww["status"] = Value::make_str("stock_listening");
        ww["ready"] = Value::make_bool(true);
        ww["stockFallback"] = Value::make_bool(false);
        ww["paused"] = Value::make_bool(mic_muted_ || remote_turn_ || !c.wake_word_enabled);
        ww["detections"] = Value::make_int(static_cast<int64_t>(stock_wake_detections_.load()));
        ww["effectiveThreshold"] = Value::make_num(alt ? .93 : .44);
        ww["vadSpeech"] = Value::make_bool(factory_speech_.talking());
        ww["vadStarts"] = Value::make_int(static_cast<int64_t>(factory_speech_.starts()));
        ww["vadEnds"] = Value::make_int(static_cast<int64_t>(factory_speech_.ends()));
        ww["ignoredPlayback"] = Value::make_int(static_cast<int64_t>(factory_speech_.echoes()));
        ww["queueOverflows"] = Value::make_int(static_cast<int64_t>(factory_speech_.drops()));
        ww["lastAudioLagMs"] = Value::make_int(factory_speech_.lag_ms());
        ww["queuedAudioMs"] = Value::make_int(factory_speech_.queued_ms());
        ww["droppedQueuedAudioMs"] = Value::make_int(factory_speech_.mic_lost_ms());
        ww["micOverflows"] = Value::make_int(factory_speech_.mic_drops());
        ww["renderOverflows"] = Value::make_int(factory_speech_.drops()-factory_speech_.mic_drops());
        ww["enhancedFrames"] = Value::make_int(factory_speech_.clean_frames());
        ww["enhancedDetections"] = Value::make_int(factory_speech_.clean_hits());
        ww["enhancedSkips"] = Value::make_int(factory_speech_.clean_shed());
        ww["acceptedCommands"] = Value::make_int(factory_speech_.accepted());
        ww["ignoredCommands"] = Value::make_int(factory_speech_.rejected());
    }
    obj["wakeWord"] = std::move(ww);

    obj["enabled"] = Value::make_bool(c.enabled);
    obj["mode"] = Value::make_str(c.mode);
    obj["quickCommandsReady"] = Value::make_bool(false);
    obj["provider"] = Value::make_str(c.mode);
    obj["model"] = Value::make_str(active_model(c));
    obj["profileOverride"] = get_profile_override_json();
    obj["voiceName"] = Value::make_str(active_voice(c));
    obj["proxyHost"] = Value::make_str(uses_openai(c) ? c.openai_proxy_host : c.gemini_proxy_host);
    obj["proxyActive"] = Value::make_bool(use_proxy_host_.load() &&
                                          !(uses_openai(c) ? c.openai_proxy_host : c.gemini_proxy_host).empty());
    obj["warmReady"] = Value::make_bool(warm_ready_flag_.load(std::memory_order_relaxed));
    obj["warmHits"] = Value::make_int(static_cast<int64_t>(warm_hits_.load()));
    obj["hasApiKey"] = Value::make_bool(!active_api_key(c).empty());
    {
        // Voice catalogue of the active backend plus one entry per backend, so the
        // Web UI and the launcher stop hard-coding provider voices and labels.
        const char* provider = (uses_openai(c) || uses_chatgpt_oauth(c)) ? "openai" : "gemini";
        obj["voiceProvider"] = Value::make_str(provider);
        auto voices_json = [&](const char* p) {
            Value arr = Value::make_arr();
            for (const auto& v : voices_for(p)) {
                Value o = Value::make_obj();
                o["id"] = Value::make_str(v.id);
                o["label"] = Value::make_str(v.label_ru);
                o["gender"] = Value::make_str(v.gender);
                o["default"] = Value::make_bool(std::strcmp(v.id, default_voice(p)) == 0);
                arr.push(std::move(o));
            }
            return arr;
        };
        obj["voices"] = voices_json(provider);
        const std::string& voice = active_voice(c);
        std::string gender = "female";
        for (const auto& v : voices_for(provider)) {
            if (voice == v.id) gender = v.gender;
        }
        obj["voiceGender"] = Value::make_str(gender);

        Value providers = Value::make_arr();
        {
            Value g = Value::make_obj();
            g["id"] = Value::make_str("gemini");
            g["label"] = Value::make_str("Gemini Live");
            Value gm = Value::make_arr();
            gm.push(Value::make_str("gemini-4-live"));
            gm.push(Value::make_str("gemini-3.8-live"));
            gm.push(Value::make_str("gemini-2.5-flash-native-audio-preview"));
            g["models"] = std::move(gm);
            g["defaultModel"] = Value::make_str("gemini-4-live");
            g["defaultVoice"] = Value::make_str(default_voice("gemini"));
            g["keyLabel"] = Value::make_str("Gemini API Key");
            g["keyPlaceholder"] = Value::make_str("AIza... или AQ.Ab8...");
            g["keySet"] = Value::make_bool(!c.gemini_api_key.empty());
            g["routeLabel"] = Value::make_str("Соединение с Gemini");
            g["routeSupported"] = Value::make_bool(true);
            g["routeHint"] = Value::make_str("smart-auto — автоматический выбор адреса через Smart DNS. Можно указать свой сервер; пустое поле отключает запасной маршрут.");
            g["warning"] = Value::make_str("");
            g["voices"] = voices_json("gemini");
            providers.push(std::move(g));

            Value o = Value::make_obj();
            o["id"] = Value::make_str("openai");
            o["label"] = Value::make_str("ChatGPT (OpenAI Realtime)");
            Value om = Value::make_arr();
            om.push(Value::make_str(openai_rt::kDefaultModel));
            om.push(Value::make_str("gpt-realtime-2.1"));
            o["models"] = std::move(om);
            o["defaultModel"] = Value::make_str(openai_rt::kDefaultModel);
            o["defaultVoice"] = Value::make_str(default_voice("openai"));
            o["keyLabel"] = Value::make_str("OpenAI API Key");
            o["keyPlaceholder"] = Value::make_str("sk-proj-...");
            o["keySet"] = Value::make_bool(!c.openai_api_key.empty());
            o["routeLabel"] = Value::make_str("Соединение с OpenAI (свой SNI-прокси)");
            o["routeSupported"] = Value::make_bool(false);
            o["routeHint"] = Value::make_str("");
            o["warning"] = Value::make_str("Доступ к OpenAI через VPN формально нарушает его условия — в августе 2026 массово блокировали аккаунты. Продолжайте на свой риск.");
            o["voices"] = voices_json("openai");
            providers.push(std::move(o));
        }
        obj["providers"] = std::move(providers);
    }
    {
        // Last OpenAI session diagnostics (empty counters until the first session).
        std::lock_guard<std::mutex> dlk(diag_mu_);
        Value diag = Value::make_obj();
        diag["responses"] = Value::make_int(static_cast<int64_t>(last_openai_diag_.responses));
        diag["toolCalls"] = Value::make_int(static_cast<int64_t>(last_openai_diag_.tool_calls));
        diag["bargeIns"] = Value::make_int(static_cast<int64_t>(last_openai_diag_.barges));
        diag["truncates"] = Value::make_int(static_cast<int64_t>(last_openai_diag_.truncates));
        diag["gatedTurns"] = Value::make_int(static_cast<int64_t>(last_openai_diag_.gated_turns));
        diag["droppedEcho"] = Value::make_int(static_cast<int64_t>(last_openai_diag_.dropped_echo));
        diag["droppedEmpty"] = Value::make_int(static_cast<int64_t>(last_openai_diag_.dropped_empty));
        diag["lastUsageTotalTokens"] = Value::make_int(last_openai_diag_.last_usage_total);
        diag["lastUsageCachedTokens"] = Value::make_int(last_openai_diag_.last_usage_cached);
        Value tr = Value::make_obj();
        tr["playedMs"] = Value::make_int(last_openai_diag_.last_truncate_played_ms);
        tr["receivedMs"] = Value::make_int(last_openai_diag_.last_truncate_received_ms);
        tr["audioEndMs"] = Value::make_int(last_openai_diag_.last_truncate_end_ms);
        diag["lastTruncate"] = std::move(tr);
        diag["pingCount"] = Value::make_int(static_cast<int64_t>(last_openai_diag_.ping_count));
        diag["lastPingMs"] = Value::make_int(last_openai_diag_.last_ping_ms);
        diag["lastRateLimits"] = Value::make_str(last_openai_diag_.last_rate_limits);
        diag["lastErrorKind"] = Value::make_str(last_openai_diag_.last_error_kind);
        obj["diag"] = std::move(diag);
    }
    const bool oauth_ready = uses_chatgpt_oauth(c) && cb_.is_chatgpt_oauth_logged_in && cb_.is_chatgpt_oauth_logged_in();
    obj["localReady"] = Value::make_bool(!active_api_key(c).empty() || oauth_ready || (!uses_openai(c) && (c.routing == "pc" || c.routing == "cloud")));
    obj["routing"] = Value::make_str(uses_openai(c) ? "live" : c.routing);
    obj["pcConfigured"] = Value::make_bool(local_voice::valid_pc(c.pc_address) && !c.pc_model.empty());
    obj["agentMode"] = Value::make_bool(c.agent_mode);
    obj["agentOrchestrator"] = Value::make_bool(c.agent_orchestrator);
    obj["agentModel"] = Value::make_str(c.agent_model);
    obj["geminiLiveFallbackActive"] = Value::make_bool(gemini_live4_fallback_.load());

    Value hist = Value::make_arr();
    {
        std::lock_guard<std::mutex> lk(hist_mu_);
        obj["conversationContextTurns"] = Value::make_int(conversation_.snapshot().size());
        obj["conversationContextBytes"] = Value::make_int(conversation_.bytes());
        obj["lastError"] = Value::make_str(last_error_);
        obj["lastRoute"] = Value::make_str(last_route_);
        obj["lastTrigger"] = Value::make_str(last_trigger_reason_);
        obj["liveUserText"] = Value::make_str(live_user_text_);
        obj["liveModelText"] = Value::make_str(live_model_text_);
        obj["lastUserText"] = Value::make_str(last_user_text_);
        obj["lastModelText"] = Value::make_str(last_model_text_);
        for (const auto& h : history_) {
            Value item = Value::make_obj();
            item["role"] = Value::make_str(h.role);
            item["text"] = Value::make_str(h.text);
            item["ts"] = Value::make_str(h.ts);
            hist.push(std::move(item));
        }
    }
    obj["history"] = std::move(hist);
    return obj;
}

} // namespace openstation
