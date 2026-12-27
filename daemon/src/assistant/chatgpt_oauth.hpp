#pragma once

#include "assistant/conversation_context.hpp"
#include "utils/json_min.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace openstation {
namespace chatgpt_oauth {

constexpr const char* kClientId = "app_EMoamEEZ73f0CkXaXp7hrann";
constexpr const char* kDeviceUserCodeUrl = "https://auth.openai.com/api/accounts/deviceauth/usercode";
constexpr const char* kDeviceTokenUrl = "https://auth.openai.com/api/accounts/deviceauth/token";
constexpr const char* kOAuthTokenUrl = "https://auth.openai.com/oauth/token";
constexpr const char* kDeviceRedirectUri = "https://auth.openai.com/deviceauth/callback";
constexpr const char* kDeviceVerificationUrl = "https://auth.openai.com/codex/device";
constexpr const char* kCodexResponsesUrl = "https://chatgpt.com/backend-api/codex/responses";
constexpr const char* kCodexModelsUrl = "https://chatgpt.com/backend-api/codex/models?client_version=0.179.0";
constexpr const char* kCodexRealtimeClientSecretsUrl = "https://api.openai.com/v1/realtime/client_secrets";
constexpr const char* kTranscribeUrl = "https://chatgpt.com/backend-api/transcribe";
constexpr const char* kCodexCliUserAgent = "codex-cli/0.179.0";
constexpr const char* kDefaultRealtimeModel = "gpt-realtime-1.5";
constexpr const char* kDefaultRealtimeVoice = "marin";
constexpr const char* kDefaultModel = "gpt-6.2-sol";
constexpr const char* kDefaultProxy = "smart-auto";
constexpr const char* kDefaultTokenPath = "/data/local/openstation/.chatgpt_oauth.json";

struct JwtClaims {
    std::string account_id;
    std::string plan_type;
    std::string email;
    int64_t exp = 0;
};

struct CodexFunctionCall {
    std::string call_id;
    std::string name;
    std::string arguments;
};

struct CodexTurnResult {
    std::string text;
    std::vector<CodexFunctionCall> tool_calls;
    std::string error;
    bool completed = false;
};

bool model_allowed(const std::string& model);
bool is_retired_codex_model(const std::string& model);
std::string canonical_model(const std::string& model);
std::vector<std::string> parse_codex_models_catalog(const std::string& body);
std::string extract_codex_http_error(const std::string& body);
bool realtime_model_allowed(const std::string& model);
// Diagnostic names never make a model selectable in normal operation.
bool realtime_probe_model_allowed(const std::string& model);
std::string canonical_realtime_model(const std::string& model);
// The empty attempt means a bare {} payload, never allowed for an exact-model probe.
std::vector<std::string> realtime_model_attempts(const std::string& requested, bool strict);
bool resolve_realtime_mint_model(const std::string& attempted, const std::string& server_model,
                                 bool strict, std::string& effective);
std::string canonical_realtime_voice(const std::string& voice);
std::string sanitize_proxy(const std::string& raw);
bool base64url_decode(std::string_view in, std::string& out);
bool parse_jwt_claims(const std::string& jwt, JwtClaims& out);
bool parse_codex_sse(const std::string& sse_body, CodexTurnResult& out);
json::Value build_realtime_client_secret_body(const std::string& model, const std::string& voice,
                                               bool strict_model = false);
bool parse_realtime_client_secret_response(const std::string& body,
                                           std::string& out_value,
                                           std::string& out_model,
                                           int64_t& out_expires_at);
json::Value build_codex_responses_body(const std::string& model,
                                       const std::string& instructions,
                                       const json::Value& input_items,
                                       const json::Value& tools);
std::vector<uint8_t> encode_pcm16k_wav(const std::vector<int16_t>& pcm);
std::string build_multipart_wav_body(const std::vector<uint8_t>& wav, const std::string& boundary);

class ChatGptOAuthManager {
public:
    using ToolExecutor = std::function<json::Value(const std::string& name,
                                                   const json::Value& args,
                                                   const std::atomic<bool>* abort_req)>;
    using PartialTextCb = std::function<void(const std::string& text)>;

    ChatGptOAuthManager() = default;
    ~ChatGptOAuthManager();

    ChatGptOAuthManager(const ChatGptOAuthManager&) = delete;
    ChatGptOAuthManager& operator=(const ChatGptOAuthManager&) = delete;

    void init(const std::string& token_path = kDefaultTokenPath);
    void stop();

    bool is_logged_in() const;
    json::Value status_json() const;

    bool start_device_login(const std::string& proxy_mode, json::Value& out_info, std::string& out_err);
    void cancel_device_login();
    void logout();

    bool ensure_valid_access_token(const std::string& proxy_mode,
                                   std::string& out_access_token,
                                   std::string& out_account_id,
                                   std::string& out_err,
                                   bool force_refresh = false,
                                   const std::atomic<bool>* abort_req = nullptr);

    // Mints a short-lived OpenAI Realtime ephemeral key (ek_...) using the user's
    // ChatGPT Plus/Pro OAuth token so the station can run the native speech-to-speech
    // OpenAI Realtime voice model directly over Smart DNS or direct route.
    // Strict probes use the current login once and leave normal availability untouched.
    // If effective_model is empty on strict success, the server omitted the model:
    // connect with requested_model and verify the actual model on the socket.
    bool mint_realtime_ephemeral_key(const std::string& requested_model,
                                     const std::string& voice,
                                     const std::string& proxy_mode,
                                     std::string& out_key,
                                     std::string& out_effective_model,
                                     std::vector<std::string>& out_connect_hosts,
                                     std::string& out_err,
                                     const std::atomic<bool>* abort_req = nullptr,
                                     bool strict_model = false);
    void mark_realtime_unavailable(const std::string& reason);
    void reset_realtime_availability();
    std::vector<std::string> candidate_connect_hosts(const std::string& proxy_mode,
                                                     const std::string& target_host,
                                                     const std::atomic<bool>* abort_req = nullptr);

    bool transcribe_16k_pcm(const std::vector<int16_t>& pcm,
                            const std::string& proxy_mode,
                            std::string& out_text,
                            std::string& out_err,
                            const std::atomic<bool>* abort_req = nullptr);

    bool run_voice_turn(const std::string& model,
                        const std::string& proxy_mode,
                        const std::string& instructions,
                        const std::vector<ContextTurn>& history,
                        const std::string& user_text,
                        const json::Value& tools,
                        const ToolExecutor& execute_tool,
                        const PartialTextCb& on_partial,
                        std::string& out_answer,
                        std::string& out_err,
                        const std::atomic<bool>* abort_req = nullptr);

private:
    struct TokenState {
        std::string access_token;
        std::string refresh_token;
        std::string id_token;
        std::string account_id;
        std::string email;
        std::string plan_type;
        int64_t expires_at = 0;
    };

    struct CachedHostIp {
        std::string ip;
        int64_t until = 0;
    };

    void load_locked();
    bool save_locked() const;
    void stop_poll_thread_locked();
    void poll_loop(std::string device_auth_id, std::string user_code,
                   int interval_sec, int64_t deadline_epoch, std::string proxy_mode,
                   uint64_t expected_epoch);
    bool perform_post(const std::string& url,
                      const std::string& target_host,
                      const std::string& proxy_mode,
                      const std::string& content_type,
                      const std::string& body,
                      const std::string& bearer,
                      const std::string& account_id,
                      bool sse_accept,
                      int timeout_ms,
                      size_t max_body_bytes,
                      const std::atomic<bool>* abort_req,
                      int& out_status,
                      std::string& out_body,
                      std::string& out_err,
                      bool single_attempt = false);
    bool perform_get(const std::string& url,
                     const std::string& target_host,
                     const std::string& proxy_mode,
                     const std::string& bearer,
                     const std::string& account_id,
                     int timeout_ms,
                     size_t max_body_bytes,
                     const std::atomic<bool>* abort_req,
                     int& out_status,
                     std::string& out_body,
                     std::string& out_err);
    std::vector<std::string> fetch_available_models(const std::string& proxy_mode,
                                                    const std::atomic<bool>* abort_req);
    void remember_good_proxy(const std::string& target_host, const std::string& ip);
    bool apply_token_response(const json::Value& tok_json, uint64_t expected_epoch, std::string& out_err);

    mutable std::mutex mu_;
    std::mutex refresh_mu_;
    std::mutex poll_lifecycle_mu_;
    std::string token_path_ = kDefaultTokenPath;
    TokenState tokens_;
    uint64_t auth_epoch_ = 0;

    // Device login state (protected by mu_; poll_thread_ lifecycle protected by poll_lifecycle_mu_)
    bool poll_pending_ = false;
    std::string poll_user_code_;
    std::string poll_error_;
    int64_t poll_expires_at_ = 0;
    std::atomic<bool> poll_cancel_{false};
    std::atomic<bool> stopping_{false};
    std::mutex poll_cv_mu_;
    std::condition_variable poll_cv_;
    std::thread poll_thread_;

    // Cached Smart DNS proxy IP keyed by target_host (protected by proxy_mu_)
    mutable std::mutex proxy_mu_;
    std::unordered_map<std::string, CachedHostIp> last_good_proxy_by_host_;
    std::unordered_map<std::string, CachedHostIp> doh_cache_by_host_;

    // Realtime ephemeral-key availability state & learned working Codex model (protected by mu_)
    std::string realtime_state_ = "unknown"; // unknown | ready | fallback
    std::string realtime_hint_;
    int64_t realtime_unavail_until_ = 0;
    std::string learned_codex_model_;
    std::vector<std::string> cached_catalog_models_;
    int64_t cached_catalog_until_ = 0;
};

} // namespace chatgpt_oauth
} // namespace openstation
