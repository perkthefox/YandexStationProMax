#pragma once

#include "config.hpp"
#include "hw/midi_leds.hpp"
#include "hw/native_clock_handoff.hpp"
#include "hw/matrix_guard.hpp"
#include "hw/screen_animation_policy.hpp"
#include "hw/stock_volume_animation.hpp"
#include "utils/json_min.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace openstation {

enum class VoiceVisualState {
    Idle,
    Listening,
    Thinking,
    Speaking
};

struct Rgb {
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
};

class FramebufferHw {
public:
    FramebufferHw() = default;
    ~FramebufferHw();

    void start(const LedRingConfig& ring_cfg, const LedScreenConfig& screen_cfg);
    void stop();

    void update_config(const LedRingConfig& ring_cfg, const LedScreenConfig& screen_cfg);
    std::atomic<int> night_light_limit{100};
    void set_spectrum(const std::array<float, 24>& bands);
    void set_voice_state(VoiceVisualState st);
    void set_mic_muted(bool muted);
    void set_music_playing(bool playing);
    void set_hdmi_output(bool active);
    void set_music_track_title(const std::string& title);
    void set_ota_progress(bool active, int percent);
    void set_timer_countdown(int remaining_sec);
    void set_sleep_mode(bool asleep);
    bool is_sleep_mode() const { return sleep_mode_.load(); }
    void set_new_year_mode(bool active, int duration_ms = 0);
    bool is_new_year_mode() const;
    void trigger_volume_osd(int percent);
    void yield_native_volume(int percent);
    void native_alarm_changed();
    void set_stock_volume_osd(bool enabled, int current_percent);
    void update_volume_osd_if_active(int percent);
    void trigger_flash(uint8_t r, uint8_t g, uint8_t b, int duration_ms = 600);
    // Returns the effective duration: a scrolling text is never shown shorter than one full pass.
    int trigger_screen_text(const std::string& text, uint8_t r = 0, uint8_t g = 212, uint8_t b = 255, int duration_ms = 3500);
    void trigger_music_track_banner(const std::string& title, uint8_t r = 110, uint8_t g = 231, uint8_t b = 255);
    static int measure_text_pixel_width(const std::string& text);
    static int compute_full_scroll_duration_ms(const std::string& text, double px_per_sec = 18.0, int screen_w = 25);
    void trigger_weather(int temp_c, const std::string& cond_code, int duration_ms = 12000);
    void trigger_bluetooth_visual(const std::string& bt_state, int duration_ms = 6500);
    void trigger_startup_show(int duration_ms = 5500);
    void trigger_task_icon(const std::string& icon_id,
                           uint8_t r = 0,
                           uint8_t g = 220,
                           uint8_t b = 255,
                           int duration_ms = 5500,
                           const std::string& custom_pixels = "");
    void force_recover_screen();
    // Calibration helper: idx >= 0 highlights a single physical LED (before ring_offset)
    // and idx == -2 runs RGB byte-order test ([0..7]=R, [8..15]=G, [16..23]=B).
    void trigger_calibration(int cal_mode, int duration_ms = 4000);

    // Host API v3: high-level LED scenes (drawn by the framebuffer worker, thread-safe).
    bool led_animation(const std::string& kind, int duration_ms);
    bool led_indicator(const std::string& kind); // "" clears the persistent indicator
    // Face drawn by the face rig in dialogs and the "face" screen mode (persona faces):
    // classic|humanoid|cyber_demon|symbiote|cat|robot|kawaii; "" = the stock face.
    bool set_face_style(const std::string& style);
    bool set_persona_ring_color(const std::string& hex_color);
    std::string persona_ring_color() const {
        std::lock_guard<std::mutex> lk(mu_);
        return persona_ring_color_;
    }
    std::string persona_face() const {
        std::lock_guard<std::mutex> lk(mu_);
        return face_style_.empty() ? "classic" : face_style_;
    }
    json::Value led_state_json();

    bool ring_present() const { return fb4_present_.load(); }
    bool light_sensor_valid() const { return lux_valid_.load(); }
    double current_lux() const { return last_lux_.load(); }
    int effective_brightness() const { return eff_brightness_.load(); }
    bool screen_present() const { return fb5_present_.load(); }
    // Published by the renderer. The owner may take a tick to match the
    // requested scene, so never infer intent from nativeClockActive.
    bool wants_native_clock() const { return wants_native_clock_.load(); }
    bool has_local_visualizer() const { return local_visualizer_.load(); }
    int screen_recoveries() const { return fb5_recoveries_.load(); }
    bool needs_spectrum() const { return needs_spectrum_.load(std::memory_order_relaxed); }

    json::Value get_status_json();

private:
    struct FbDevice {
        int fd = -1;
        std::string dev_path;
        std::string bl_path;
        uint32_t xres = 0;
        uint32_t yres = 0;
        uint32_t bpp = 0;
        uint32_t line_length = 0;
        uint32_t red_off = 0;
        uint32_t green_off = 8;
        uint32_t blue_off = 16;
        uint32_t grayscale = 0;
        bool pan_supported = false;
        bool mapped_matrix_supported = false;
        bool has_prev = false;
        std::vector<uint8_t> buf;
        std::vector<uint8_t> prev_buf;
    };

    void worker_loop();
    bool open_fb_by_name(const char* preferred_name, const char* fallback_dev, FbDevice& out);
    void close_fb(FbDevice& dev);
    void flush_fb(FbDevice& dev, bool verify_cache = false);
    bool write_backlight(const std::string& bl_path, int value, int max_val);
    void poll_sensors();
    void update_needs_spectrum_locked();

    void render_ring(double t_sec, const LedRingConfig& cfg);
    void render_screen(double t_sec, const LedScreenConfig& cfg);
    void render_midi_leds(double t_sec, const LedRingConfig& cfg, const LedScreenConfig& scfg);
    void set_pixel(FbDevice& dev, uint32_t x, uint32_t y, uint8_t r, uint8_t g, uint8_t b);

    std::atomic<bool> running_{false};
    std::thread worker_;

    // Output lock precedes mu_. Only the render worker and the Max wheel
    // handoff take it. Spectrum/audio callbacks never wait for display I/O.
    std::mutex output_mu_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    uint64_t wake_seq_ = 0;
    std::atomic<bool> needs_spectrum_{false};
    LedRingConfig ring_cfg_;
    LedScreenConfig screen_cfg_;
    std::array<float, 24> spectrum_{};
    std::chrono::steady_clock::time_point last_spectrum_tp_{};
    std::array<Rgb, 24> ring_pixels_{};
    VoiceVisualState voice_state_ = VoiceVisualState::Idle;
    std::chrono::steady_clock::time_point voice_state_start_{};
    bool mic_muted_ = false;
    bool ota_active_ = false;
    int ota_percent_ = 0;
    float ota_display_percent_ = 0.0f;

    std::chrono::steady_clock::time_point osd_until_{};
    NativeDisplayHandoff native_display_; // guarded by mu_
    int osd_volume_pct_ = 0;
    bool stock_volume_osd_ = false;
    StockVolumeAnimations stock_volume_animations_;
    float osd_display_pct_ = 0.0f;
    bool has_osd_display_ = false;
    std::chrono::steady_clock::time_point flash_until_{};
    Rgb flash_color_{};
    std::chrono::steady_clock::time_point cal_until_{};
    int cal_mode_ = -1;
    std::chrono::steady_clock::time_point scr_text_until_{};
    std::string scr_override_text_;
    Rgb scr_override_color_{0, 212, 255};
    std::chrono::steady_clock::time_point scr_override_start_{};
    bool scr_override_one_shot_ = false;
    double scr_override_speed_ = 22.0;

    bool music_playing_ = false;
    std::atomic<bool> hdmi_output_{false};
    std::string music_track_title_;
    std::chrono::steady_clock::time_point track_scroll_start_tp_{};
    std::chrono::steady_clock::time_point last_music_banner_tp_{};
    std::chrono::steady_clock::time_point last_nonzero_spec_tp_{};
    std::chrono::steady_clock::time_point music_stop_grace_until_{};
    std::chrono::steady_clock::time_point weather_until_{};
    std::chrono::steady_clock::time_point weather_start_{};
    int weather_temp_c_ = 0;
    std::string weather_cond_ = "clear";

    std::chrono::steady_clock::time_point bt_until_{};
    std::chrono::steady_clock::time_point bt_start_{};
    std::string bt_visual_state_;

    std::chrono::steady_clock::time_point startup_until_{};
    std::chrono::steady_clock::time_point startup_start_{};
    std::chrono::steady_clock::time_point task_icon_until_{};
    std::chrono::steady_clock::time_point task_icon_start_{};
    std::string task_icon_id_;
    Rgb task_icon_col_{0, 224, 255};
    std::string task_icon_custom_;
    // Host API v3 alert scenes: transient animation + persistent indicator (worker-thread read).
    std::string led_scene_kind_;
    std::chrono::steady_clock::time_point led_scene_until_{};
    std::string led_indicator_kind_;
    bool new_year_active_ = false;
    std::chrono::steady_clock::time_point new_year_start_{};
    std::chrono::steady_clock::time_point new_year_until_{};
    std::atomic<bool> force_recover_requested_{false};
    std::atomic<int> fb5_recoveries_{0};
    std::chrono::steady_clock::time_point last_fb5_ok_tp_{};
    bool fb5_expected_ = false;

    // Front 25x16 smooth transition + particle/trail canvas state (worker thread owned)
    struct LedParticle {
        float x = 12.0f;
        float y = 7.5f;
        float vx = 0.0f;
        float vy = 0.0f;
        float hue = 195.0f;
        float life = 0.0f;
        float max_life = 1.0f;
    };
    struct FloatRgb {
        float r = 0.0f;
        float g = 0.0f;
        float b = 0.0f;
    };
    std::string last_scene_key_;
    std::chrono::steady_clock::time_point scene_started_at_{};  // when the current scene began
    std::chrono::steady_clock::time_point scene_trans_start_{};
    double scene_trans_dur_sec_ = 0.45;
    std::vector<FloatRgb> scr_prev_frame_;
    std::vector<FloatRgb> scr_curr_frame_;
    std::vector<FloatRgb> scr_trail_buf_;
    std::vector<LedParticle> scr_particles_;
    float prev_bass_energy_ = 0.0f;
    double last_screen_render_t_ = 0.0;
    std::array<float, 24> smoothed_spec_{};
    std::array<float, 24> binary_bit_glow_{};
    std::array<float, 32> vis_peak_y_{};
    double vis_last_beat_t_ = -10.0;
    float vis_beat_ring_r_ = -1.0f;
    FaceRigState face_rig_{};
    std::string face_style_;           // guarded by mu_
    std::string persona_ring_color_;   // guarded by mu_ (#RRGGBB override from active AI persona)
    int last_face_style_drawn_ = -1;   // worker thread only: style of the last face frame
    // Ring crossfade (worker thread only): the ring never jumps between what it shows.
    std::array<Rgb, 24> ring_prev_{};
    std::array<Rgb, 24> ring_last_out_{};
    std::string ring_last_key_;
    std::chrono::steady_clock::time_point ring_trans_start_{};
    double ring_trans_dur_ = 0.0;
    SnakeArenaState snake_arena_{};
    double scroll_px_f_ = 0.0;
    // Eased front-screen backlight (worker thread owned): target vs. value actually written.
    float scr_bl_smooth_ = -1.0f;
    int scr_bl_target_ = -1;
    // Clock minute flip: snapshot of the clock frame before the minute changed + flip start time.
    int clock_last_minute_key_ = -1;
    double clock_flip_start_t_ = -10.0;
    std::vector<FloatRgb> clock_prev_target_;
    std::vector<FloatRgb> clock_flip_from_;
    NativeClockHandoff native_clock_;
    LocalMatrixCache local_matrix_cache_;
    MatrixGuard matrix_guard_{AudioConfig::alarm_output};
    void* matrix_readback_ = nullptr; // worker-owned, released before closing the panel
    bool map_attempted_ = false;
    uint64_t flushed_repairs_ = 0;
    std::atomic<bool> native_clock_active_{false};
    std::atomic<bool> wants_native_clock_{false}, local_visualizer_{false};
    std::atomic<uint64_t> screen_frame_writes_{0}, screen_cache_reads_{0}, screen_cache_repairs_{0};
    std::chrono::steady_clock::time_point screen_bl_retry_after_{};

    FbDevice fb4_;
    FbDevice fb5_;
    bool midi_mode_ = false;
    hw::MidiLedBackend midi_leds_;
    int fb4_max_bl_ = 255;
    int fb5_max_bl_ = 255;
    int last_fb4_bl_ = -1;
    int last_fb5_bl_ = -1;

    std::atomic<bool> lux_valid_{false};
    std::atomic<double> last_lux_{10.0};
    std::atomic<double> soc_temp_c_{0.0};
    std::atomic<int> eff_brightness_{160};
    std::atomic<bool> fb4_present_{false};
    std::atomic<bool> fb5_present_{false};
    std::atomic<bool> sleep_mode_{false};
    std::atomic<int> timer_remaining_sec_{-1};
};

} // namespace openstation
