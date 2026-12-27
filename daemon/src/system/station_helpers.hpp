#pragma once

#include "utils/json_min.hpp"

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace openstation {

extern std::atomic<bool> g_stop;

void on_signal(int);

bool is_udp_port_bound(int port);
bool send_udp_json(int port, const std::string& payload);
bool spawn_detached(const std::vector<std::string>& args);
// Starts (once) a detached shell loop that relaunches openstationd after a crash.
bool ensure_daemon_watchdog();
bool ensure_launcher_service_udp(int port = 8086);

struct MusicPlaybackState {
    bool playing = false;
    bool paused = false;
    bool buffering = false;
    bool ducked = false;
    std::string source = "idle";
    std::string source_label = "Яндекс Музыка";
    std::string wave_mood = "any";
    std::string quality = "normal";
    std::string codec_label;
    std::string track_id;
    std::string title;
    std::string artist;
    std::string album;
    std::string cover_url;
    int64_t duration_ms = 0;
    int64_t position_ms = 0;
    bool liked = false;
    bool shuffle = false;
    bool has_auth = false;
    std::string user_login;
    bool has_plus = false;
    std::string permalink_url;
    std::string stream_url;
    std::string error;
    uint64_t seq = 0;
    uint64_t remote_seq = 0;
    std::string remote_source;
    int64_t updated_ms = 0;

    json::Value to_json() const;
    void update_from_json(const json::Value& v, int64_t now_ms);
};

bool write_cec_hex(const std::string& bytes_hex);
bool is_valid_output_route(const std::string& r);
bool is_valid_ring_mode(const std::string& m);
bool is_valid_screen_mode(const std::string& m);
bool contains_case_insensitive(const std::string& hay, const std::string& needle);
bool is_valid_package_name(const std::string& pkg);
bool file_exists_plain(const char* path);
bool write_text_file_atomic(const char* path, const std::string& content);
bool schedule_daemon_restart(int delay_ms);

std::string normalize_cec_action(const std::string& raw);
void exec_hdmi_cec_action(const std::string& raw_act);

std::string get_query_param(const std::string& query, const std::string& key);
bool is_valid_eq_preset(const std::string& p);
bool is_valid_clock_style(const std::string& s);
bool is_valid_visualizer_style(const std::string& s);
std::string url_decode_str(const std::string& s);
std::string normalize_voice_name(const std::string& raw, const std::string& current_voice);
size_t find_nearest_eq_band(int freq_hz);
void parse_hex_rgb(const std::string& hex, uint8_t& r, uint8_t& g, uint8_t& b);
void dispatch_remote_text(const std::string& txt);
std::string read_first_line(const char* path);

struct ShellResult {
    int exit_code = -1;
    bool timed_out = false;
    std::string output;
};

struct ApkInstallOutcome {
    bool ok = false;
    bool timed_out = false;
    std::string output;
};

ShellResult run_argv_with_timeout(const std::vector<std::string>& args, int timeout_sec, size_t max_bytes = 8192, int stdin_fd = -1);
ShellResult run_shell_with_timeout(const std::string& command, int timeout_sec, size_t max_bytes = 8192);
std::string run_cmd_capture(const char* cmd);
ApkInstallOutcome install_apk_file(const std::string& apk_path, const std::string& expected_pkg = {}, int timeout_sec = 210);
bool ensure_openstation_ime_active(bool force_select = false, int wait_reg_sec = 8);
void reconcile_yaos_keyboard();
bool ensure_openstation_voice_recognizer_active();
json::Value get_openstation_ime_status_json();
void grant_post_install_app_permissions(const std::string& pkg_name, bool launch_home_if_launcher = false);
// Grants every runtime permission and special app-op an installed app requests (Market installs).
void grant_all_requested_app_permissions(const std::string& pkg_name);

std::string trim_ws_copy(const std::string& s);
bool is_valid_dns_host(const std::string& host);

json::Value probe_gemini_live_json(const std::string& api_key_in,
                                   const std::string& model_in,
                                   const std::string& proxy_host_in);

struct TvScreenCapture {
    bool ok = false;
    bool awake = true;
    int width = 0;
    int height = 0;
    std::string foreground_app;
    std::string focused_window;
    std::string media_summary;
    std::string jpeg_base64;
    size_t jpeg_bytes = 0;
    std::string error;
};

// Lightweight current foreground window / app description for assistant context.
std::string get_tv_foreground_summary();
std::string get_tv_media_summary();

// Captures the TV HDMI screen via `/system/bin/screencap`, downscales to <= max_width,
// encodes baseline JPEG (~40 KB) + base64, and collects active window & media metadata.
TvScreenCapture capture_tv_screen_for_assistant(int max_width = 640);

// Cloud speech-to-text via Gemini generateContent (WAV inlineData), replacing local Vosk ASR.
bool gemini_transcribe_16k_pcm(const std::vector<int16_t>& pcm,
                               const std::string& api_key,
                               const std::string& proxy_host,
                               std::string& out_text,
                               std::string& out_err);

} // namespace openstation
