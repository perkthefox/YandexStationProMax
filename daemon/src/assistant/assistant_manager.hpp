#pragma once

#include "assistant/gemini_key_pool.hpp"
#include "assistant/realtime_standby.hpp"
#include "assistant/wake_word.hpp"
#include "assistant/factory_speech.hpp"
#include "assistant/live_standby.hpp"
#include "assistant/live_helper.hpp"
#include "assistant/conversation_input.hpp"
#include "assistant/local_commands.hpp"
#include "assistant/quick_commands.hpp"
#include "assistant/conversation_context.hpp"
#include "assistant/live_turn_policy.hpp"
#include "assistant/barge_onset_buffer.hpp"
#include "assistant/speaker_classifier.hpp"
#include "config.hpp"
#include "hw/framebuffer_hw.hpp"
#include "plugins/plugin_host_types.hpp"
#include "utils/json_min.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace openstation {

enum class AssistantState {
    Idle,
    Connecting,
    Listening,
    Thinking,
    Speaking,
    Error
};

struct RoomLightRequest {
    bool on;
    // Unnamed commands have no session. A named command carries only
    // callbacks that outlive the session's stack, never its audio or text.
    std::function<bool()> current;
    std::function<void(bool)> completed;
};

struct AssistantCallbacks {
    std::function<void(const int16_t* samples, size_t frames, int rate, int channels, uint32_t hold_id)> play_pcm;
    std::function<void()> clear_playback;
    std::function<void(const QuickAction&)> quick_command;
    std::function<void(bool)> adjust_voice_volume;
    std::function<json::Value(const std::string&, const json::Value&, const std::atomic<bool>*)> live_app;
    std::function<json::Value(const std::string&, const json::Value&, const std::atomic<bool>*)> live_read;
    std::function<bool(RoomLightRequest)> request_room_light;
    std::function<std::string(const local_voice::Intent&)> local_command;
    std::function<std::string(const std::string&)> match_manual_scene;
    std::function<bool(uint64_t, const std::string&, bool)> speak_local;
    std::function<void()> stop_remote_capture;
    std::function<bool()> is_music_playing;
    std::function<bool()> is_playback_or_tail_active;
    std::function<bool()> speaker_fifo_active;
    // Frames of a response (play_pcm hold_id) already handed to the audio driver.
    std::function<uint64_t(uint32_t hold_id)> played_hold_frames_48k;
    std::function<uint64_t()> total_hold_written_48k;
    std::function<bool()> is_alarm_ringing;
    std::function<size_t()> active_timer_count;
    std::function<void()> play_wake_chime;
    std::function<void()> play_quick_chime;
    std::function<void()> play_error_chime;
    std::function<void(VoiceVisualState)> set_visual_state;
    std::function<void(const std::string& text, uint8_t r, uint8_t g, uint8_t b, int duration_ms)> show_screen_text;
    std::function<bool()> is_reply_marquee_disabled;
    std::function<void(const json::Value& evt)> broadcast_event;
    std::function<json::Value(const std::string& name, const json::Value& args,
                              const std::atomic<bool>* abort_req)> execute_tool;
    std::function<json::Value(const std::string& action, bool dialogue_context,
                              const std::atomic<bool>* abort_req)> short_music_command;
    std::function<std::string()> get_runtime_context;
    std::function<json::Value()> get_plugin_tools;
    std::function<std::string()> get_plugin_instructions;
    // Final (non-partial) user transcript, used for plugin voiceCommands.
    std::function<void(const std::string& text)> on_final_user_text;
    // Cloud STT helper used when non-Live text routing (pc / cloud) receives voice audio.
    std::function<bool(const std::vector<int16_t>& pcm, std::string& out_text, std::string& out_err)> transcribe_audio;
    // Experimental ChatGPT Plus/Pro OAuth callbacks (primary: native OpenAI Realtime voice via
    // ephemeral client_secrets; fallback: Codex Responses + Russian TTS).
    std::function<bool()> is_chatgpt_oauth_logged_in;
    std::function<bool(const AssistantConfig& cfg,
                       std::string& out_key,
                       std::string& out_model,
                       std::vector<std::string>& out_connect_hosts,
                       std::string& out_err,
                       const std::atomic<bool>* abort_req)> mint_chatgpt_realtime_key;
    std::function<void(const std::string& reason)> mark_chatgpt_realtime_unavailable;
    std::function<bool(const std::vector<int16_t>& pcm,
                       std::string& out_text,
                       std::string& out_err,
                       const std::atomic<bool>* abort_req)> transcribe_oauth_audio;
    std::function<bool(const AssistantConfig& cfg,
                       const std::string& instructions,
                       const std::vector<ContextTurn>& history,
                       const std::string& user_text,
                       const json::Value& tools,
                       std::string& out_answer,
                       std::string& out_err,
                       const std::atomic<bool>* abort_req)> chatgpt_oauth_turn;
    // Triggered when Gemini closes due to location/region or proxy failure.
    std::function<void()> on_geo_blocked;
    // Triggered when local Sherpa KWS hears the wake word while mode == "wyoming".
    std::function<bool()> on_wyoming_wake;
};

struct DialogEntry {
    std::string role; // "user", "model", "tool"
    std::string text;
    std::string ts;
};

class TlsWsClient;

class AssistantManager {
public:
    AssistantManager() = default;
    ~AssistantManager();

    AssistantManager(const AssistantManager&) = delete;
    AssistantManager& operator=(const AssistantManager&) = delete;

    bool start(const AssistantConfig& cfg, AssistantCallbacks cb);
    void stop();
    void update_config(const AssistantConfig& cfg);
    void set_gemini_key_pool(std::shared_ptr<GeminiKeyPool> pool);
    json::Value gemini_key_pool_status_json() const;
    void set_mic_muted(bool muted);
    void set_mic_sensitivity(int sensitivity);
    void set_wyoming_local_kws(bool enabled);

    void feed_audio_16k(const int16_t* samples, size_t count, float rms, float noise_rms, bool vqe_input = false,
                        float raw_rms = -1.0f, float raw_noise = 0.0f, bool echo_aligned = false);

    void feed_factory_16k(const float* vqe, size_t count, const float* clean, bool rendered);
    void feed_playback_16k(const int16_t* samples, size_t count);
    bool trigger_session(const std::string& reason = "manual");
    bool trigger_wake_session(const std::string& keyword = "stock");
    bool trigger_native_wake_session();
    void set_native_spotter_ready(bool ready);
    bool toggle_session();
    bool begin_remote_turn();
    void feed_remote_audio_16k(const int16_t* samples, size_t count);
    void end_remote_turn(bool failed = false);
    // Push-to-talk released before any remote audio arrived (a quick tap): close quietly.
    bool cancel_empty_remote_turn();
    void stop_session(const std::string& reason = "stop");
    bool send_text_prompt(const std::string& text, const std::string& display_text = "");
    void local_speech_done(uint64_t id) { { std::lock_guard<std::mutex> lk(tx_mu_); speech_done_.store(id); } tx_cv_.notify_all(); }
    void clear_dialog();
    bool announce_update(const std::string& text);
    void invalidate_warm_gemini(bool reset_backoff = false);

    // --- Host API v3: runtime profile override (never persisted to config.json) ---
    void set_profile_override(const AssistantProfile& profile);
    void clear_profile_override();
    bool has_profile_override() const;
    json::Value get_profile_override_json() const;

    // --- Host API v3: announcement queue / one-shot preview / persona greeting ---
    // mode: "alert" | "announcement". Queued, never interrupts a live dialog.
    bool announce_text(const std::string& text, const std::string& mode);
    bool preview_voice(const std::string& voice, const std::string& text);
    bool greet_persona(const std::string& greeting);

    bool is_active() const;
    AssistantState state() const { return state_.load(); }
    float last_mic_rms() const { return last_mic_rms_.load(); }
    static const char* state_str(AssistantState st);
    static bool is_male_voice_name(const std::string& voice_name);
    static std::string personalize_system_prompt(std::string custom_sp,
                                                 const std::string& raw_name,
                                                 bool is_male_voice);

    json::Value get_status_json();

private:
    enum class TriggerSource { WakeWord, Manual, Remote, Text };
    enum class SessionStyle { Normal = 0, Alert = 1, Announcement = 2, Preview = 3, Greet = 4, Home = 5 };

    struct RecoveredWake {
        std::vector<int16_t> pcm;
        uint64_t end_sample = 0;
        uint64_t epoch = 0;
    };
    // Last OpenAI session telemetry exposed in GET /api/status (empty counters until first session).
    struct OpenAiDiag {
        uint64_t responses = 0, tool_calls = 0, barges = 0, truncates = 0;
        uint64_t gated_turns = 0, dropped_echo = 0, dropped_empty = 0;
        int64_t last_usage_total = 0, last_usage_cached = 0;
        int64_t last_truncate_played_ms = 0, last_truncate_received_ms = 0, last_truncate_end_ms = 0;
        uint32_t ping_count = 0;
        int64_t last_ping_ms = 0;
        std::string last_rate_limits;
        std::string last_error_kind;
    };

    bool start_session_internal(TriggerSource src,
                                const std::string& initial_text,
                                const std::string& wake_kw,
                                uint64_t interrupted_session = 0,
                                const RecoveredWake* recovered = nullptr,
                                SessionStyle style = SessionStyle::Normal,
                                uint64_t detected_end = 0,
                                const std::string& display_text = "");
    void session_worker(uint64_t sid,
                        TriggerSource src,
                        std::string initial_text,
                        AssistantConfig cfg_snap,
                        bool announcement,
                        std::vector<ContextTurn> replay_context,
                        SessionStyle style = SessionStyle::Normal);
    void prepare_live_trial(const AssistantConfig& cfg, bool enabled);
    bool take_live_trial(uint64_t sid, const AssistantConfig& cfg);
    bool run_live_trial(uint64_t sid, const AssistantConfig& cfg, int64_t ticket, bool primary,
                        std::unique_ptr<LiveHelper> prepared);
    std::mutex live_slot_mu_;
    live_v3::Standby<LiveHelper> live_slot_;
    std::atomic<uint64_t> live_preparations_{0}, live_warm_hits_{0};
    std::atomic<int64_t> live_ready_ms_{-1}, live_preroll_ms_{0};
    std::atomic<uint64_t> live_primary_count_{0}, live_action_count_{0};
    std::atomic<bool> live_primary_{false};
    // These are assigned before the audio reader can see Connecting. A
    // pending read-only turn must not inherit the normal provider's actions.
    std::atomic<uint64_t> live_read_only_sid_{0}, live_voice_sid_{0};
    std::atomic<int64_t> live_permission_ticket_{0};
    bool live_read_only() const {
        const auto id=live_read_only_sid_.load();
        return id!=0 && id==session_seq_.load();
    }
    void finish_voice_session(uint64_t sid);
    std::atomic<uint64_t> live_trial_count_{0}, live_trial_unavailable_{0};
    std::atomic<int64_t> live_trial_first_audio_ms_{-1};
    void run_turn(uint64_t sid, TriggerSource src, std::string initial_text,
                  AssistantConfig cfg_snap, bool announcement,
                  std::vector<ContextTurn> replay_context, SessionStyle style);
    bool route_turn(uint64_t sid, TriggerSource& src, std::string& text,
                    AssistantConfig& cfg, bool announcement, SessionStyle style);
    std::vector<int16_t> capture_voice_for_chat(TriggerSource src,
                                                bool is_followup = false,
                                                int followup_wait_ms = 0,
                                                int vad_silence_ms = 900);
    std::string chat_completion(const AssistantConfig&, const std::string&);
    void abort_active_session_locked();
    void start_voice_stop_worker();
    void handle_voice_stop(bool bare_stop, uint64_t expected_epoch = UINT64_MAX);
    void start_announcement_worker();
    void announcement_worker_loop();
    void start_warm_worker();
    void stop_warm_worker();
    void warm_gemini_loop();
    std::string build_warm_gemini_key(const AssistantConfig& c, bool use_proxy, bool google_search) const;
    bool take_warm_gemini(const std::string& key,
                          bool& use_proxy_out,
                          bool& google_search_out,
                          bool& affective_out,
                          std::string& baked_ctx_out,
                          std::string& baked_dt_out,
                          std::unique_ptr<TlsWsClient>& ws_out);
    // Pending onset audio in "full" mode is protected across barge-in handoff.
    void invalidate_full_barge();

    void set_state(AssistantState st);
    uint64_t append_history(const std::string& role, const std::string& text, bool remember = true);
    std::vector<ContextTurn> snapshot_context();
    void interrupt_context();
    void emit_event(const std::string& kind, const std::string& role = "", const std::string& text = "");
    void set_error(const std::string& msg, bool play_chime = true);

    AssistantConfig apply_session_profile(AssistantConfig c, bool announcement, SessionStyle style) const;
    std::string build_session_prompt(const AssistantConfig& c, SessionStyle style) const;
    json::Value build_setup_json(const AssistantConfig& c, bool announcement = false, bool manual_activity = false,
                                 SessionStyle style = SessionStyle::Normal) const;
    WakeWordSettings to_ww_settings(const AssistantConfig& c, int mic_sensitivity, bool stock_active, bool wyoming_local_kws = false);
    bool is_native_spotter_active(const AssistantConfig& c) const;
    bool is_stock_wake_active(const AssistantConfig& c) const;
    std::atomic<bool> native_spotter_ready_{false};

    AssistantConfig cfg_;
    int mic_sensitivity_ = 85;
    mutable std::mutex cfg_mu_;
    AssistantCallbacks cb_;
    WakeWordEngine wake_word_;
    FactorySpeech factory_speech_;
    std::atomic<bool> legacy_deferred_{false};
    bool use_factory_speech(const AssistantConfig& c) const;
    bool factory_command(FactorySpeech::Word word, uint64_t epoch);
    bool quick_from_factory_ = false;

    // Asynchronous music stop worker triggered by Sherpa KWS stop keywords (no Vosk).
    std::mutex quick_worker_mu_;
    std::thread quick_worker_;
    std::mutex quick_pcm_mu_;
    std::condition_variable quick_pcm_cv_;
    bool quick_stop_pending_ = false;
    QuickCommand quick_music_pending_ = QuickCommand::None;
    uint64_t quick_music_epoch_ = 0;
    std::atomic<uint64_t> quick_epoch_{0};
    std::atomic<uint64_t> recovered_wakes_{0};

    std::atomic<bool> running_{false};
    std::atomic<bool> mic_muted_{false};
    std::atomic<AssistantState> state_{AssistantState::Idle};

    // Circular pre-roll PCM buffer (16 kHz mono) for wake and interruption.
    std::mutex pre_mu_;
    std::vector<int16_t> pre_ring_;
    size_t pre_head_ = 0;
    size_t pre_count_ = 0;
    uint64_t pre_end_sample_ = 0;

    // Outgoing audio & prompt queue for active session
    std::mutex tx_mu_;
    std::condition_variable tx_cv_;
    std::vector<int16_t> tx_pcm_;
    std::atomic<uint64_t> preserved_followups_{0};
    std::atomic<int> last_followup_prefix_ms_{0};
    FollowUpOnset followup_onset_;  // protected by tx_mu_
    std::atomic<uint64_t> tx_pcm_epoch_{0};
    std::deque<std::string> tx_texts_;
    std::atomic<bool> uncommitted_speech_{false};
    std::atomic<int> speech_run_frames_{0};
    std::atomic<int64_t> named_reply_stop_until_ms_{0};
    std::atomic<bool> initial_wake_command_{false};
    std::mutex voice_stop_mu_;
    std::atomic<float> last_mic_rms_{0.0f};
    std::atomic<float> last_noise_rms_{50.0f};
    std::atomic<bool> quiet_reply_active_{false};
    std::atomic<int64_t> last_speech_ms_{0};
    std::atomic<int64_t> last_voice_ms_{0};
    std::atomic<int64_t> wake_energy_ms_{0}; // tentative only, independent of confirmed speech
    mutable std::mutex speaker_mu_;
    SpeakerClassifier speaker_classifier_;
    std::atomic<bool> remote_turn_{false};
    std::atomic<bool> remote_recording_{false};
    std::atomic<bool> remote_end_pending_{false};
    std::atomic<uint64_t> remote_samples_{0};

    // Session thread management
    std::mutex session_ctrl_mu_;
    std::thread session_thread_;
    std::atomic<uint64_t> session_seq_{0};
    std::atomic<bool> session_abort_{false};
    std::atomic<uint64_t> speech_done_{0};
    std::string last_route_;

    // Transcript & telemetry state
    std::mutex hist_mu_;
    std::deque<DialogEntry> history_;
    ConversationContext conversation_;
    std::atomic<bool> preserve_dialogue_on_exit_{false};
    std::string live_user_text_;
    std::string live_model_text_;
    std::string last_user_text_;
    std::string last_model_text_;
    std::string last_error_;
    std::string last_trigger_reason_;
    std::atomic<uint64_t> sessions_count_{0};
    std::atomic<uint64_t> stock_wake_detections_{0};
    std::atomic<bool> stock_ready_{false};
    std::atomic<bool> stock_fallback_to_kws_{false};
    std::atomic<bool> wyoming_local_kws_{false};
    std::mutex stock_mu_;
    StockSpotterHealth stock_health_;
    std::mutex barge_mu_;
    BargeInGate barge_in_;
    BargeOnsetWindow barge_onset_{320U * static_cast<size_t>(std::max(11, BargeInGate::kTriggerFrames))};
    std::atomic<uint64_t> full_capture_epoch_{0};
    struct PendingFullBarge {
        uint64_t sid = 0, epoch = 0;
        uint32_t sequence = 0;
        bool active = false, published = false;
        int64_t trigger_ms = 0;
        std::vector<int16_t> pcm;
    } pending_full_;
    std::atomic<uint64_t> full_protected_epoch_{0};
    std::atomic<int64_t> last_full_barge_ms_{0};
    std::mutex echo_mu_;
    EchoTracker echo_tracker_;
    std::mutex diag_mu_;
    OpenAiDiag last_openai_diag_;
    std::atomic<uint32_t> hold_seq_{0};
    std::atomic<uint32_t> cur_hold_id_{0};
    std::atomic<uint32_t> barge_in_seq_{0};
    std::mutex playback_mu_;
    std::mutex native_interrupt_mu_;
    bool native_session_open_ = false;
    std::atomic<bool> name_interrupt_pending_{false};
    std::atomic<bool> wake_input_phase_{false};
    std::atomic<bool> tool_abort_{false};
    std::atomic<int64_t> tool_deadline_ms_{0};
    std::atomic<bool> use_proxy_host_{false};
    std::atomic<bool> search_quota_unsupported_{false};
    std::atomic<bool> gemini_live4_fallback_{false};

    // Guard to avoid self-retriggering right after a session ends
    std::atomic<int64_t> wake_suppress_until_ms_{0};
    std::atomic<bool> last_vqe_input_{false};

    // Host API v3: runtime profile override + announcement queue.
    mutable std::mutex profile_mu_;
    AssistantProfile profile_override_;
    bool profile_override_active_ = false;
    std::atomic<bool> affective_dialog_disabled_{false};
    std::string preview_voice_name_;
    // A profile change made from inside a tool call reconnects the current session
    // (like a voice change) instead of stopping it or starting a second one.
    std::atomic<bool> profile_reload_requested_{false};
    std::string pending_persona_greeting_; // guarded by profile_mu_

    std::mutex announce_mu_;
    std::condition_variable announce_cv_;
    std::deque<std::pair<std::string, std::string>> announce_queue_; // text, mode
    std::thread announce_thread_;
    std::atomic<bool> announce_stop_{false};
    std::string last_announce_text_;
    int64_t last_announce_ms_ = 0;

    // Pre-warmed standby Gemini Live WebSocket (already past setupComplete) for instant wake response.
    struct WarmGeminiState {
        std::unique_ptr<TlsWsClient> ws;
        std::string key;
        std::string runtime_ctx;
        std::string baked_dt;
        bool use_proxy = false;
        std::string proxy_host;
        bool google_search = false;
        bool affective_in_setup = false;
        int64_t created_ms = 0;
        int64_t last_ping_ms = 0;
    };
    std::mutex warm_mu_;
    std::condition_variable warm_cv_;
    std::thread warm_thread_;
    std::atomic<bool> warm_stop_{false};
    std::atomic<bool> warm_yield_{false};
    std::atomic<bool> warm_invalidate_req_{false};
    std::mutex warm_abort_mu_;
    TlsWsClient* warm_abort_target_ = nullptr;
    WarmGeminiState warm_;
    // The idle worker owns the socket during I/O. Only a fresh session.created
    // is transferred to a foreground turn. All other state is turn-local.
    struct ReadyRealtime {
        std::unique_ptr<TlsWsClient> ws;
        std::string hello;
        std::string voice, model;
        realtime_standby::Health health;
    } next_rt_;
    uint64_t rt_generation_ = 0; // warm_mu_
    std::atomic<bool> rt_cancel_{false};
    TlsWsClient* rt_io_ = nullptr; // non-owning, protected by warm_mu_
    realtime_standby::Backoff rt_backoff_;
    bool rt_probing_ = false;
    bool rt_connecting_ = false;
    bool prepare_next_realtime(const AssistantConfig& cfg, ReadyRealtime& slot);
    static bool check_realtime(ReadyRealtime& slot, bool idle);
    bool warm_probing_ = false;
    std::atomic<bool> warm_ready_flag_{false};
    int64_t warm_next_try_ms_ = 0;
    int warm_fail_count_ = 0;
    std::atomic<uint64_t> warm_hits_{0};
    mutable std::mutex key_pool_mu_;
    std::shared_ptr<GeminiKeyPool> gemini_key_pool_ = std::make_shared<GeminiKeyPool>();
};

} // namespace openstation
