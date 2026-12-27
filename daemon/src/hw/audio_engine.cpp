#include "hw/audio_engine.hpp"
#include "hw/wake_feedback.hpp"
#include "hw/voice_speaker.hpp"
#include "hw/alsa_card_discovery.hpp"
#include "hw/loopback_channels.hpp"
#include "hw/playback_gap_policy.hpp"
#include "hw/voice_gain_policy.hpp"
#include "hw/stock_vqe.hpp"
#include "utils/logger.hpp"

#if defined(__ANDROID__)
#include <aaudio/AAudio.h>
#else
#include "platform/aaudio_compat.hpp"
#endif
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <sound/asound.h>
#include <sys/ioctl.h>
#if defined(__ANDROID__)
#include <sys/system_properties.h>
#endif
#include <unistd.h>

namespace openstation {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr int kVqeRetrySeconds = 30;
// VQE capture path: AGC gain ceiling while the speaker is playing (and for this long after the
// last written frame). The idle gain on this path is ~1.35; the speech gain would be 2.75..3.5.
constexpr float kVqePlaybackGainCap = 1.7f;
constexpr int64_t kPlaybackCapTailMs = 300;

bool is_android_boot_completed() {
#if defined(__ANDROID__)
    char buf[PROP_VALUE_MAX] {};
    return __system_property_get("sys.boot_completed", buf) > 0 && std::strcmp(buf, "1") == 0;
#else
    return true;
#endif
}

bool check_pcm_card_present(std::string* out_cards_summary = nullptr, int* out_card_idx = nullptr) {
    const auto probe = hw::probe_live_asound();
    if (out_cards_summary) *out_cards_summary = probe.cards_summary;
    if (out_card_idx) *out_card_idx = probe.hw_card_index();
    return hw::hw_pcm_capture_or_playback_node_exists(probe);
}

std::string find_alsa_capture_holder(int hw_card_index, int64_t self_pid) {
    auto describe_pid = [](int64_t pid) -> std::string {
        const std::string base = "/proc/" + std::to_string(pid);
        return format_proc_holder_label(
            hw::read_text_bounded((base + "/comm").c_str(), 128),
            hw::read_text_bounded((base + "/cmdline").c_str(), 512),
            pid);
    };

    if (hw_card_index >= 0) {
        const std::string card_dir = "/proc/asound/card" + std::to_string(hw_card_index);
        if (DIR* d = ::opendir(card_dir.c_str())) {
            while (struct dirent* ent = ::readdir(d)) {
                const char* n = ent->d_name;
                if (std::strncmp(n, "pcm", 3) != 0) continue;
                const size_t len = std::strlen(n);
                if (len < 5 || n[len - 1] != 'c') continue;
                const std::string sub_path = card_dir + "/" + n + "/sub0/status";
                const int64_t owner = parse_proc_asound_owner_pid(hw::read_text_bounded(sub_path.c_str(), 1024));
                if (owner > 0 && owner != self_pid) {
                    ::closedir(d);
                    return describe_pid(owner);
                }
            }
            ::closedir(d);
        }
    }

    if (DIR* proc = ::opendir("/proc")) {
        while (struct dirent* pent = ::readdir(proc)) {
            if (!std::isdigit(static_cast<unsigned char>(pent->d_name[0]))) continue;
            bool all_digits = true;
            for (const char* p = pent->d_name; *p; ++p) {
                if (!std::isdigit(static_cast<unsigned char>(*p))) {
                    all_digits = false;
                    break;
                }
            }
            if (!all_digits) continue;
            const int64_t pid = std::atoll(pent->d_name);
            if (pid <= 0 || pid == self_pid) continue;
            const std::string fd_dir = std::string("/proc/") + pent->d_name + "/fd";
            DIR* fds = ::opendir(fd_dir.c_str());
            if (!fds) continue;
            while (struct dirent* fent = ::readdir(fds)) {
                if (fent->d_name[0] == '.') continue;
                char target[256] {};
                const ssize_t r = ::readlink((fd_dir + "/" + fent->d_name).c_str(), target, sizeof(target) - 1);
                if (r > 0) {
                    target[r] = '\0';
                    if (is_pcm_capture_dev_path(target, hw_card_index)) {
                        ::closedir(fds);
                        ::closedir(proc);
                        return describe_pid(pid);
                    }
                }
            }
            ::closedir(fds);
        }
        ::closedir(proc);
    }
    return "";
}

int64_t steady_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// Dynamic libaaudio.so symbols (Android 8/9+ native API)
struct AAudioApi {
    void* handle = nullptr;
    aaudio_result_t (*createStreamBuilder)(AAudioStreamBuilder**) = nullptr;
    aaudio_result_t (*builder_delete)(AAudioStreamBuilder*) = nullptr;
    void (*builder_setDeviceId)(AAudioStreamBuilder*, int32_t) = nullptr;
    void (*builder_setContentType)(AAudioStreamBuilder*, int32_t) = nullptr;
    int32_t (*stream_getDeviceId)(AAudioStream*) = nullptr;
    void (*builder_setDirection)(AAudioStreamBuilder*, aaudio_direction_t) = nullptr;
    void (*builder_setSampleRate)(AAudioStreamBuilder*, int32_t) = nullptr;
    void (*builder_setChannelCount)(AAudioStreamBuilder*, int32_t) = nullptr;
    void (*builder_setFormat)(AAudioStreamBuilder*, aaudio_format_t) = nullptr;
    void (*builder_setSharingMode)(AAudioStreamBuilder*, aaudio_sharing_mode_t) = nullptr;
    void (*builder_setPerformanceMode)(AAudioStreamBuilder*, aaudio_performance_mode_t) = nullptr;
    void (*builder_setInputPreset)(AAudioStreamBuilder*, aaudio_input_preset_t) = nullptr;
    aaudio_result_t (*builder_openStream)(AAudioStreamBuilder*, AAudioStream**) = nullptr;
    aaudio_result_t (*stream_close)(AAudioStream*) = nullptr;
    aaudio_result_t (*stream_requestStart)(AAudioStream*) = nullptr;
    aaudio_result_t (*stream_requestStop)(AAudioStream*) = nullptr;
    aaudio_result_t (*stream_read)(AAudioStream*, void*, int32_t, int64_t) = nullptr;
    aaudio_result_t (*stream_write)(AAudioStream*, const void*, int32_t, int64_t) = nullptr;
    int32_t (*stream_getSampleRate)(AAudioStream*) = nullptr;
    int32_t (*stream_getChannelCount)(AAudioStream*) = nullptr;
    aaudio_format_t (*stream_getFormat)(AAudioStream*) = nullptr;
    int64_t (*stream_getFramesRead)(AAudioStream*) = nullptr;
    const char* (*convertResultToText)(aaudio_result_t) = nullptr;

    bool load() {
        if (handle) return true;
        handle = dlopen("libaaudio.so", RTLD_NOW);
        if (!handle) {
            LOGE("AudioEngine", "dlopen(libaaudio.so) failed: %s", dlerror());
            return false;
        }
        auto load_sym = [&](auto& fn, const char* name, bool required = true) -> bool {
            fn = reinterpret_cast<std::decay_t<decltype(fn)>>(dlsym(handle, name));
            if (required && !fn) {
                LOGE("AudioEngine", "Missing symbol %s in libaaudio.so", name);
                return false;
            }
            return true;
        };
        bool ok =
            load_sym(createStreamBuilder, "AAudio_createStreamBuilder") &&
            load_sym(builder_delete, "AAudioStreamBuilder_delete") &&
            load_sym(builder_setDirection, "AAudioStreamBuilder_setDirection") &&
            load_sym(builder_setSampleRate, "AAudioStreamBuilder_setSampleRate") &&
            load_sym(builder_setChannelCount, "AAudioStreamBuilder_setChannelCount") &&
            load_sym(builder_setFormat, "AAudioStreamBuilder_setFormat") &&
            load_sym(builder_setSharingMode, "AAudioStreamBuilder_setSharingMode") &&
            load_sym(builder_setPerformanceMode, "AAudioStreamBuilder_setPerformanceMode") &&
            load_sym(builder_openStream, "AAudioStreamBuilder_openStream") &&
            load_sym(stream_close, "AAudioStream_close") &&
            load_sym(stream_requestStart, "AAudioStream_requestStart") &&
            load_sym(stream_requestStop, "AAudioStream_requestStop") &&
            load_sym(stream_read, "AAudioStream_read") &&
            load_sym(stream_write, "AAudioStream_write") &&
            load_sym(stream_getSampleRate, "AAudioStream_getSampleRate") &&
            load_sym(stream_getChannelCount, "AAudioStream_getChannelCount") &&
            load_sym(stream_getFormat, "AAudioStream_getFormat");
        load_sym(builder_setDeviceId, "AAudioStreamBuilder_setDeviceId", false);
        load_sym(builder_setContentType, "AAudioStreamBuilder_setContentType", false);
        load_sym(stream_getDeviceId, "AAudioStream_getDeviceId", false);
        load_sym(builder_setInputPreset, "AAudioStreamBuilder_setInputPreset", false);
        load_sym(convertResultToText, "AAudio_convertResultToText", false);
        load_sym(stream_getFramesRead, "AAudioStream_getFramesRead", false);
        return ok;
    }

    const char* err_str(aaudio_result_t r) const {
        return convertResultToText ? convertResultToText(r) : "AAudioError";
    }
};

AAudioApi g_aa;

std::string format_aaudio_fail(const char* stage, aaudio_result_t r) {
    char buf[160];
    const char* s = (g_aa.convertResultToText) ? g_aa.err_str(r) : "AAudioError";
    snprintf(buf, sizeof(buf), "%s=%d (%s)", stage ? stage : "aaudio", static_cast<int>(r), s ? s : "?");
    return std::string(buf);
}

AAudioStream* open_aaudio_input(int req_ch, int req_rate, int32_t preset, std::string* out_err = nullptr) {
    if (!g_aa.handle) {
        if (out_err) *out_err = "libaaudio.so not loaded";
        return nullptr;
    }
    if (preset >= 0 && !g_aa.builder_setInputPreset) {
        if (out_err) *out_err = "setInputPreset unsupported";
        return nullptr;
    }
    AAudioStreamBuilder* b = nullptr;
    aaudio_result_t cb_r = g_aa.createStreamBuilder(&b);
    if (cb_r != AAUDIO_OK || !b) {
        if (out_err) *out_err = format_aaudio_fail("createBuilder", cb_r);
        return nullptr;
    }
    g_aa.builder_setDirection(b, AAUDIO_DIRECTION_INPUT);
    g_aa.builder_setSampleRate(b, req_rate);
    g_aa.builder_setChannelCount(b, req_ch);
    g_aa.builder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    g_aa.builder_setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);
    g_aa.builder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_NONE);
    if (g_aa.builder_setInputPreset && preset >= 0) {
        g_aa.builder_setInputPreset(b, preset);
    }
    AAudioStream* s = nullptr;
    aaudio_result_t r = g_aa.builder_openStream(b, &s);
    g_aa.builder_delete(b);
    if (r != AAUDIO_OK || !s) {
        if (out_err) *out_err = format_aaudio_fail("openStream", r);
        return nullptr;
    }
    aaudio_format_t actual_fmt = g_aa.stream_getFormat(s);
    if (actual_fmt != AAUDIO_FORMAT_PCM_I16) {
        if (out_err) *out_err = "unexpected format=" + std::to_string(static_cast<int>(actual_fmt));
        g_aa.stream_close(s);
        return nullptr;
    }
    return s;
}

// Compute 24 log-spaced Goertzel magnitude bands (60 Hz .. 7500 Hz on 16k PCM)
std::array<float, 24> compute_spectrum_16k(const int16_t* samples, size_t count) {
    static const float coeffs[24] = {
        2.0f * std::cos(static_cast<float>(2.0 * kPi * 65.0 / 16000.0)),
        2.0f * std::cos(static_cast<float>(2.0 * kPi * 85.0 / 16000.0)),
        2.0f * std::cos(static_cast<float>(2.0 * kPi * 110.0 / 16000.0)),
        2.0f * std::cos(static_cast<float>(2.0 * kPi * 140.0 / 16000.0)),
        2.0f * std::cos(static_cast<float>(2.0 * kPi * 180.0 / 16000.0)),
        2.0f * std::cos(static_cast<float>(2.0 * kPi * 230.0 / 16000.0)),
        2.0f * std::cos(static_cast<float>(2.0 * kPi * 290.0 / 16000.0)),
        2.0f * std::cos(static_cast<float>(2.0 * kPi * 370.0 / 16000.0)),
        2.0f * std::cos(static_cast<float>(2.0 * kPi * 470.0 / 16000.0)),
        2.0f * std::cos(static_cast<float>(2.0 * kPi * 600.0 / 16000.0)),
        2.0f * std::cos(static_cast<float>(2.0 * kPi * 760.0 / 16000.0)),
        2.0f * std::cos(static_cast<float>(2.0 * kPi * 960.0 / 16000.0)),
        2.0f * std::cos(static_cast<float>(2.0 * kPi * 1200.0 / 16000.0)),
        2.0f * std::cos(static_cast<float>(2.0 * kPi * 1500.0 / 16000.0)),
        2.0f * std::cos(static_cast<float>(2.0 * kPi * 1900.0 / 16000.0)),
        2.0f * std::cos(static_cast<float>(2.0 * kPi * 2400.0 / 16000.0)),
        2.0f * std::cos(static_cast<float>(2.0 * kPi * 3000.0 / 16000.0)),
        2.0f * std::cos(static_cast<float>(2.0 * kPi * 3600.0 / 16000.0)),
        2.0f * std::cos(static_cast<float>(2.0 * kPi * 4200.0 / 16000.0)),
        2.0f * std::cos(static_cast<float>(2.0 * kPi * 4900.0 / 16000.0)),
        2.0f * std::cos(static_cast<float>(2.0 * kPi * 5600.0 / 16000.0)),
        2.0f * std::cos(static_cast<float>(2.0 * kPi * 6300.0 / 16000.0)),
        2.0f * std::cos(static_cast<float>(2.0 * kPi * 7000.0 / 16000.0)),
        2.0f * std::cos(static_cast<float>(2.0 * kPi * 7600.0 / 16000.0)),
    };
    std::array<float, 24> bands{};
    if (!samples || count < 64) return bands;

    for (size_t b = 0; b < 24; ++b) {
        const float coeff = coeffs[b];
        float s0 = 0.0f, s1 = 0.0f, s2 = 0.0f;
        for (size_t i = 0; i < count; ++i) {
            float x = samples[i] * (1.0f / 32768.0f);
            s0 = x + coeff * s1 - s2;
            s2 = s1;
            s1 = s0;
        }
        float power = s1 * s1 + s2 * s2 - coeff * s1 * s2;
        float mag = std::sqrt(std::max(0.0f, power)) / static_cast<float>(count);
        // Log-compress for pleasing LED response
        float scaled = std::clamp(std::log1p(mag * 45.0f) / 2.8f, 0.0f, 1.0f);
        bands[b] = scaled;
    }
    return bands;
}

void decimate_to_16k(const float* in, size_t frames, int sample_rate,
                     double& resamp_phase,
                     SpeechDecimator& decimator,
                     HalfbandDecimator* hb96,
                     std::vector<float>& out16) {
    out16.clear();
    if (!in || frames == 0 || sample_rate <= 0) return;

    if (sample_rate == 16000) {
        out16.assign(in, in + frames);
    } else if (sample_rate == 48000) {
        float y = 0.0f;
        for (size_t i = 0; i < frames; ++i)
            if (decimator.push(in[i], y)) out16.push_back(y);
    } else if (sample_rate == 96000 && hb96) {
        // Station Midi PDM array native rate: 96k -> 48k FIR half-band -> 16k SpeechDecimator.
        float y48 = 0.0f;
        float y16 = 0.0f;
        for (size_t i = 0; i < frames; ++i) {
            if (hb96->push(in[i], y48) && decimator.push(y48, y16)) out16.push_back(y16);
        }
    } else {
        const double ratio = static_cast<double>(sample_rate) / 16000.0;
        while (resamp_phase < static_cast<double>(frames)) {
            const size_t idx = static_cast<size_t>(resamp_phase);
            out16.push_back(in[idx]);
            resamp_phase += ratio;
        }
        resamp_phase -= static_cast<double>(frames);
    }
}

void write_le32(uint8_t* p, uint32_t v) {
    p[0] = v & 0xFF;
    p[1] = (v >> 8) & 0xFF;
    p[2] = (v >> 16) & 0xFF;
    p[3] = (v >> 24) & 0xFF;
}

void write_le16(uint8_t* p, uint16_t v) {
    p[0] = v & 0xFF;
    p[1] = (v >> 8) & 0xFF;
}

} // namespace

AudioEngine::~AudioEngine() {
    stop();
}

bool AudioEngine::start(const AudioConfig& cfg, Pcm16kCallback pcm_cb, SpectrumCallback spec_cb,
                        InputRetryAllowedCallback input_retry_allowed,
                        HalRecoverCallback hal_recover_cb) {
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        cfg_ = cfg;
    }
    mic_muted_.store(cfg.mic_muted);
    pcm_cb_ = std::move(pcm_cb);
    spec_cb_ = std::move(spec_cb);
    input_retry_allowed_ = std::move(input_retry_allowed);
    hal_recover_cb_ = std::move(hal_recover_cb);
    hal_recoveries_.store(0);
    const auto init_probe = hw::probe_live_asound();
    {
        std::lock_guard<std::mutex> lk(stat_mu_);
        capture_backend_ = "initializing";
        capture_error_.clear();
        capture_error_detail_.clear();
        playback_error_.clear();
        playback_error_detail_.clear();
        aaudio_capture_error_.clear();
        aaudio_playback_error_.clear();
        cards_summary_ = init_probe.cards_summary;
        hw_card_index_ = init_probe.hw_card_index();
        pcm_card_present_ = hw::hw_pcm_capture_or_playback_node_exists(init_probe);
    }
    wav_ring_.assign(kWavRingMax, 0);
    reset_capture_dsp();
    agc_gain_ = 1.0f;
    prev_applied_gain_ = 1.0f;
    agc_noise_floor_ = 55.0f;
    agc_hold_frames_ = 0;
    cap_warmup_frames_ = 24;
    clean_buf_.reserve(1024 * 16);
    f48_buf_.reserve(1024);
    f16_batch_buf_.reserve(400);
    ref48_buf_.reserve(1024);
    ref16_batch_buf_.reserve(400);
    mono_buf_.reserve(1024);
    combined_buf_.reserve(1040);
    out_batch_buf_.reserve(400);
    raw_batch_buf_.reserve(400);
    out16k_acc_.reserve(1024);
    raw16_acc_.reserve(1024);
    out16k_head_ = 0;

    bool ok = g_aa.load();
    aaudio_loaded_.store(ok);
    if (!ok) {
        LOGW("AudioEngine", "Failed to initialize libaaudio.so; falling back to direct ALSA I/O");
    }

    running_.store(true);
    cap_thread_ = std::thread(&AudioEngine::capture_loop, this);
    play_thread_ = std::thread(&AudioEngine::playback_loop, this);
    return true;
}

void AudioEngine::stop() {
    cancel_room_measurement();
    {
        // Under play_mu_ so playback_loop cannot miss the wakeup between its predicate check and wait.
        std::lock_guard<std::mutex> lk(play_mu_);
        running_.store(false);
    }
    play_cv_.notify_all();
    if (cap_thread_.joinable()) cap_thread_.join();
    if (play_thread_.joinable()) play_thread_.join();
    {
        std::lock_guard<std::mutex> wlk(prec_room_worker_mu_);
        if (prec_room_worker_.joinable()) prec_room_worker_.join();
    }
}

void AudioEngine::update_studio_dsp(const StudioDspConfig& cfg) {
    std::lock_guard<std::mutex> lk(studio_dsp_mu_);
    studio_dsp_cfg_ = cfg;
}

StudioDspTelemetry AudioEngine::get_studio_dsp_telemetry() const {
    std::lock_guard<std::mutex> lk(studio_dsp_mu_);
    return studio_dsp_tele_;
}

void AudioEngine::cancel_room_measurement() {
    room_.cancel();
    prec_room_play_done_.store(false);
    prec_room_play_done_ms_.store(0);
    prec_room_gen_.fetch_add(1);
    std::lock_guard<std::mutex> lk(prec_room_mu_);
    prec_room_samples_.clear();
    if (prec_room_state_ == "measuring" || prec_room_state_ == "analyzing") {
        prec_room_state_ = "cancelled";
    }
}

void AudioEngine::update_config(const AudioConfig& cfg) {
    bool reopen = false;
    bool measurement_changed = false;
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        measurement_changed = cfg_.output_route != cfg.output_route ||
                              cfg_.primary_mic_channel != cfg.primary_mic_channel;
        reopen = (cfg_.capture_mode != cfg.capture_mode) ||
                 (cfg_.pdm_gain != cfg.pdm_gain) ||
                 (cfg_.pdm_filter != cfg.pdm_filter);
        cfg_ = cfg;
    }
    if (mic_muted_.exchange(cfg.mic_muted) != cfg.mic_muted) mute_changed(cfg.mic_muted);
    if (reopen || measurement_changed) cancel_room_measurement();
    if (reopen) {
        reopen_capture_.store(true);
    }
}

void AudioEngine::mute_changed(bool muted) {
    reopen_capture_.store(true);
    if (!muted) return;
    cancel_room_measurement();
    std::lock_guard<std::mutex> lk(wav_mu_);
    wav_head_ = wav_filled_ = 0;
}

void AudioEngine::set_hardware_mic_muted(bool muted) {
    if (hardware_mute_.exchange(muted) != muted) mute_changed(muted);
}

void AudioEngine::set_mic_muted(bool muted) {
    if (mic_muted_.exchange(muted) != muted) mute_changed(muted);
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        cfg_.mic_muted = muted;
    }
}

void AudioEngine::set_capture_enabled(bool enabled) {
    bool prev = capture_enabled_.exchange(enabled);
    if (!enabled) cancel_room_measurement();
    if (prev != enabled) reopen_capture_.store(true);
}

void AudioEngine::request_capture_reopen(bool reset_recovery_backoff) {
    cancel_room_measurement();
    if (reset_recovery_backoff) {
        manual_recovery_requested_.store(true);
        hal_recovery_exhausted_.store(false);
        hal_recovery_gave_up_.store(false);
    }
    reopen_capture_.store(true);
}

void AudioEngine::set_ws_audio_sink(WsAudioCallback cb) {
    std::lock_guard<std::mutex> lk(ws_cb_mu_);
    ws_audio_cb_ = std::move(cb);
}

void AudioEngine::set_spectrum_needed_cb(SpectrumNeededCallback cb) {
    std::lock_guard<std::mutex> lk(spec_needed_mu_);
    spec_needed_cb_ = std::move(cb);
}

void AudioEngine::push_external_spectrum(const std::array<float, 24>& bands) {
    {
        std::lock_guard<std::mutex> lk(stat_mu_);
        ext_spectrum_ = bands;
        ext_spec_tp_ = std::chrono::steady_clock::now();
    }
    bool need = static_cast<bool>(spec_cb_);
    if (need) {
        std::lock_guard<std::mutex> lk(spec_needed_mu_);
        if (spec_needed_cb_) need = spec_needed_cb_();
    }
    if (need) spec_cb_(bands);
}

void AudioEngine::reset_capture_dsp() {
    render_reference_.discard();
    render_alignment_.reset();
    mic_decimator_.reset();
    loopback_decimator_.reset();
    mic_hb96_.reset();
    loopback_hb96_.reset();
    webrtc_apm_.reset();
    clarity_vx_.reset();
    clarity_silent_samples_ = 512;
    prev_use_clarity_ = false;
    clarity_fade_rem_ = 0;
    clarity_vad_fifo_.fill(false);
    clarity_vad_pos_ = 0;
    prev_best_c_ = -1;
    vqe_floor_guard_ = {};
    last_erle_db_.store(0.0f);
    aec_source_.store(0);
    aec_active_.store(false);
    aec_aligned_.store(false);
    aec_delay_ms_.store(0);
    apm_errors_.store(0);
    ns_level_.store(-1);
    aec_hangover_ = 0;
}

void AudioEngine::process_frame(const int16_t* interleaved, size_t frames, int ch_count, int sample_rate,
                                CaptureFrameSource frame_source, bool room_input) {
    const bool native_stock = frame_source == CaptureFrameSource::StockVqe;
    const bool vqe_input = native_stock || frame_source == CaptureFrameSource::AAudioVqe;
    // A read already in flight can finish after the switch closes. Gate both
    // the incoming buffer and each outbound frame, including multi-frame reads.
    auto blocked = [&] { return mic_muted() || !capture_enabled_.load(); };
    if (blocked()) return;
    if (frames > 0) last_capture_ms_.store(steady_now_ms());
    AudioConfig cfg_copy;
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        cfg_copy = cfg_;
    }

    // 1. Sample-rate-exact f64 DC-block (~22 Hz) & per-channel RMS telemetry
    double ch_sq[16] = {0};
    int tracked_ch = std::min(ch_count, 16);
    clean_buf_.resize(frames * static_cast<size_t>(std::max(1, tracked_ch)));
    float* clean = clean_buf_.data();
    const double dc_r = std::exp(-2.0 * kPi * 22.0 / static_cast<double>(std::max(8000, sample_rate)));
    for (size_t f = 0; f < frames; ++f) {
        const int16_t* in_row = interleaved + f * static_cast<size_t>(ch_count);
        float* out_row = clean + f * static_cast<size_t>(tracked_ch);
        for (int c = 0; c < tracked_ch; ++c) {
            const double x = static_cast<double>(in_row[c]);
            double y = x - dc_prev_x_[c] + dc_r * dc_prev_y_[c];
            if (std::abs(y) < 1e-24) y = 0.0;
            dc_prev_x_[c] = x;
            dc_prev_y_[c] = y;
            out_row[c] = static_cast<float>(y);
            ch_sq[c] += y * y;
        }
    }
    {
        std::lock_guard<std::mutex> lk(stat_mu_);
        for (int c = 0; c < 16; ++c) {
            if (c < tracked_ch && frames > 0) {
                float r = static_cast<float>(std::sqrt(ch_sq[c] / frames));
                ch_rms_[c] = ch_rms_[c] * 0.55f + r * 0.45f;
            } else {
                ch_rms_[c] *= 0.8f;
            }
        }
    }

    // 0..6 are microphones. Never let a user-selected mic cancel itself.
    int lb_ch = cfg_copy.loopback_channel;
    // Max revisions differ: the usual 8/9 pair may be silent while only
    // the speaker mix on 10/11 is live. Respect explicit other selections.
    if (tracked_ch >= 12 && lb_ch == 8 && ch_sq[8] + ch_sq[9] < frames * 2.0 &&
        ch_sq[10] + ch_sq[11] > frames * 50.0) lb_ch = 10;
    const bool has_stereo_lb = is_stereo_loopback(lb_ch, tracked_ch);
    const bool hardware_ref = tracked_ch >= 10 && cfg_copy.loopback_enable &&
        lb_ch >= 7 && lb_ch < tracked_ch && cfg_copy.primary_mic_channel != lb_ch &&
        !(has_stereo_lb && cfg_copy.primary_mic_channel == lb_ch + 1);
    const bool use_aec = cfg_copy.aec_enable && hardware_ref;
    if (use_aec && frames) {
        const double lb_sq = has_stereo_lb ? (ch_sq[lb_ch] + ch_sq[lb_ch + 1]) * 0.5 : ch_sq[lb_ch];
        if (lb_sq > frames * 25.0) aec_hangover_ = 30;
        else if (aec_hangover_ > 0) --aec_hangover_;
    } else {
        aec_hangover_ = 0;
    }

    const bool measuring = room_.active(steady_now_ms());
    // Tap full-system TDMOUT_A stereo loopback (Android music + BT + daemon audio) before decimation.
    // Channels lb_ch/lb_ch+1 are the speaker output reference, never microphones 0..6.
    if (!room_input && !measuring && has_stereo_lb && frames > 0) {
        StereoLoopbackTapCallback lb_tap;
        {
            std::lock_guard<std::mutex> tlk(stereo_tap_mu_);
            lb_tap = stereo_lb_tap_cb_;
        }
        if (lb_tap) lb_tap(clean, frames, tracked_ch, lb_ch, sample_rate);
    }
    // 2. Mix/select mono mic channel and aligned loopback reference in float32
    f48_buf_.resize(frames);
    float* f48 = f48_buf_.data();
    float* ref48 = nullptr;
    if (tracked_ch >= 10) {
        ref48_buf_.resize(frames);
        ref48 = ref48_buf_.data();
    }

    if (cfg_copy.mic_muted) {
        std::fill(f48_buf_.begin(), f48_buf_.end(), 0.0f);
        if (ref48) std::fill(ref48_buf_.begin(), ref48_buf_.end(), 0.0f);
    } else {
        const bool fixed_mix = aec_hangover_ || measuring || (cfg_copy.aec_enable && playing_active_.load());
        int best_c = 0;
        if (tracked_ch >= 7) {
            float max_nrms = ch_rms_[0];
            for (int c = 1; c < 7; ++c) {
                if (ch_rms_[c] > max_nrms) { max_nrms = ch_rms_[c]; best_c = c; }
            }
        }

        const int fade_prev_c = (!fixed_mix && tracked_ch >= 7 && cfg_copy.primary_mic_channel < 0 &&
                                 prev_best_c_ >= 0 && prev_best_c_ < 7 && prev_best_c_ != best_c)
                                    ? prev_best_c_
                                    : -1;
        const size_t fade_len = (fade_prev_c >= 0)
                                    ? std::min<size_t>(frames, static_cast<size_t>(std::max(1, sample_rate / 125)))
                                    : 0;
        if (tracked_ch >= 7) prev_best_c_ = best_c;

        for (size_t f = 0; f < frames; ++f) {
            const float* samp = clean + f * static_cast<size_t>(tracked_ch);
            float mic_f = 0.0f;
            if (tracked_ch == 1) {
                mic_f = samp[0];
            } else if (cfg_copy.primary_mic_channel >= 0 && cfg_copy.primary_mic_channel < tracked_ch) {
                mic_f = samp[cfg_copy.primary_mic_channel];
            } else if (tracked_ch < 7) {
                mic_f = samp[0]; // beamformer below reads channels 0..6
            } else {
                // During active speaker playback with AEC3, use stationary omni sum across
                // the 7 symmetric mics: 20 ms best_c hopping shifts phase/delay every frame and
                // prevents the adaptive FIR from converging. When quiet, crossfade smoothly over
                // 8 ms when switching nearest mic to eliminate hopping clicks.
                float omni_s = (samp[0] + samp[1] + samp[2] + samp[3] +
                                samp[4] + samp[5] + samp[6]) * (1.0f / 7.0f);
                if (fixed_mix) {
                    mic_f = omni_s;
                } else {
                    float near_s = samp[best_c];
                    if (fade_prev_c >= 0 && f < fade_len) {
                        const float alpha = static_cast<float>(f + 1) / static_cast<float>(fade_len);
                        near_s = samp[fade_prev_c] * (1.0f - alpha) + samp[best_c] * alpha;
                    }
                    mic_f = 0.70f * near_s + 0.30f * omni_s;
                }
            }
            f48[f] = mic_f;

            if (ref48) {
                ref48[f] = !use_aec ? 0.0f : has_stereo_lb
                               ? 0.5f * (samp[lb_ch] + samp[lb_ch + 1])
                               : samp[lb_ch];
            }
        }
    }

    // 3. Downsample mic (and synchronized loopback ref when active) to 16 kHz
    decimate_to_16k(f48_buf_.data(), frames, sample_rate,
                    resamp_phase_, mic_decimator_, &mic_hb96_, f16_batch_buf_);
    if (ref48) {
        // Clock even silent periods so the two FIR histories never drift.
        decimate_to_16k(ref48_buf_.data(), frames, sample_rate,
                        ref_resamp_phase_, loopback_decimator_, &loopback_hb96_, ref16_batch_buf_);
    }
    // Drop a final in-flight VQE frame when switching inputs. The temporary
    // microphone stream must never reach speech processing, WAV or network
    // callbacks, including on a concurrent cancellation or hardware mute.
    if (room_input || measuring) {
        render_reference_.discard();
        render_alignment_.reset();
        if (cfg_copy.primary_mic_channel >= 7) cancel_room_measurement();
        const int64_t now_ms = steady_now_ms();
        if (!vqe_input && !cfg_copy.mic_muted && !mic_muted() && capture_enabled_.load()) {
            if (precision_room_mode_.load()) {
                if (!room_.preparing(now_ms) && room_.active(now_ms)) {
                    std::vector<float> finished_buf;
                    int finished_rate = sample_rate;
                    uint64_t launch_gen = 0;
                    {
                        std::lock_guard<std::mutex> lk(prec_room_mu_);
                        if (prec_room_state_ == "measuring") {
                            if (prec_room_samples_.empty()) prec_room_rate_ = sample_rate;
                            // Wait until BOTH sweeps finish playing + 900 ms acoustic decay tail
                            // (never cut off Sweep 2 when AAudio open/AudioFlinger latency exceeds 0.75 s).
                            const size_t min_target = static_cast<size_t>(std::llround(5.65 * static_cast<double>(prec_room_rate_)));
                            const size_t max_target = static_cast<size_t>(std::llround(9.50 * static_cast<double>(prec_room_rate_)));
                            if (sample_rate == prec_room_rate_) {
                                prec_room_samples_.insert(prec_room_samples_.end(), f48_buf_.begin(), f48_buf_.end());
                            }
                            const bool play_done = prec_room_play_done_.load();
                            const int64_t done_ms = prec_room_play_done_ms_.load();
                            const bool tail_done = play_done && done_ms > 0 && (now_ms - done_ms >= 900);
                            prec_room_progress_ = std::min(99, static_cast<int>((prec_room_samples_.size() * 100) / std::max<size_t>(1, min_target)));
                            if ((prec_room_samples_.size() >= min_target && tail_done) ||
                                prec_room_samples_.size() >= max_target) {
                                finished_buf = std::move(prec_room_samples_);
                                finished_rate = prec_room_rate_;
                                prec_room_state_ = "analyzing";
                                prec_room_progress_ = 100;
                                launch_gen = prec_room_gen_.load();
                            }
                        }
                    }
                    if (!finished_buf.empty()) {
                        room_.complete_external("analyzing");
                        // Previous worker was already joined on the HTTP thread in start_room_measurement();
                        // join() here is a non-blocking safety guard preserving deterministic shutdown.
                        std::lock_guard<std::mutex> wlk(prec_room_worker_mu_);
                        if (prec_room_worker_.joinable()) prec_room_worker_.join();
                        prec_room_worker_ = std::thread([this, buf = std::move(finished_buf), sr = finished_rate, gen = launch_gen]() {
                            std::vector<double> rec(buf.size());
                            constexpr double kInv = 1.0 / 32768.0;
                            for (size_t i = 0; i < buf.size(); ++i) rec[i] = static_cast<double>(buf[i]) * kInv;
                            auto res = dsp_f64::PrecisionRoomCalibratorF64::analyze_dual_recording(rec, static_cast<double>(sr));
                            if (prec_room_gen_.load() != gen) return;
                            std::lock_guard<std::mutex> lk(prec_room_mu_);
                            if (prec_room_gen_.load() != gen) return;
                            prec_room_res_ = std::move(res);
                            prec_room_state_ = prec_room_res_.state;
                        });
                    }
                }
            } else {
                room_.feed(f16_batch_buf_.data(), f16_batch_buf_.size(), now_ms);
            }
        }
        return;
    }
    const size_t n16 = f16_batch_buf_.size();
    const bool local_command = factory_speech_cb_ && n16 && vqe_input &&
        !cfg_copy.mic_muted && !cap_warmup_frames_ && !blocked();
    const bool offer_clean = local_command && frame_source == CaptureFrameSource::AAudioVqe &&
        (cfg_copy.aec_enable || cfg_copy.ns_enable);
    if (offer_clean) factory_original_.assign(f16_batch_buf_.begin(),f16_batch_buf_.end());
    else if (local_command) factory_speech_cb_(f16_batch_buf_.data(), n16, nullptr, false);
    // Keep synchronous hardware loopback reference continuously engaged whenever available
    // so AEC3 never resets twice at the start/end of every TTS turn.
    const bool sync_ref = use_aec && ref16_batch_buf_.size() == n16;
    if (!native_stock && cfg_copy.aec_enable && !sync_ref && !cfg_copy.mic_muted) {
        ref16_batch_buf_.resize(n16);
        const uint64_t epoch = playback_epoch_.load();
        if (epoch != render_epoch_) {
            render_alignment_.reset();
            render_epoch_ = epoch;
        }
        if (n16) {
            render_reference_.read(ref16_batch_buf_.data(), n16, epoch, steady_now_ms());
            render_alignment_.process(f16_batch_buf_.data(), ref16_batch_buf_.data(), n16);
        }
    } else {
        render_reference_.discard();
        render_alignment_.reset();
    }

    // 4. Matched high-pass filters -> AEC3 -> NS2 -> far-field gain control.
    out_batch_buf_.resize(f16_batch_buf_.size());
    if (cfg_copy.mic_muted || f16_batch_buf_.empty()) {
        std::fill(out_batch_buf_.begin(), out_batch_buf_.end(), 0);
        raw_batch_buf_.assign(f16_batch_buf_.size(), 0.0f);
    } else {
        const int source = native_stock ? 3 : !cfg_copy.aec_enable ? 0 : (sync_ref ? 2 : 1);
        const int previous_source = aec_source_.load();
        if (source && previous_source && source != previous_source) webrtc_apm_.reset();
        StudioDspConfig sdsp;
        {
            std::lock_guard<std::mutex> lk(studio_dsp_mu_);
            sdsp = studio_dsp_cfg_;
        }
        const bool use_clarity = !native_stock && cfg_copy.ns_enable && sdsp.clarity_vx_enabled && sdsp.clarity_vx_strength > 0.01;
        // APM applies a 100 Hz Butterworth HPF whenever NS is on, and AEC3
        // does the same on render. When Clarity Vx Pro f64 is enabled, keep WebRTC NS2
        // at kModerate (1) to avoid double-suppression over vendor VQE + Clarity Vx Pro.
        const int ns = use_clarity ? 1 : 3;
        if (!native_stock) {
            webrtc_apm_.configure(source != 0, cfg_copy.ns_enable, ns, true);
            webrtc_apm_.process(f16_batch_buf_.data(), source ? ref16_batch_buf_.data() : nullptr,
                                n16, sync_ref ? 6 : (render_alignment_.shift_ms() ?
                                    RenderAlignment::headroom_ms : 60));
        }
        if (offer_clean && !blocked()) {
            factory_speech_cb_(factory_original_.data(), n16,
                webrtc_apm_.healthy() ? f16_batch_buf_.data() : nullptr, webrtc_apm_.reference_active());
        }
        double clarity_spp_now = 0.0;
        if (use_clarity != prev_use_clarity_) {
            clarity_vx_.reset();
            clarity_vad_fifo_.fill(false);
            clarity_vad_pos_ = 0;
            clarity_silent_samples_ = 0;
            clarity_fade_rem_ = use_clarity ? 160 : 0; // 10 ms click-free dry->wet fade-in
            prev_use_clarity_ = use_clarity;
        }
        if (use_clarity) {
            bool digital_silence = true;
            for (size_t i = 0; i < n16; ++i) {
                if (f16_batch_buf_[i] != 0.0f) { digital_silence = false; break; }
            }
            const size_t prev_sil = clarity_silent_samples_;
            clarity_silent_samples_ = digital_silence ? std::min<size_t>(clarity_silent_samples_ + n16, 1024) : 0;
            if (clarity_silent_samples_ < 512) {
                if (clarity_fade_rem_ > 0) {
                    // Preserve dry samples briefly for click-free 10 ms fade-in on bypass->active
                    raw_batch_buf_.assign(f16_batch_buf_.begin(), f16_batch_buf_.end());
                }
                dsp_f64::ClarityVxConfig cvc;
                cvc.enabled = true;
                cvc.strength = std::clamp(sdsp.clarity_vx_strength, 0.0, 1.0);
                cvc.dereverb = std::clamp(sdsp.clarity_vx_dereverb, 0.0, 1.0);
                cvc.min_gain_db = -18.0;
                cvc.pitch_protect = 0.72;
                cvc.protect_wake_onset = true;
                clarity_vx_.configure(cvc);
                clarity_vx_.process_inplace(f16_batch_buf_.data(), n16);
                if (clarity_fade_rem_ > 0) {
                    for (size_t i = 0; i < n16 && clarity_fade_rem_ > 0; ++i) {
                        const float wet = 1.0f - static_cast<float>(clarity_fade_rem_) / 160.0f;
                        f16_batch_buf_[i] = raw_batch_buf_[i] * (1.0f - wet) + f16_batch_buf_[i] * wet;
                        --clarity_fade_rem_;
                    }
                }
            } else if (prev_sil < 512) {
                clarity_vx_.reset();
            }
            const auto ct = clarity_vx_.telemetry();
            clarity_spp_now = ct.last_spp_mean;
            std::lock_guard<std::mutex> lk(studio_dsp_mu_);
            studio_dsp_tele_.clarity_vx_active = true;
            studio_dsp_tele_.clarity_spp = ct.last_spp_mean;
            studio_dsp_tele_.clarity_gain_db = ct.last_gain_db;
            studio_dsp_tele_.clarity_snr_db = ct.estimated_snr_db;
            studio_dsp_tele_.clarity_pitch_hz = ct.last_pitch_hz;
        } else {
            std::lock_guard<std::mutex> lk(studio_dsp_mu_);
            studio_dsp_tele_.clarity_vx_active = false;
            studio_dsp_tele_.clarity_spp = 0.0;
            studio_dsp_tele_.clarity_gain_db = 0.0;
            studio_dsp_tele_.clarity_snr_db = 0.0;
            studio_dsp_tele_.clarity_pitch_hz = 0.0;
        }
        aec_source_.store(source);
        aec_active_.store(native_stock ? stock_feedback_rms_.load() > 5.0f : webrtc_apm_.reference_active());
        aec_aligned_.store(source == 1 && render_alignment_.settled() &&
                           webrtc_apm_.reference_active() && webrtc_apm_.healthy());
        aec_delay_ms_.store(render_alignment_.delay_ms() ? render_alignment_.delay_ms() :
                            webrtc_apm_.delay_ms());
        apm_errors_.store(native_stock ? 0 : webrtc_apm_.errors());
        ns_level_.store(native_stock ? -1 : cfg_copy.ns_enable ? ns : -1);
        last_erle_db_.store(native_stock ? 0.0f : webrtc_apm_.last_erle_db());

        // Pre-AGC copy of the block (after HPF/AEC): what the microphone really picked up.
        raw_batch_buf_.assign(f16_batch_buf_.begin(), f16_batch_buf_.end());
        double raw_sq = 0.0;
        float raw_peak = 0.0f;
        for (size_t i = 0; i < n16; ++i) {
            const float y2 = f16_batch_buf_[i];
            raw_sq += static_cast<double>(y2) * y2;
            const float av = std::fabs(y2);
            if (av > raw_peak) raw_peak = av;
        }
        float raw_rms = static_cast<float>(std::sqrt(raw_sq / static_cast<double>(n16)));

        // Suppress PDM hardware filter startup transient briefly after opening capture
        if (cap_warmup_frames_ > 0) {
            --cap_warmup_frames_;
            std::fill(out_batch_buf_.begin(), out_batch_buf_.end(), 0);
            std::fill(raw_batch_buf_.begin(), raw_batch_buf_.end(), 0.0f);
            if (cap_warmup_frames_ == 1) {
                agc_noise_floor_ = std::clamp(raw_rms, 18.0f, 350.0f);
            }
        } else {
            const float sens_norm = std::clamp(cfg_copy.mic_sensitivity, 10, 100) / 100.0f;
            const bool is_raw_multi = (tracked_ch >= 8);
            const bool is_vqe = (tracked_ch <= 2);
            const bool pb_tail = is_playback_or_tail_active(500) || webrtc_apm_.reference_active();
            const float min_gain = 0.50f;
            float max_gain = is_raw_multi ? (10.0f + sens_norm * 26.0f) :
                             is_vqe       ? vqe_max_speech_gain(sens_norm) :
                                            (2.4f + sens_norm * 6.0f);
            // VQE capture: the hardware AEC leaves a residual of the station's own voice well
            // above the speech trigger; keep gain bounded while playing and through tail.
            if (is_vqe && (playing_active_.load() ||
                           (steady_now_ms() - last_playback_end_ms_.load()) < kPlaybackCapTailMs)) {
                max_gain = std::min(max_gain, kVqePlaybackGainCap);
            }
            const float target_rms = is_vqe ? vqe_target_rms(sens_norm) :
                                              (2600.0f + sens_norm * 1400.0f);
            const float idle_noise_cap = is_vqe ? (75.0f + sens_norm * 55.0f) :
                                                  (140.0f + sens_norm * 120.0f);

            // A persistent new noise source (e.g. a fan) can exceed the old
            // floor several times over. Learn it when VAD reports no speech,
            // but never learn playback, or a distant voice, as the room floor.
            // When Clarity Vx Pro f64 is active (31.94 ms algorithmic latency), delay
            // WebRTC VAD by ~20..32 ms and OR with Clarity SPP so trailing speech
            // exiting Clarity Vx is never misclassified as room noise floor.
            const bool vad = !native_stock && cfg_copy.ns_enable && webrtc_apm_.healthy();
            const bool raw_voiced = vad && webrtc_apm_.voice_detected();
            bool voiced = raw_voiced;
            if (use_clarity) {
                clarity_vad_fifo_[clarity_vad_pos_] = raw_voiced;
                const size_t lag1 = (clarity_vad_pos_ + 3) & 3;
                const size_t lag2 = (clarity_vad_pos_ + 2) & 3;
                const size_t lag3 = (clarity_vad_pos_ + 1) & 3;
                const bool delayed_vad = (n16 <= 200)
                    ? (clarity_vad_fifo_[lag2] || clarity_vad_fifo_[lag3])
                    : (clarity_vad_fifo_[lag1] || clarity_vad_fifo_[lag2]);
                clarity_vad_pos_ = (clarity_vad_pos_ + 1) & 3;
                voiced = vad && (delayed_vad || clarity_spp_now >= 0.45);
            }
            const float floor_sample = vqe_floor_guard_.observe(
                raw_rms, agc_noise_floor_, sens_norm, n16, vqe_input && vad && !pb_tail && !voiced);
            if (raw_rms < agc_noise_floor_ ||
                (!pb_tail && !voiced && (vad || raw_rms < agc_noise_floor_ * 2.2f + 15.0f))) {
                const float nf_rate = raw_rms < agc_noise_floor_ ? 0.08f : (vad ? 0.035f : 0.015f);
                agc_noise_floor_ = std::clamp(
                    agc_noise_floor_ * (1.0f - nf_rate) + floor_sample * nf_rate,
                    15.0f, 1200.0f);
            }

            float ready_gain = std::clamp(
                idle_noise_cap / std::max(agc_noise_floor_, 18.0f),
                is_raw_multi ? 3.0f : (is_vqe ? 1.05f : 1.3f),
                is_vqe ? vqe_idle_gain_cap(sens_norm) : max_gain * 0.70f);

            float speech_trig = is_vqe ? vqe_speech_trigger(agc_noise_floor_, sens_norm)
                                       : agc_noise_floor_ * (1.16f - sens_norm * 0.12f) + 5.0f;
            float peak_trig = std::max(speech_trig * 2.8f, 320.0f);
            size_t raw_zcr = 0;
            for (size_t i = 1; i < n16; ++i) {
                raw_zcr += (f16_batch_buf_[i] < 0.0f) != (f16_batch_buf_[i - 1] < 0.0f);
            }
            // Whispered speech is unvoiced (WebRTC VAD returns false) but carries elevated
            // high-frequency breathiness/sibilance above the stationary room floor.
            const bool whisper_onset = (raw_zcr * 3 > n16) &&
                                       raw_rms > speech_trig * 1.25f &&
                                       raw_peak > std::max(speech_trig * 2.2f, 160.0f);
            // VAD only steers gain. Never gate mic samples on a VAD decision:
            // a quiet first consonant must reach the wake detector and ASR.
            const bool onset = (raw_rms > speech_trig * 1.6f && raw_peak > peak_trig) || whisper_onset;
            const bool speech_present = (!vad || voiced || onset) &&
                                        (raw_rms > speech_trig || raw_peak > peak_trig);
            if (vad && !voiced && !onset) {
                ready_gain = std::min(ready_gain, std::max(min_gain,
                    idle_noise_cap / std::max(agc_noise_floor_, 18.0f)));
            }

            if (is_vqe && pb_tail) {
                // During playback + echo tail, let verified speech still boost cleanly (capped below
                // full far-field max) while decaying gently on idle frames.
                if (speech_present) {
                    const float pb_max = std::max(ready_gain, max_gain * 0.65f);
                    float desired = std::clamp(target_rms / std::max(raw_rms, 25.0f), min_gain, pb_max);
                    float alpha = (desired < agc_gain_) ? 0.45f : 0.35f;
                    agc_gain_ = agc_gain_ * (1.0f - alpha) + desired * alpha;
                    agc_hold_frames_ = 22;
                } else if (agc_hold_frames_ > 0) {
                    --agc_hold_frames_;
                    agc_gain_ = agc_gain_ * 0.96f + ready_gain * 0.04f;
                } else {
                    agc_gain_ = agc_gain_ * 0.88f + ready_gain * 0.12f;
                }
            } else if (speech_present) {
                float desired = std::clamp(target_rms / std::max(raw_rms, 25.0f), min_gain, max_gain);
                float alpha = (desired < agc_gain_) ? 0.45f : 0.48f; // fast syllable-onset attack
                agc_gain_ = agc_gain_ * (1.0f - alpha) + desired * alpha;
                agc_hold_frames_ = 30; // ~600 ms hold across natural pauses
            } else if (agc_hold_frames_ > 0) {
                --agc_hold_frames_;
                const float release = vad && !voiced ? 0.12f : 0.015f;
                agc_gain_ += release * (ready_gain - agc_gain_);
            } else {
                agc_gain_ = agc_gain_ * 0.92f + ready_gain * 0.08f;
            }
            // Avoid re-amplifying residual noise or saturating on a close
            // speaker (especially at mic_sensitivity=100% over loud music), even if NS/VAD is off.
            if (raw_peak > 1.0f)
                max_gain = std::clamp(28000.0f / raw_peak, min_gain, max_gain);
            agc_gain_ = std::clamp(agc_gain_, min_gain, max_gain);

            // Gentle sub-floor expander ONLY well below the ambient noise floor (never clips soft speech onsets)
            float ns_mul = 1.0f;
            if (cfg_copy.ns_enable && !speech_present && agc_hold_frames_ == 0 && raw_rms < agc_noise_floor_ * 0.92f) {
                float ratio = raw_rms / std::max(agc_noise_floor_ * 0.92f, 15.0f);
                ns_mul = std::clamp(0.84f + 0.16f * ratio, 0.84f, 1.0f);
            }

            const float start_g = prev_applied_gain_;
            const float end_g = agc_gain_ * ns_mul;
            prev_applied_gain_ = end_g;
            const float dg = (n16 > 0) ? ((end_g - start_g) / static_cast<float>(n16)) : 0.0f;
            constexpr float kKnee = 28000.0f;
            constexpr float kHead = 4767.0f;
            for (size_t i = 0; i < n16; ++i) {
                float g = start_g + dg * static_cast<float>(i);
                float y = f16_batch_buf_[i] * g;
                if (y > kKnee) {
                    y = kKnee + kHead * std::tanh((y - kKnee) / kHead);
                } else if (y < -kKnee) {
                    y = -kKnee - kHead * std::tanh((-y - kKnee) / kHead);
                }
                out_batch_buf_[i] = static_cast<int16_t>(std::clamp(std::lround(y), -32768L, 32767L));
            }
            last_agc_gain_.store(end_g);
            last_noise_floor_.store(agc_noise_floor_);
        }
    }

    out16k_acc_.insert(out16k_acc_.end(), out_batch_buf_.begin(), out_batch_buf_.end());
    raw16_acc_.insert(raw16_acc_.end(), raw_batch_buf_.begin(), raw_batch_buf_.end());

    // Emit fixed 320-sample (20 ms @ 16 kHz) frames downstream
    bool need_spec = static_cast<bool>(spec_cb_);
    if (need_spec) {
        std::lock_guard<std::mutex> lk(spec_needed_mu_);
        if (spec_needed_cb_) need_spec = spec_needed_cb_();
    }

    while (out16k_acc_.size() - out16k_head_ >= 320) {
        const int16_t* frame16 = out16k_acc_.data() + out16k_head_;
        const float* frame_raw = raw16_acc_.data() + out16k_head_;
        double sq = 0.0;
        double raw_sq_frame = 0.0;
        for (size_t i = 0; i < 320; ++i) {
            double v = frame16[i];
            sq += v * v;
            raw_sq_frame += static_cast<double>(frame_raw[i]) * frame_raw[i];
        }
        float rms = static_cast<float>(std::sqrt(sq / 320.0));
        float raw_rms = static_cast<float>(std::sqrt(raw_sq_frame / 320.0));
        {
            std::lock_guard<std::mutex> lk(stat_mu_);
            mono_rms_ = mono_rms_ * 0.5f + rms * 0.5f;
        }

        // Write into WAV circular buffer
        {
            std::lock_guard<std::mutex> lk(wav_mu_);
            if (blocked()) return;
            for (size_t i = 0; i < 320; ++i) {
                wav_ring_[wav_head_] = frame16[i];
                wav_head_ = (wav_head_ + 1) % kWavRingMax;
                if (wav_filled_ < kWavRingMax) ++wav_filled_;
            }
        }

        if (blocked()) return;
        if (pcm_cb_) {
            pcm_cb_(frame16, 320, rms, vqe_input, raw_rms,
                    cfg_copy.mic_muted ? 0.0f : std::clamp(agc_noise_floor_, 15.0f, 1200.0f), frame_raw);
        }
        WsAudioCallback ws_cb_copy;
        {
            std::lock_guard<std::mutex> lk(ws_cb_mu_);
            ws_cb_copy = ws_audio_cb_;
        }
        if (ws_cb_copy && !blocked()) ws_cb_copy(frame16, 320);

        // Internal audio visualizer spectrum: never react to room mic sound; only reset to zero
        // once an external Android Visualizer (UDP 8087) stream stops sending while TTS is idle.
        if (need_spec && !playing_active_.load()) {
            bool ext_expired = false;
            {
                std::lock_guard<std::mutex> lk(stat_mu_);
                ext_expired = (std::chrono::steady_clock::now() - ext_spec_tp_) > std::chrono::milliseconds(420);
            }
            if (ext_expired && !mic_spec_zero_sent_.load()) {
                std::array<float, 24> zero{};
                spec_cb_(zero);
                mic_spec_zero_sent_.store(true);
            } else if (!ext_expired) {
                mic_spec_zero_sent_.store(false);
            }
        }

        out16k_head_ += 320;
    }

    size_t rem16 = out16k_acc_.size() - out16k_head_;
    if (rem16 == 0) {
        out16k_acc_.clear();
        raw16_acc_.clear();
    } else if (out16k_head_ > 0) {
        std::memmove(out16k_acc_.data(), out16k_acc_.data() + out16k_head_, rem16 * sizeof(int16_t));
        out16k_acc_.resize(rem16);
        std::memmove(raw16_acc_.data(), raw16_acc_.data() + out16k_head_, rem16 * sizeof(float));
        raw16_acc_.resize(rem16);
    }
    out16k_head_ = 0;
}

static std::string format_alsa_stage_err(const char* dev, const char* stage, int err, unsigned int rate = 0, unsigned int ch = 0, int fmt = -1) {
    char buf[256];
    const char* fmt_name = (fmt == SNDRV_PCM_FORMAT_S32_LE) ? "S32" :
                           (fmt == SNDRV_PCM_FORMAT_S16_LE) ? "S16" : "";
    if (rate > 0 && ch > 0 && *fmt_name) {
        snprintf(buf, sizeof(buf), "%s %s(%uHz/%uch/%s): %s (errno=%d)",
                 dev ? dev : "?", stage ? stage : "alsa", rate, ch, fmt_name, strerror(err), err);
    } else {
        snprintf(buf, sizeof(buf), "%s %s: %s (errno=%d)",
                 dev ? dev : "?", stage ? stage : "alsa", strerror(err), err);
    }
    return std::string(buf);
}

static int open_alsa_pcm(const char* dev, bool is_capture, unsigned int rate, unsigned int channels,
                         int pcm_format, unsigned int period_frames, unsigned int periods,
                         unsigned int* out_period_frames = nullptr,
                         std::string* out_stage_err = nullptr) {
    if (out_stage_err) out_stage_err->clear();
    // Must pass O_NONBLOCK so snd_pcm_open returns -EBUSY immediately if audioserver holds the substream.
    int fd = open(dev, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0 && is_capture && errno != EBUSY && errno != EAGAIN) {
        fd = open(dev, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    }
    if (fd < 0) {
        int e = errno;
        if (out_stage_err) *out_stage_err = format_alsa_stage_err(dev, "open", e);
        errno = e;
        return -1;
    }

    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0) {
        fcntl(fd, F_SETFL, fl & ~O_NONBLOCK);
    }

    struct snd_pcm_hw_params hw {};
    hw.rmask = ~0U;
    hw.cmask = 0;
    hw.info = ~0U;
    for (int i = 0; i <= SNDRV_PCM_HW_PARAM_LAST_MASK - SNDRV_PCM_HW_PARAM_FIRST_MASK; ++i) {
        for (unsigned int& b : hw.masks[i].bits) b = ~0U;
    }
    for (int i = 0; i <= SNDRV_PCM_HW_PARAM_LAST_INTERVAL - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL; ++i) {
        hw.intervals[i].min = 0;
        hw.intervals[i].max = ~0U;
    }

    auto set_mask_bit = [&](int param, int bit) {
        auto& m = hw.masks[param - SNDRV_PCM_HW_PARAM_FIRST_MASK];
        std::memset(m.bits, 0, sizeof(m.bits));
        m.bits[bit >> 5] |= (1U << (bit & 31));
    };
    auto set_interval = [&](int param, unsigned int min_v, unsigned int max_v) {
        auto& iv = hw.intervals[param - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];
        iv.min = min_v;
        iv.max = max_v;
        iv.integer = (min_v == max_v) ? 1 : 0;
        iv.openmin = 0;
        iv.openmax = 0;
        iv.empty = 0;
    };
    auto get_interval = [&](int param) -> const struct snd_interval& {
        return hw.intervals[param - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];
    };

    set_mask_bit(SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_ACCESS_RW_INTERLEAVED);
    set_mask_bit(SNDRV_PCM_HW_PARAM_FORMAT, pcm_format);
    set_mask_bit(SNDRV_PCM_HW_PARAM_SUBFORMAT, 0);
    set_interval(SNDRV_PCM_HW_PARAM_CHANNELS, channels, channels);
    set_interval(SNDRV_PCM_HW_PARAM_RATE, rate, rate);

    if (ioctl(fd, SNDRV_PCM_IOCTL_HW_REFINE, &hw) == 0) {
        const auto& piv = get_interval(SNDRV_PCM_HW_PARAM_PERIOD_SIZE);
        const auto& niv = get_interval(SNDRV_PCM_HW_PARAM_PERIODS);
        unsigned int p_sz = std::max(piv.min, std::min(piv.max, period_frames));
        unsigned int p_cnt = std::max(niv.min, std::min(niv.max, periods));
        set_interval(SNDRV_PCM_HW_PARAM_PERIOD_SIZE, p_sz, p_sz);
        set_interval(SNDRV_PCM_HW_PARAM_PERIODS, p_cnt, p_cnt);
    } else {
        set_interval(SNDRV_PCM_HW_PARAM_PERIOD_SIZE, period_frames, period_frames);
        set_interval(SNDRV_PCM_HW_PARAM_PERIODS, periods, periods);
    }

    if (ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &hw) < 0) {
        int e = errno;
        if (out_stage_err) *out_stage_err = format_alsa_stage_err(dev, "hw_params", e, rate, channels, pcm_format);
        LOGW("AudioEngine", "ALSA HW_PARAMS failed on %s (rate=%u ch=%u fmt=%d per=%u..%u): %s",
             dev, rate, channels, pcm_format,
             get_interval(SNDRV_PCM_HW_PARAM_PERIOD_SIZE).min,
             get_interval(SNDRV_PCM_HW_PARAM_PERIOD_SIZE).max,
             strerror(e));
        ::close(fd);
        errno = e;
        return -1;
    }

    unsigned int actual_per = get_interval(SNDRV_PCM_HW_PARAM_PERIOD_SIZE).min;
    unsigned int actual_buf = get_interval(SNDRV_PCM_HW_PARAM_BUFFER_SIZE).min;
    if (actual_per == 0) actual_per = period_frames;
    if (actual_buf < actual_per) actual_buf = actual_per * periods;
    if (out_period_frames) *out_period_frames = actual_per;

    struct snd_pcm_sw_params sw {};
    sw.proto = SNDRV_PCM_VERSION;
    sw.period_step = 1;
    sw.avail_min = actual_per;
    sw.xfer_align = 1;
    sw.start_threshold = 1;
    sw.stop_threshold = actual_buf;
    if (ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &sw) < 0) {
        int e = errno;
        if (out_stage_err) *out_stage_err = format_alsa_stage_err(dev, "sw_params", e, rate, channels, pcm_format);
        LOGW("AudioEngine", "ALSA SW_PARAMS failed on %s: %s", dev, strerror(e));
        ::close(fd);
        errno = e;
        return -1;
    }

    if (ioctl(fd, SNDRV_PCM_IOCTL_PREPARE) < 0) {
        int e = errno;
        if (out_stage_err) *out_stage_err = format_alsa_stage_err(dev, "prepare", e, rate, channels, pcm_format);
        ::close(fd);
        errno = e;
        return -1;
    }
    if (is_capture && ioctl(fd, SNDRV_PCM_IOCTL_START) < 0) {
        int e = errno;
        if (out_stage_err) *out_stage_err = format_alsa_stage_err(dev, "start", e, rate, channels, pcm_format);
        ::close(fd);
        errno = e;
        return -1;
    }
    return fd;
}

bool AudioEngine::input_retry_allowed() const {
    return !input_retry_allowed_ || input_retry_allowed_();
}

bool AudioEngine::run_alsa_capture_session(int retry_after_seconds, int* out_errno, const std::string& aaudio_err,
                                             const std::string& capture_mode, bool* out_live_audio) {
    if (out_live_audio) *out_live_audio = false;
    const auto asound_probe = hw::probe_live_asound();
    if (!asound_probe.has_hw_card()) {
        if (out_errno) *out_errno = ENOENT;
        {
            std::lock_guard<std::mutex> lk(stat_mu_);
            capture_backend_ = "alsa_unavailable";
            capture_error_ = "no_pcm_device";
            pcm_card_present_ = false;
            hw_card_index_ = -1;
            cards_summary_ = asound_probe.cards_summary;
            aaudio_capture_error_ = aaudio_err;
            capture_error_detail_ = "AMLAUGESOUND card absent (cards=" + asound_probe.cards_summary + ")" +
                                    (aaudio_err.empty() ? "" : "; aaudio: " + aaudio_err);
        }
        static auto last_missing_log = std::chrono::steady_clock::time_point::min();
        const auto log_now = std::chrono::steady_clock::now();
        if (log_now - last_missing_log >= std::chrono::seconds(15)) {
            last_missing_log = log_now;
            LOGW("AudioEngine", "No hardware ALSA card found for capture (cards=%s, aaudio=%s)",
                 asound_probe.cards_summary.c_str(), aaudio_err.c_str());
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        return false;
    }

    const int hw_card = asound_probe.hw_card_index();
    const int force_dev = (capture_mode == "alsa_pcm1") ? 1 : -1;
    const auto candidates = hw::select_capture_pcm_candidates(asound_probe.pcm_entries, hw_card, force_dev);

    struct CapAttempt { unsigned int rate; unsigned int ch; int fmt; };
    const CapAttempt attempts[] = {
        // Station Midi PDM array is native 96 kHz (4 mics, S16/S32); try it first.
        {96000, 4,  SNDRV_PCM_FORMAT_S16_LE},
        {96000, 4,  SNDRV_PCM_FORMAT_S32_LE},
        {96000, 8,  SNDRV_PCM_FORMAT_S16_LE},
        {96000, 8,  SNDRV_PCM_FORMAT_S32_LE},
        {96000, 16, SNDRV_PCM_FORMAT_S16_LE},
        {96000, 16, SNDRV_PCM_FORMAT_S32_LE},
        {48000, 16, SNDRV_PCM_FORMAT_S16_LE},
        {48000, 8,  SNDRV_PCM_FORMAT_S16_LE},
        {48000, 4,  SNDRV_PCM_FORMAT_S16_LE},
        {48000, 2,  SNDRV_PCM_FORMAT_S16_LE},
        {16000, 16, SNDRV_PCM_FORMAT_S16_LE},
        {16000, 8,  SNDRV_PCM_FORMAT_S16_LE},
        {16000, 2,  SNDRV_PCM_FORMAT_S16_LE},
        {48000, 16, SNDRV_PCM_FORMAT_S32_LE},
        {48000, 8,  SNDRV_PCM_FORMAT_S32_LE},
        {48000, 4,  SNDRV_PCM_FORMAT_S32_LE},
        {48000, 2,  SNDRV_PCM_FORMAT_S32_LE},
    };

    int fd = -1;
    unsigned int rate = 48000;
    unsigned int ch = 16;
    int pcm_fmt = SNDRV_PCM_FORMAT_S16_LE;
    unsigned int period = 1024;
    std::string opened_dev;
    int primary_err = 0;
    bool saw_busy = false;
    std::string first_stage_err;
    const bool muted_now = mic_muted();

    auto probe_candidate_live = [&](int cfd, unsigned int p_ch, int p_fmt, unsigned int p_per,
                                    int& out_max_abs, int& out_frozen) -> bool {
        if (muted_now) return true;
        CaptureSignalMonitor probe_mon;
        std::vector<int16_t> pbuf(static_cast<size_t>(p_per) * p_ch);
        std::vector<int32_t> praw32((p_fmt == SNDRV_PCM_FORMAT_S32_LE) ? (static_cast<size_t>(p_per) * p_ch) : 0);
        int read_periods = 0;
        out_max_abs = 0;
        for (int tries = 0; tries < 12 && read_periods < 8; ++tries) {
            if (!running_.load() || !capture_enabled_.load() || reopen_capture_.load()) break;
            struct snd_xferi xfer {};
            xfer.buf = (p_fmt == SNDRV_PCM_FORMAT_S32_LE) ? static_cast<void*>(praw32.data()) : static_cast<void*>(pbuf.data());
            xfer.frames = p_per;
            if (ioctl(cfd, SNDRV_PCM_IOCTL_READI_FRAMES, &xfer) < 0) {
                if (errno == EINTR) continue;
                if (errno == EPIPE || errno == ESTRPIPE) {
                    if (errno == ESTRPIPE) ioctl(cfd, SNDRV_PCM_IOCTL_RESUME);
                    ioctl(cfd, SNDRV_PCM_IOCTL_PREPARE);
                    ioctl(cfd, SNDRV_PCM_IOCTL_START);
                    continue;
                }
                break;
            }
            if (xfer.result <= 0) continue;
            const size_t got_frames = static_cast<size_t>(xfer.result);
            const size_t nsamp = std::min(pbuf.size(), got_frames * p_ch);
            if (p_fmt == SNDRV_PCM_FORMAT_S32_LE) {
                for (size_t i = 0; i < nsamp; ++i) pbuf[i] = static_cast<int16_t>(praw32[i] >> 16);
            }
            const CaptureChunkStats st = inspect_capture_chunk(pbuf.data(), nsamp);
            if (st.max_abs > out_max_abs) out_max_abs = st.max_abs;
            probe_mon.feed(st, false);
            ++read_periods;
        }
        out_frozen = probe_mon.consecutive_frozen_chunks;
        if (read_periods < 4) return true; // Not enough periods to conclude dead.
        const bool dead_flat = (probe_mon.consecutive_flat_chunks >= read_periods);
        const bool frozen = (probe_mon.consecutive_frozen_chunks >= read_periods);
        return !dead_flat && !frozen;
    };

    for (size_t cand_idx = 0; cand_idx < candidates.size(); ++cand_idx) {
        const auto& cand = candidates[cand_idx];
        const bool has_fallback_cand = (cand_idx + 1 < candidates.size());
        int busy_grace_tries = 0;
        for (size_t att_idx = 0; att_idx < sizeof(attempts) / sizeof(attempts[0]); ++att_idx) {
            const auto& att = attempts[att_idx];
            unsigned int try_per = (att.rate >= 48000) ? 1024u : 512u;
            std::string stage_err;
            errno = 0;
            int cand_fd = open_alsa_pcm(cand.dev_path.c_str(), true, att.rate, att.ch, att.fmt,
                                        try_per, 4, &try_per, &stage_err);
            if (cand_fd >= 0) {
                int p_max = 0;
                int p_frozen = 0;
                const bool should_probe = !muted_now && (has_fallback_cand || saw_busy);
                if (should_probe && !probe_candidate_live(cand_fd, att.ch, att.fmt, try_per, p_max, p_frozen)) {
                    LOGW("AudioEngine", "ALSA candidate %s (%u Hz, %u ch) produced dead/frozen PCM (max_abs=%d, frozen=%d); trying next device",
                         cand.dev_path.c_str(), att.rate, att.ch, p_max, p_frozen);
                    if (first_stage_err.empty()) {
                        first_stage_err = cand.dev_path + " dead/frozen PCM";
                    }
                    if (primary_err == 0) primary_err = saw_busy ? EBUSY : EIO;
                    ioctl(cand_fd, SNDRV_PCM_IOCTL_DROP);
                    ::close(cand_fd);
                    break; // Skip remaining formats on this dead PCM node; move to next candidate (e.g. D1c).
                }
                fd = cand_fd;
                rate = att.rate;
                ch = att.ch;
                pcm_fmt = att.fmt;
                period = try_per;
                opened_dev = cand.dev_path;
                break;
            }
            const int e = errno ? errno : EIO;
            if ((e == EBUSY || e == EAGAIN) && att_idx == 0 && busy_grace_tries < 2 &&
                running_.load() && capture_enabled_.load() && !reopen_capture_.load()) {
                ++busy_grace_tries;
                std::this_thread::sleep_for(std::chrono::milliseconds(160));
                errno = 0;
                cand_fd = open_alsa_pcm(cand.dev_path.c_str(), true, att.rate, att.ch, att.fmt,
                                        try_per, 4, &try_per, &stage_err);
                if (cand_fd >= 0) {
                    --att_idx;
                    ::close(cand_fd);
                    continue;
                }
            }
            if (first_stage_err.empty() && !stage_err.empty()) {
                first_stage_err = stage_err;
            }
            if (e == EBUSY || e == EAGAIN) {
                saw_busy = true;
                if (primary_err == 0) primary_err = e;
                if (first_stage_err.empty()) first_stage_err = stage_err;
                break; // Device is held exclusively (e.g. audioserver); move to next PCM device candidate.
            }
            if (e == ENOENT || e == ENODEV || e == ENXIO) {
                if (primary_err == 0) primary_err = e;
                break; // Device node does not exist; try next candidate node.
            }
            if (e == EACCES || e == EPERM) {
                if (primary_err == 0) primary_err = e;
                break;
            }
            if (primary_err == 0) primary_err = e;
        }
        if (fd >= 0) break;
    }

    if (fd < 0) {
        const int err = saw_busy ? EBUSY : (primary_err ? primary_err : ENOENT);
        if (out_errno) *out_errno = err;
        std::string cards_sum = asound_probe.cards_summary;
        int cur_idx = hw_card;
        const bool card_present = check_pcm_card_present(&cards_sum, &cur_idx);
        const std::string holder = saw_busy ? find_alsa_capture_holder(cur_idx, static_cast<int64_t>(::getpid())) : "";
        {
            std::lock_guard<std::mutex> lk(stat_mu_);
            capture_backend_ = "alsa_unavailable";
            capture_error_ = capture_error_code(err);
            capture_busy_holder_ = holder;
            pcm_card_present_ = card_present;
            hw_card_index_ = cur_idx;
            cards_summary_ = cards_sum;
            aaudio_capture_error_ = aaudio_err;
            capture_error_detail_ = first_stage_err;
            if (!holder.empty()) {
                if (!capture_error_detail_.empty()) capture_error_detail_ += "; ";
                capture_error_detail_ += "holder: " + holder;
            }
            if (!aaudio_err.empty()) {
                if (!capture_error_detail_.empty()) capture_error_detail_ += "; ";
                capture_error_detail_ += "aaudio: " + aaudio_err;
            }
        }
        LOGW("AudioEngine", "Direct ALSA capture unavailable on card %d (%s%s%s), retrying",
             hw_card, first_stage_err.c_str(), holder.empty() ? "" : ", holder=", holder.c_str());
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        return false;
    }
    if (out_errno) *out_errno = 0;

    mono48k_rem_.clear();
    out16k_acc_.clear();
    raw16_acc_.clear();
    out16k_head_ = 0;
    resamp_phase_ = 0.0;
    ref_resamp_phase_ = 0.0;
    dc_prev_x_.fill(0.0);
    dc_prev_y_.fill(0.0);
    pre_emph_x_ = 0.0f;
    agc_gain_ = 1.4f;
    prev_applied_gain_ = 1.4f;
    agc_noise_floor_ = 55.0f;
    agc_hold_frames_ = 0;
    cap_warmup_frames_ = 18; // ~380 ms for PDM DC offset transient to settle
    reset_capture_dsp();
    mic_spec_zero_sent_ = false;

    const std::string backend_tag =
        "alsa_" + std::to_string(ch) + "ch_" + std::to_string(rate / 1000) + "k";
    {
        std::lock_guard<std::mutex> lk(stat_mu_);
        capture_backend_ = backend_tag;
        capture_error_.clear();
        capture_error_detail_.clear();
        capture_busy_holder_.clear();
        aaudio_capture_error_ = aaudio_err;
        pcm_card_present_ = true;
        hw_card_index_ = hw_card;
        cards_summary_ = asound_probe.cards_summary;
    }
    active_sample_rate_.store(rate);
    active_channels_.store(static_cast<int>(ch));
    LOGI("AudioEngine", "Raw ALSA %u-ch capture started (%s, %u Hz, fmt=%s, period=%u)",
         ch, opened_dev.c_str(), rate, pcm_fmt == SNDRV_PCM_FORMAT_S32_LE ? "S32" : "S16", period);

    const auto retry_at = (retry_after_seconds > 0)
        ? (std::chrono::steady_clock::now() + std::chrono::seconds(retry_after_seconds))
        : std::chrono::steady_clock::time_point::max();

    std::vector<int16_t> buf(static_cast<size_t>(period) * ch);
    std::vector<int32_t> raw32(pcm_fmt == SNDRV_PCM_FORMAT_S32_LE ? (static_cast<size_t>(period) * ch) : 0);
    CaptureSignalMonitor alsa_mon;
    CaptureReadGuard reads;
    int read_error = 0;
    bool alsa_dead_abort = false;
    while (running_.load() && capture_enabled_.load() && !mic_muted() && !reopen_capture_.load()) {
        if (std::chrono::steady_clock::now() >= retry_at && !room_.active(steady_now_ms()) && input_retry_allowed()) {
            LOGI("AudioEngine", "Retrying Yandex VQE after using the ALSA input");
            break;
        }
        struct snd_xferi xfer {};
        xfer.buf = (pcm_fmt == SNDRV_PCM_FORMAT_S32_LE) ? static_cast<void*>(raw32.data()) : static_cast<void*>(buf.data());
        xfer.frames = period;
        const int rc = ioctl(fd, SNDRV_PCM_IOCTL_READI_FRAMES, &xfer);
        const int err = reads.inspect(xfer.result, rc < 0 ? errno : 0, period);
        if (err == EINTR) continue;
        if (err != 0) {
            if ((err == EPIPE || err == ESTRPIPE) && reads.can_restart()) {
                if (err == ESTRPIPE && ioctl(fd, SNDRV_PCM_IOCTL_RESUME) == 0) continue;
                if (ioctl(fd, SNDRV_PCM_IOCTL_PREPARE) == 0 && ioctl(fd, SNDRV_PCM_IOCTL_START) == 0) continue;
                read_error = errno;
            } else {
                read_error = err;
            }
            LOGW("AudioEngine", "ALSA read error: %s", strerror(read_error));
            break;
        }
        if (xfer.result == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        if (xfer.result > 0) {
            const size_t got_frames = static_cast<size_t>(xfer.result);
            const size_t n_samp = std::min(buf.size(), got_frames * ch);
            if (pcm_fmt == SNDRV_PCM_FORMAT_S32_LE) {
                for (size_t i = 0; i < n_samp; ++i) {
                    buf[i] = static_cast<int16_t>(raw32[i] >> 16);
                }
            }
            const CaptureChunkStats st = inspect_capture_chunk(buf.data(), n_samp);
            if (alsa_mon.feed(st, mic_muted())) {
                if (out_live_audio) *out_live_audio = true;
                std::lock_guard<std::mutex> lk(stat_mu_);
                capture_error_.clear();
                capture_error_detail_.clear();
            }
            if (alsa_mon.dead_raw_alsa()) {
                LOGW("AudioEngine",
                     "Raw ALSA capture %s produced flat/frozen PCM (%d flat, %d frozen); aborting to recover",
                     opened_dev.c_str(), alsa_mon.consecutive_flat_chunks, alsa_mon.consecutive_frozen_chunks);
                alsa_dead_abort = true;
                break;
            }
            // Direct ALSA already exposes the microphone array before AEC.
            if (room_.preparing(steady_now_ms()) &&
                alsa_mon.consecutive_live_chunks >= CaptureSignalMonitor::kHealthyThreshold) start_room_tone();
            process_frame(buf.data(), got_frames, static_cast<int>(ch), static_cast<int>(rate), CaptureFrameSource::Alsa);
        }
    }

    ioctl(fd, SNDRV_PCM_IOCTL_DROP);
    ::close(fd);
    active_channels_.store(0);
    if (alsa_dead_abort || read_error) {
        room_.input_failed();
        const int err = alsa_dead_abort ? EIO : read_error;
        if (out_errno) *out_errno = err;
        if (out_live_audio) *out_live_audio = false;
        std::lock_guard<std::mutex> lk(stat_mu_);
        capture_error_ = capture_error_code(err);
        capture_error_detail_ = alsa_dead_abort ? "ALSA: flat/frozen PCM" : std::string("ALSA read: ") + strerror(err);
        return false;
    }
    return true;
}

void AudioEngine::capture_loop() {
    bool prefer_alsa_after_silence = false;
    bool alsa_pinned_after_vqe_failure = false;
    bool prev_alsa_was_live = false;
    int vqe_silence_streak = 0;
    int alsa_short_retries = 0;
    int dead_capture_streak = 0;
    bool boot_race_hal_recovered = false;
    std::string last_vqe_silence_err;
    AudioRecoveryTracker recovery_tracker;

    auto wait_retry_ms = [&](int total_ms) {
        int left = total_ms;
        while (left > 0 && running_.load() && capture_enabled_.load() && !mic_muted() && !reopen_capture_.load()) {
            const int step = std::min(left, 100);
            std::this_thread::sleep_for(std::chrono::milliseconds(step));
            left -= step;
        }
    };

    auto trigger_hal_recovery_if_needed = [&](CaptureFailureKind kind) {
        const bool triggered = recovery_tracker.record_failure(
            kind, check_pcm_card_present(), capture_enabled_.load(),
            mic_muted(), is_android_boot_completed(), steady_now_ms());
        hal_recovery_exhausted_.store(recovery_tracker.recovery_exhausted());
        hal_recovery_gave_up_.store(recovery_tracker.recovery_gave_up());
        if (triggered) {
            hal_recoveries_.fetch_add(1);
            LOGW("AudioEngine", "Android audio HAL/audioserver wedged on hardware card; triggering clean recovery (#%d)",
                 hal_recoveries_.load());
            if (hal_recover_cb_) {
                hal_recover_cb_();
            }
        }
    };

    int stock_vqe_startup_failures = 0;
    bool stock_vqe_runtime_fallback = false;

    while (running_.load()) {
        if (manual_recovery_requested_.exchange(false)) {
            recovery_tracker.reset_backoff();
            hal_recovery_exhausted_.store(false);
            hal_recovery_gave_up_.store(false);
            stock_vqe_startup_failures = 0;
            stock_vqe_runtime_fallback = false;
        }
        if (reopen_capture_.exchange(false)) {
            prefer_alsa_after_silence = false;
            alsa_pinned_after_vqe_failure = false;
            prev_alsa_was_live = false;
            vqe_silence_streak = 0;
            alsa_short_retries = 0;
            dead_capture_streak = 0;
            stock_vqe_startup_failures = 0;
            stock_vqe_runtime_fallback = false;
            last_vqe_silence_err.clear();
        }
        if (!capture_enabled_.load() || mic_muted()) {
            const bool muted_pause = mic_muted();
            {
                std::lock_guard<std::mutex> lk(stat_mu_);
                capture_backend_ = muted_pause ? "paused_muted" : "paused_for_app";
            }
            active_channels_.store(0);
            if (stock_spotter_ready_.exchange(false) && native_spotter_status_cb_) {
                native_spotter_status_cb_(false);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            continue;
        }

        std::string mode;
        {
            std::lock_guard<std::mutex> lk(cfg_mu_);
            mode = cfg_.capture_mode;
        }
        if (mode == "stock_vqe" && !stock_vqe_runtime_fallback) {
            auto keep = [&] {
                return running_.load() && capture_enabled_.load() && !mic_muted() && !reopen_capture_.load();
            };
            reset_capture_dsp();
            cap_warmup_frames_ = 8;
            bool emitted_any = false;
            try {
                StockVqeCapture stock;
                stock.run(keep, [&](const int16_t* data, size_t count, float feedback_rms) {
                    emitted_any = true;
                    stock_vqe_startup_failures = 0;
                    const bool sp_ready = stock.spotter_ready();
                    if (stock_spotter_ready_.exchange(sp_ready) != sp_ready && native_spotter_status_cb_) {
                        native_spotter_status_cb_(sp_ready);
                    }
                    stock_feedback_rms_.store(feedback_rms);
                    active_sample_rate_.store(16000);
                    active_channels_.store(1);
                    {
                        std::lock_guard<std::mutex> lk(stat_mu_);
                        capture_backend_ = "stock_yandex_vqe_7mic_hwref";
                        capture_error_.clear();
                        capture_error_detail_.clear();
                    }
                    process_frame(data, count, 1, 16000, CaptureFrameSource::StockVqe);
                }, [&] {
                    stock_spotter_detections_.fetch_add(1);
                    if (keep() && native_wake_cb_) native_wake_cb_();
                });
            } catch (const std::exception& e) {
                LOGE("AudioEngine", "Native stock VQE: %s", e.what());
                std::lock_guard<std::mutex> lk(stat_mu_);
                capture_backend_ = "stock_vqe_error";
                capture_error_ = "stock_vqe_failed";
                capture_error_detail_ = e.what();
                if (!emitted_any && ++stock_vqe_startup_failures >= 3) {
                    stock_vqe_runtime_fallback = true;
                    LOGW("AudioEngine", "Stock VQE failed %d times at startup; falling back to AAudio VQE so microphone stays live",
                         stock_vqe_startup_failures);
                }
            }
            active_channels_.store(0);
            if (stock_spotter_ready_.exchange(false) && native_spotter_status_cb_) {
                native_spotter_status_cb_(false);
            }
            stock_feedback_rms_.store(0.0f);
            if (!stock_vqe_runtime_fallback && keep()) wait_retry_ms(1000);
            continue;
        }
        if (mode == "stock_vqe" && stock_vqe_runtime_fallback) {
            mode = "aaudio";
        }
        if (mode == "alsa_16ch" || mode == "alsa_pcm1" || alsa_pinned_after_vqe_failure) {
            int alsa_err = 0;
            bool alsa_live = false;
            const bool alsa_ok = run_alsa_capture_session(0, &alsa_err, last_vqe_silence_err, mode, &alsa_live);
            if (alsa_ok && alsa_live) {
                recovery_tracker.on_healthy_audio();
                hal_recovery_exhausted_.store(false);
                hal_recovery_gave_up_.store(false);
            } else if (!alsa_ok && alsa_err != 0) {
                // A failed automatic fallback must not pin us to a dead PCM device.
                alsa_pinned_after_vqe_failure = false;
                prev_alsa_was_live = false;
                trigger_hal_recovery_if_needed(classify_capture_errno(alsa_err));
            }
            if (running_.load() && capture_enabled_.load() && !reopen_capture_.load() && !alsa_ok) {
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
            }
            continue;
        }

        if (prefer_alsa_after_silence) {
            const auto started = std::chrono::steady_clock::now();
            int alsa_err = 0;
            bool alsa_live = false;
            const bool alsa_ok = run_alsa_capture_session(kVqeRetrySeconds, &alsa_err, last_vqe_silence_err, mode, &alsa_live);
            prev_alsa_was_live = alsa_ok && alsa_live;
            if (prev_alsa_was_live) {
                dead_capture_streak = 0;
                recovery_tracker.on_healthy_audio();
                hal_recovery_exhausted_.store(false);
                hal_recovery_gave_up_.store(false);
            }
            if (!running_.load() || !capture_enabled_.load() || mic_muted() || reopen_capture_.load()) continue;
            if (std::chrono::steady_clock::now() - started >= std::chrono::seconds(kVqeRetrySeconds - 2)) {
                // Recovery window finished; return to AAudio GENERIC (YandexVQE).
                prefer_alsa_after_silence = false;
                alsa_short_retries = 0;
                continue;
            }
            if (!alsa_live) {
                dead_capture_streak = std::min(dead_capture_streak + 1, 10);
            }
            if (++alsa_short_retries < 3) {
                const int backoff_ms = alsa_live ? 250 : std::min(15000, 500 * (1 << std::min(dead_capture_streak, 5)));
                wait_retry_ms(backoff_ms);
                continue;
            }
            prefer_alsa_after_silence = false;
            alsa_short_retries = 0;
            if (!alsa_ok && alsa_err != 0) {
                const CaptureFailureKind fk = (classify_capture_errno(alsa_err) == CaptureFailureKind::Busy)
                                                  ? CaptureFailureKind::DigitalSilenceBusy
                                                  : classify_capture_errno(alsa_err);
                trigger_hal_recovery_if_needed(fk);
            }
            if (!alsa_live) {
                wait_retry_ms(std::min(30000, 1000 * (1 << std::min(dead_capture_streak, 5))));
            }
        }

        AAudioStream* stream = nullptr;
        const bool room_input = room_.preparing(steady_now_ms());
        // Prioritize GENERIC preset (stream type="mic" in /vendor/etc/audio_effects.xml) FIRST:
        // it attaches hardware-calibrated 7-mic YandexVQE (libyandexvqe.so) in audioserver and stays
        // active continuously, whereas VOICE_RECOGNITION skips YandexVQE and is silenced at ~33s.
        struct TryCfg { int ch; int rate; int32_t preset; const char* tag; };
        const bool prec_room = room_input && precision_room_mode_.load();
        const TryCfg attempts[] = {
            {1, 16000, AAUDIO_INPUT_PRESET_GENERIC, "aaudio_1ch_16k_vqe"},
            {1, 48000, AAUDIO_INPUT_PRESET_GENERIC, "aaudio_1ch_48k_vqe"},
            {1, prec_room ? 48000 : 16000, AAUDIO_INPUT_PRESET_VOICE_RECOGNITION, prec_room ? "aaudio_1ch_48k_voicerec" : "aaudio_1ch_16k_voicerec"},
            {1, prec_room ? 16000 : 48000, AAUDIO_INPUT_PRESET_VOICE_RECOGNITION, prec_room ? "aaudio_1ch_16k_voicerec" : "aaudio_1ch_48k_voicerec"},
            {1, 16000, -1, "aaudio_1ch_16k"},
        };

        const char* opened_tag = "unknown";
        bool preferred_input = false;
        std::string last_aaudio_err;
        for (const auto& a : attempts) {
            if (room_input && a.preset != AAUDIO_INPUT_PRESET_VOICE_RECOGNITION) continue;
            if (!running_.load() || !capture_enabled_.load() || mic_muted() || reopen_capture_.load()) break;
            std::string aa_err;
            stream = open_aaudio_input(a.ch, a.rate, a.preset, &aa_err);
            if (!stream) {
                if (last_aaudio_err.empty() && !aa_err.empty()) last_aaudio_err = aa_err;
                continue;
            }
            if (!running_.load() || !capture_enabled_.load() || mic_muted() || reopen_capture_.load() ||
                (room_input && !room_.preparing(steady_now_ms()))) {
                g_aa.stream_close(stream);
                stream = nullptr;
                break;
            }
            const aaudio_result_t result = g_aa.stream_requestStart(stream);
            if (result != AAUDIO_OK) {
                last_aaudio_err = format_aaudio_fail("requestStart", result);
                LOGW("AudioEngine", "Cannot start %s (%s), trying the next input", a.tag, g_aa.err_str(result));
                g_aa.stream_close(stream);
                stream = nullptr;
                continue;
            }
            opened_tag = a.tag;
            preferred_input = a.preset == AAUDIO_INPUT_PRESET_GENERIC;
            {
                std::lock_guard<std::mutex> lk(stat_mu_);
                capture_backend_ = a.tag;
                aaudio_capture_error_.clear();
            }
            break;
        }

        if (!stream) {
            if (room_input) {
                // Calibration is optional. Failure of its temporary preset
                // must never restart the audio HAL or pin a fallback input.
                room_.input_failed();
                continue;
            }
            if (!running_.load() || !capture_enabled_.load() || mic_muted() || reopen_capture_.load()) continue;
            const auto card_probe = hw::probe_live_asound();
            if (!boot_race_hal_recovered && card_probe.has_hw_card() && card_probe.hw_card_index() > 0 &&
                is_android_boot_completed() && !mic_muted() && hal_recover_cb_) {
                boot_race_hal_recovered = true;
                hal_recoveries_.fetch_add(1);
                LOGW("AudioEngine",
                     "Hardware card '%s' is at non-zero index %d (cards=%s) and AAudio failed (%s); restarting audio HAL once so audioserver binds it",
                     card_probe.hw_card->id.c_str(), card_probe.hw_card_index(),
                     card_probe.cards_summary.c_str(), last_aaudio_err.c_str());
                hal_recover_cb_();
                continue;
            }

            {
                std::lock_guard<std::mutex> lk(stat_mu_);
                capture_backend_ = "alsa_fallback";
                aaudio_capture_error_ = last_aaudio_err;
            }
            LOGW("AudioEngine", "Cannot open AAudio capture stream (%s), trying direct ALSA fallback...",
                 last_aaudio_err.c_str());
            // Give audioserver/AudioFlinger time to close HAL input handles after failed AAudio teardown.
            std::this_thread::sleep_for(std::chrono::milliseconds(220));
            int alsa_err = 0;
            bool alsa_live = false;
            const bool alsa_ok = run_alsa_capture_session(kVqeRetrySeconds, &alsa_err, last_aaudio_err, mode, &alsa_live);
            prev_alsa_was_live = alsa_ok && alsa_live;
            if (prev_alsa_was_live) {
                recovery_tracker.on_healthy_audio();
                hal_recovery_exhausted_.store(false);
                hal_recovery_gave_up_.store(false);
            } else if (!alsa_ok) {
                trigger_hal_recovery_if_needed(classify_capture_errno(alsa_err));
            }
            if (!capture_enabled_.load() || reopen_capture_.load() || !running_.load()) continue;
            std::this_thread::sleep_for(std::chrono::milliseconds(1000));
            continue;
        }

        mono48k_rem_.clear();
        out16k_acc_.clear();
        raw16_acc_.clear();
        out16k_head_ = 0;
        resamp_phase_ = 0.0;
        ref_resamp_phase_ = 0.0;
        dc_prev_x_.fill(0.0);
        dc_prev_y_.fill(0.0);
        pre_emph_x_ = 0.0f;
        agc_gain_ = 1.4f;
        prev_applied_gain_ = 1.4f;
        agc_noise_floor_ = 120.0f;
        agc_hold_frames_ = 0;
        cap_warmup_frames_ = 8; // ~160 ms skip HAL initial transient spike
        reset_capture_dsp();
        mic_spec_zero_sent_ = false;

        int32_t rate = g_aa.stream_getSampleRate(stream);
        int32_t ch = g_aa.stream_getChannelCount(stream);
        active_sample_rate_.store(rate);
        active_channels_.store(ch);

        LOGI("AudioEngine", "Capture started (%s, %d Hz, %d ch)", opened_tag, rate, ch);
        int32_t chunk_frames = std::max<int32_t>(160, rate / 50); // 20 ms
        std::vector<int16_t> buf(static_cast<size_t>(chunk_frames) * ch);
        CaptureSignalMonitor aa_mon;
        int room_warmup = 0;
        bool try_alsa_on_silence = false;
        std::string stall_reason;
        const auto retry_at = std::chrono::steady_clock::now() + std::chrono::seconds(kVqeRetrySeconds);

        while (running_.load() && capture_enabled_.load() && !mic_muted() && !reopen_capture_.load()) {
            // Only a short VOICE_RECOGNITION session skips the station's
            // YandexVQE echo suppression. Close it immediately on completion,
            // cancellation or timeout, then resume normal input selection.
            if (room_input != room_.active(steady_now_ms())) break;
            if (!preferred_input && std::chrono::steady_clock::now() >= retry_at && input_retry_allowed()) {
                LOGI("AudioEngine", "Retrying Yandex VQE after using %s", opened_tag);
                break;
            }
            aaudio_result_t n = g_aa.stream_read(stream, buf.data(), chunk_frames, 200000000LL);
            if (n > 0) {
                const size_t nsamples = static_cast<size_t>(n) * static_cast<size_t>(ch);
                const CaptureChunkStats st = inspect_capture_chunk(buf.data(), nsamples);
                if (aa_mon.feed(st, mic_muted())) {
                    vqe_silence_streak = 0;
                    dead_capture_streak = 0;
                    last_vqe_silence_err.clear();
                    recovery_tracker.on_healthy_audio();
                    hal_recovery_exhausted_.store(false);
                    hal_recovery_gave_up_.store(false);
                    std::lock_guard<std::mutex> lk(stat_mu_);
                    capture_error_.clear();
                    capture_error_detail_.clear();
                    capture_busy_holder_.clear();
                    aaudio_capture_error_.clear();
                    pcm_card_present_ = true;
                }
                if (aa_mon.stalled_aaudio()) {
                    stall_reason = (aa_mon.consecutive_frozen_chunks >= CaptureSignalMonitor::kDefaultZeroOrFrozenLimit)
                                       ? (std::string(opened_tag) + ": frozen PCM buffer")
                                       : (std::string(opened_tag) + ": 75 zero chunks");
                    LOGW("AudioEngine",
                         "Capture stream %s stalled (zero=%d, frozen=%d chunks, max_abs=%d); recovering via ALSA/reopen",
                         opened_tag, aa_mon.consecutive_zero_chunks, aa_mon.consecutive_frozen_chunks, st.max_abs);
                    try_alsa_on_silence = true;
                    break;
                }
                if (room_input) {
                    if (!room_.active(steady_now_ms())) break;
                    if (room_.preparing(steady_now_ms())) {
                        last_capture_ms_.store(steady_now_ms());
                        room_warmup += n;
                        if (room_warmup >= rate / 5 &&
                            aa_mon.consecutive_live_chunks >= CaptureSignalMonitor::kHealthyThreshold)
                            start_room_tone();
                        continue;
                    }
                }
                process_frame(buf.data(), static_cast<size_t>(n), ch, rate,
                              preferred_input ? CaptureFrameSource::AAudioVqe : CaptureFrameSource::AAudioRaw,
                              room_input);
            } else if (n == 0) {
                const CaptureChunkStats empty_st{};
                aa_mon.feed(empty_st, mic_muted());
                if (aa_mon.stalled_aaudio()) {
                    stall_reason = std::string(opened_tag) + ": 0 frames repeatedly";
                    LOGW("AudioEngine", "Capture stream %s returned 0 frames repeatedly; recovering", opened_tag);
                    try_alsa_on_silence = true;
                    break;
                }
            } else if (n < 0) {
                LOGW("AudioEngine", "AAudio read disconnected (%d: %s), reopening", n, g_aa.err_str(n));
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                break;
            }
        }

        g_aa.stream_requestStop(stream);
        g_aa.stream_close(stream);
        active_channels_.store(0);
        if (room_input) {
            room_.input_failed(); // No effect on completed or cancelled measurements.
            continue;
        }
        if (try_alsa_on_silence && running_.load() && capture_enabled_.load() && !mic_muted() && !reopen_capture_.load()) {
            dead_capture_streak = std::min(dead_capture_streak + 1, 10);
            const int stall_wait_ms = (dead_capture_streak <= 1) ? 220 : std::min(15000, 500 * (1 << std::min(dead_capture_streak, 5)));
            wait_retry_ms(stall_wait_ms);
            ++vqe_silence_streak;
            last_vqe_silence_err = stall_reason;
            if (prev_alsa_was_live && vqe_silence_streak >= 2) {
                alsa_pinned_after_vqe_failure = true;
                prefer_alsa_after_silence = false;
                LOGW("AudioEngine",
                     "AAudio capture stalled %d times (%s) while direct ALSA is live; pinning direct ALSA capture",
                     vqe_silence_streak, stall_reason.c_str());
            } else {
                prefer_alsa_after_silence = true;
            }
        }
    }
}

void AudioEngine::set_first_sound_cb(FirstSoundCallback cb) {
    std::lock_guard<std::mutex> lk(ws_cb_mu_);
    first_sound_cb_ = std::move(cb);
}

void AudioEngine::play_pcm(const int16_t* samples, size_t frame_count, int sample_rate, int channels,
                           bool hold, uint32_t hold_id, bool clocked, int64_t room_session, bool assistant) {
    if (!samples || frame_count == 0 || sample_rate <= 0 || channels <= 0) return;

    FirstSoundCallback first_sound;
    {
        std::lock_guard<std::mutex> lk(ws_cb_mu_);
        first_sound = first_sound_cb_;
    }
    if (first_sound) first_sound();

    PlayChunk chunk;
    chunk.room_session = room_session;
    chunk.assistant = assistant;
    chunk.hold = hold;
    chunk.hold_id = hold_id; // tagged replies are counted even when hold is off
    chunk.clocked = clocked;

    // Drop overflowing clocked chunks BEFORE acquiring dsp_play_mu_ so dropped ConnectRoom
    // frames never burn CPU or corrupt stateful Pro-C 2 / Pro-L 2 / resampler history.
    if (clocked) {
        std::lock_guard<std::mutex> lk(play_mu_);
        if (play_q_.size() >= 2) return;
    }

    StudioDspConfig sdsp;
    {
        std::lock_guard<std::mutex> lk(studio_dsp_mu_);
        sdsp = studio_dsp_cfg_;
    }

    bool playback_was_idle = false;
    {
        std::lock_guard<std::mutex> lk(play_mu_);
        playback_was_idle = !playing_active_.load() && !playback_chunk_in_flight_ && play_q_.empty();
    }

    uint64_t cur_epoch = 0;
    {
        std::lock_guard<std::mutex> dlk(dsp_play_mu_);
        cur_epoch = playback_epoch_.load();
        if (cur_epoch != play_dsp_epoch_ || (room_session < 0 && playback_was_idle)) {
            play_resampler_.reset();
            play_resampler_oneshot_.reset();
            eq16_.reset();
            pro_c2_.reset();
            pro_l2_.reset();
            play_dsp_epoch_ = cur_epoch;
        }
        // Separate streamed (hold_id != 0 / clocked) vs one-shot chime resampler state so
        // interleaved 48 kHz system chimes never wipe 24 kHz TTS filter history mid-sentence.
        const bool is_streamed = (hold_id != 0) || clocked;
        auto& resampler = is_streamed ? play_resampler_ : play_resampler_oneshot_;
        // Pure f64 32-tap Kaiser-sinc polyphase resampling (alias-free, click-free across chunks)
        resampler.process_to_48k(samples, frame_count, sample_rate, channels,
                                 play_dsp_l_, play_dsp_r_, room_session < 0 && is_streamed);
        const size_t out_frames = play_dsp_l_.size();
        chunk.samples_48k_stereo.resize(out_frames * 2);

        const bool apply_eq16 = (room_session < 0) && sdsp.eq16_enabled;
        if (apply_eq16) {
            eq16_.configure(sdsp.eq16_bands, 2.1, 48000.0);
        }
        const bool run_eq16 = apply_eq16 && eq16_.has_active_bands();
        if (run_eq16 != play_dsp_eq16_was_on_) {
            eq16_.reset();
            play_dsp_eq16_was_on_ = run_eq16;
        }
        const bool apply_dynamics = (room_session < 0) && (run_eq16 || sdsp.pro_c2_enabled || sdsp.pro_l2_enabled);
        const bool run_c2 = (room_session < 0) && sdsp.pro_c2_enabled && sdsp.pro_c2_amount > 0.01;
        const bool run_l2 = (room_session < 0) && sdsp.pro_l2_enabled;
        if (run_c2 != play_dsp_c2_was_on_) {
            pro_c2_.reset();
            play_dsp_c2_was_on_ = run_c2;
        }
        if (run_l2 != play_dsp_l2_was_on_) {
            pro_l2_.reset();
            play_dsp_l2_was_on_ = run_l2;
        }
        if (apply_dynamics && out_frames > 0) {
            if (std::abs(sdsp.pre_gain_db) > 0.05) {
                const double pg = std::pow(10.0, std::clamp(sdsp.pre_gain_db, -6.0, 6.0) / 20.0);
                for (size_t i = 0; i < out_frames; ++i) {
                    play_dsp_l_[i] *= pg;
                    play_dsp_r_[i] *= pg;
                }
            }
            if (run_eq16) {
                eq16_.process_stereo(play_dsp_l_.data(), play_dsp_r_.data(), out_frames);
            }
            if (run_c2) {
                const double amt = std::clamp(sdsp.pro_c2_amount, 0.0, 1.0);
                dsp_f64::ProC2Config c2;
                c2.enabled = true;
                c2.style = sdsp.pro_c2_style;
                c2.threshold_db = -10.0 - amt * 16.0;
                c2.ratio = 1.4 + amt * 4.6;
                c2.knee_db = 6.0 + amt * 6.0;
                c2.attack_ms = 14.0 - amt * 8.0;
                c2.release_ms = 160.0 - amt * 50.0;
                c2.auto_release = true;
                c2.sc_hpf_hz = 85.0;
                c2.lookahead_ms = 1.5;
                c2.wet_mix = 1.0;
                c2.auto_makeup = true;
                c2.makeup_db = 0.0;
                pro_c2_.configure(c2);
                pro_c2_.process_stereo(play_dsp_l_.data(), play_dsp_r_.data(), out_frames);
            }
            if (run_l2) {
                dsp_f64::ProL2Config l2;
                l2.enabled = true;
                l2.style = sdsp.pro_l2_style;
                l2.ceiling_dbtp = std::clamp(sdsp.pro_l2_ceiling_dbtp, -6.0, -0.05);
                l2.lookahead_ms = 2.0;
                l2.release_ms = 90.0;
                l2.stereo_link = 1.0;
                l2.oversampling = (sdsp.pro_l2_oversampling >= 8) ? 8 : 4;
                l2.true_peak = sdsp.pro_l2_true_peak;
                pro_l2_.configure(l2);
                pro_l2_.process_stereo(play_dsp_l_.data(), play_dsp_r_.data(), out_frames);
            }
            const auto l2t = pro_l2_.telemetry();
            {
                std::lock_guard<std::mutex> slk(studio_dsp_mu_);
                studio_dsp_tele_.eq16_active = run_eq16;
                studio_dsp_tele_.pro_c2_active = run_c2;
                studio_dsp_tele_.pro_c2_gr_db = run_c2 ? pro_c2_.last_gain_reduction_db() : 0.0;
                studio_dsp_tele_.pro_l2_active = run_l2;
                studio_dsp_tele_.pro_l2_gr_db = run_l2 ? l2t.last_gr_db : 0.0;
                studio_dsp_tele_.pro_l2_true_peak_dbtp = run_l2 ? l2t.max_true_peak_dbtp : -120.0;
                studio_dsp_tele_.pro_l2_momentary_lufs = run_l2 ? l2t.momentary_lufs : -70.0;
                studio_dsp_tele_.pro_l2_short_term_lufs = run_l2 ? l2t.short_term_lufs : -70.0;
            }
        } else if (room_session < 0) {
            std::lock_guard<std::mutex> slk(studio_dsp_mu_);
            studio_dsp_tele_.eq16_active = false;
            studio_dsp_tele_.pro_c2_active = false;
            studio_dsp_tele_.pro_c2_gr_db = 0.0;
            studio_dsp_tele_.pro_l2_active = false;
            studio_dsp_tele_.pro_l2_gr_db = 0.0;
            studio_dsp_tele_.pro_l2_true_peak_dbtp = -120.0;
            studio_dsp_tele_.pro_l2_momentary_lufs = -70.0;
            studio_dsp_tele_.pro_l2_short_term_lufs = -70.0;
        }
        // Dedicated assistant TTS gain (keeps system hardware volume untouched while speaking!).
        if (room_session < 0 && hold_id != 0 && !clocked && out_frames > 0) {
            const double tg = tts_gain_.load();
            if (std::abs(tg - 1.0) > 0.01) {
                auto soft_lim = [](double x) -> double {
                    const double ax = std::abs(x);
                    if (ax <= 0.85) return x;
                    const double excess = ax - 0.85;
                    const double out = 0.85 + 0.145 * std::tanh(excess / 0.145);
                    return (x >= 0.0) ? out : -out;
                };
                for (size_t i = 0; i < out_frames; ++i) {
                    play_dsp_l_[i] = soft_lim(play_dsp_l_[i] * tg);
                    play_dsp_r_[i] = soft_lim(play_dsp_r_[i] * tg);
                }
            }
        }
        const bool use_dither = (room_session < 0) && (apply_dynamics || sample_rate != 48000);
        for (size_t i = 0; i < out_frames; ++i) {
            if (use_dither) {
                chunk.samples_48k_stereo[i * 2] = tpdf_dither_.quantize(play_dsp_l_[i]);
                chunk.samples_48k_stereo[i * 2 + 1] = tpdf_dither_.quantize(play_dsp_r_[i]);
            } else {
                chunk.samples_48k_stereo[i * 2] = static_cast<int16_t>(
                    std::clamp<long long>(std::llround(play_dsp_l_[i] * 32768.0), -32768LL, 32767LL));
                chunk.samples_48k_stereo[i * 2 + 1] = static_cast<int16_t>(
                    std::clamp<long long>(std::llround(play_dsp_r_[i] * 32768.0), -32768LL, 32767LL));
            }
        }
        if (room_session < 0 && !clocked && out_frames > 0) {
            StereoTapCallback tap;
            {
                std::lock_guard<std::mutex> tlk(stereo_tap_mu_);
                tap = stereo_tap_cb_;
            }
            if (tap) tap(chunk.samples_48k_stereo.data(), out_frames);
        }
    }

    {
        std::lock_guard<std::mutex> lk(play_mu_);
        // Never resurrect a chunk cancelled by clear_playback_queue() while DSP was executing.
        if (playback_epoch_.load() != cur_epoch) return;
        chunk.epoch = cur_epoch;
        if (clocked && play_q_.size() >= 2) return; // bounded delay, never displace an alert
        while (play_q_.size() >= kMaxPlayQueueChunks) {
            play_q_.pop();
        }
        play_q_.push(std::move(chunk));
    }
    play_cv_.notify_one();
}

bool AudioEngine::start_room_measurement(std::function<bool()> output_allowed, bool precision) {
    const auto now = steady_now_ms();
    if (!running_.load() || mic_muted() || !capture_enabled_.load() ||
        active_channels_.load() <= 0 || now - last_capture_ms_.load() > 750 ||
        is_playback_or_tail_active(800)) return false;

    // Pre-generate BOTH 48 kHz-capture (f2 = 18 kHz) and 16 kHz-capture fallback (f2 = 6.72 kHz)
    // precision sweeps on the HTTP control thread (before capture reopens from 16 kHz VQE -> 48 kHz VoiceRec)
    // so start_room_tone() selects the exact post-reopen capture rate with zero synthesis on cap_thread_.
    std::vector<int16_t> prebuilt_48k_stereo;
    std::vector<int16_t> prebuilt_16k_stereo;
    if (precision) {
        {
            std::lock_guard<std::mutex> lk(prec_room_mu_);
            if (room_.active(now) || prec_room_state_ == "analyzing") return false;
        }
        {
            std::lock_guard<std::mutex> wlk(prec_room_worker_mu_);
            if (prec_room_worker_.joinable()) prec_room_worker_.join();
        }
        auto mono_to_stereo = [](const std::vector<int16_t>& mono) {
            std::vector<int16_t> st(mono.size() * 2);
            for (size_t i = 0; i < mono.size(); ++i) {
                st[i * 2] = mono[i];
                st[i * 2 + 1] = mono[i];
            }
            return st;
        };
        prebuilt_48k_stereo = mono_to_stereo(
            dsp_f64::PrecisionRoomCalibratorF64::generate_dual_playback_pcm(
                48000.0, 0.25, dsp_f64::PrecisionRoomCalibratorF64::kF2));
        prebuilt_16k_stereo = mono_to_stereo(
            dsp_f64::PrecisionRoomCalibratorF64::generate_dual_playback_pcm(
                48000.0, 0.25, 0.42 * 16000.0));
    }

    std::lock_guard<std::mutex> lk(prec_room_mu_);
    if (room_.active(now) || prec_room_state_ == "analyzing") return false;
    const bool prev_mode = precision_room_mode_.load();
    precision_room_mode_.store(precision);
    const bool ok = room_.begin(now, std::move(output_allowed), precision ? 13000 : 6500);
    if (!ok) {
        precision_room_mode_.store(prev_mode);
        return false;
    }
    if (precision) {
        prec_room_play_done_.store(false);
        prec_room_play_done_ms_.store(0);
        prec_room_gen_.fetch_add(1);
        prec_room_samples_.clear();
        prec_room_samples_.reserve(48000 * 10);
        prec_room_tone_48k_stereo_ = std::move(prebuilt_48k_stereo);
        prec_room_tone_16k_stereo_ = std::move(prebuilt_16k_stereo);
        prec_room_rate_ = 48000;
        prec_room_progress_ = 0;
        prec_room_state_ = "measuring";
        prec_room_res_ = {};
    }
    return true;
}

void AudioEngine::start_room_tone() {
    if (!running_.load() || mic_muted() || !capture_enabled_.load() ||
        reopen_capture_.load() || is_playback_or_tail_active(800)) return cancel_room_measurement();
    if (precision_room_mode_.load()) {
        const int cap_sr = active_sample_rate_.load();
        const bool use_16k = (cap_sr >= 8000 && cap_sr <= 24000);
        std::vector<int16_t> tone_stereo;
        {
            std::lock_guard<std::mutex> lk(prec_room_mu_);
            tone_stereo = use_16k ? std::move(prec_room_tone_16k_stereo_) : std::move(prec_room_tone_48k_stereo_);
            prec_room_tone_48k_stereo_.clear();
            prec_room_tone_16k_stereo_.clear();
        }
        const int64_t session = room_.start_capture(steady_now_ms());
        if (session >= 0 && !tone_stereo.empty()) {
            PlayChunk chunk;
            chunk.samples_48k_stereo = std::move(tone_stereo);
            chunk.room_session = session;
            chunk.hold = false;
            chunk.hold_id = 0;
            chunk.clocked = false;
            {
                std::lock_guard<std::mutex> lk(play_mu_);
                chunk.epoch = playback_epoch_.load();
                while (play_q_.size() >= kMaxPlayQueueChunks) play_q_.pop();
                play_q_.push(std::move(chunk));
            }
            play_cv_.notify_one();
        }
        return;
    }
    auto tone = RoomMeasurement::signal();
    // Scale quick test-tone playback from -21.7 dBFS (2700 peak) to -11.6 dBFS (8640 peak, matching
    // PrecisionRoomCalibratorF64's -12 dBFS level) so 100 Hz has ample SNR at 10-35% speaker volume.
    for (int16_t& s : tone) {
        s = static_cast<int16_t>(std::clamp<long>(std::lround(static_cast<double>(s) * 3.2), -32767L, 32767L));
    }
    const int64_t session = room_.start_capture(steady_now_ms());
    if (session >= 0) play_pcm(tone.data(), tone.size(), RoomMeasurement::rate, 1, false, 0, false, session);
}

json::Value AudioEngine::room_status() {
    const int64_t now = steady_now_ms();
    auto base = room_.status(now);
    if (!precision_room_mode_.load()) return base;

    using json::Value;
    std::lock_guard<std::mutex> lk(prec_room_mu_);
    const std::string base_state = base["state"].as_str("idle");
    if (prec_room_state_ == "measuring" && base_state != "measuring" && base_state != "analyzing") {
        prec_room_state_ = base_state;
    }
    Value out = Value::make_obj();
    out["mode"] = Value::make_str("precision");
    out["state"] = Value::make_str(prec_room_state_);
    if (prec_room_state_ == "measuring" || prec_room_state_ == "analyzing") {
        out["progress"] = Value::make_int(prec_room_progress_);
        out["preparing"] = Value::make_bool(prec_room_state_ == "measuring" && base["preparing"].as_bool(false));
    }
    if (prec_room_state_ != "measuring" && prec_room_state_ != "analyzing" &&
        (prec_room_state_ == "noisy" || prec_room_state_ == "weak")) {
        out["snrDb"] = Value::make_num(std::round(prec_room_res_.snr_db * 10.0) / 10.0);
        out["coherence"] = Value::make_num(std::round(prec_room_res_.dual_sweep_coherence * 1000.0) / 1000.0);
    }
    if (prec_room_state_ == "ready" && prec_room_res_.ok) {
        out["roomLowDb"] = Value::make_num(prec_room_res_.room_low_db);
        out["roomMidDb"] = Value::make_num(prec_room_res_.room_mid_db);
        auto round2 = [](double v) { return std::round(v * 100.0) / 100.0; };
        auto arr_num = [&](const std::vector<double>& v) {
            Value a = Value::make_arr();
            for (double x : v) a.push(Value::make_num(round2(x)));
            return a;
        };
        Value pr = Value::make_obj();
        pr["sampleRate"] = Value::make_num(prec_room_res_.sample_rate);
        pr["snrDb"] = Value::make_num(round2(prec_room_res_.snr_db));
        pr["thdH2Pct"] = Value::make_num(round2(prec_room_res_.thd_h2_pct));
        pr["thdH3Pct"] = Value::make_num(round2(prec_room_res_.thd_h3_pct));
        pr["rmseBeforeDb"] = Value::make_num(round2(prec_room_res_.rmse_before_db));
        pr["rmseAfterDb"] = Value::make_num(round2(prec_room_res_.rmse_after_db));
        pr["meanRt60s"] = Value::make_num(round2(prec_room_res_.mean_rt60_s));
        pr["coherence"] = Value::make_num(std::round(prec_room_res_.dual_sweep_coherence * 1000.0) / 1000.0);
        Value rt60 = Value::make_arr();
        for (double r : prec_room_res_.rt60_octave_s) rt60.push(Value::make_num(round2(r)));
        pr["rt60OctaveS"] = std::move(rt60);
        Value bands = Value::make_arr();
        for (const auto& b : prec_room_res_.bands) {
            Value bo = Value::make_obj();
            bo["bus"] = Value::make_str(b.bus);
            bo["reg"] = Value::make_int(b.reg);
            bo["freqHz"] = Value::make_num(b.freq_hz);
            bo["gainDb"] = Value::make_num(b.gain_db);
            bo["q"] = Value::make_num(b.q);
            bo["q426Hex"] = Value::make_str(b.q4_26_hex);
            bands.push(std::move(bo));
        }
        pr["bands"] = std::move(bands);
        pr["freqsHz"] = arr_num(prec_room_res_.freqs_hz);
        pr["measuredDb"] = arr_num(prec_room_res_.measured_db);
        pr["targetDb"] = arr_num(prec_room_res_.target_db);
        pr["correctedDb"] = arr_num(prec_room_res_.corrected_db);
        out["precision"] = std::move(pr);
    }
    return out;
}

void AudioEngine::clear_playback_queue() {
    cancel_room_measurement();
    {
        std::lock_guard<std::mutex> lk(play_mu_);
        playback_epoch_.fetch_add(1);
        while (!play_q_.empty()) {
            play_q_.pop();
        }
        playback_rms_.store(0.0f);
    }
    play_cv_.notify_all();
}

void AudioEngine::note_hold_written(uint32_t hold_id, size_t frames_48k) {
    if (hold_id == 0 || frames_48k == 0) return;
    std::lock_guard<std::mutex> lk(hold_mu_);
    hold_ledger_.note(hold_id, frames_48k);
    total_hold_written_48k_.fetch_add(static_cast<uint64_t>(frames_48k));
}

uint64_t AudioEngine::played_hold_frames_48k(uint32_t hold_id) const {
    std::lock_guard<std::mutex> lk(hold_mu_);
    return hold_ledger_.written(hold_id);
}

size_t AudioEngine::playback_queue_depth() const {
    std::lock_guard<std::mutex> lk(play_mu_);
    return play_q_.size();
}

bool AudioEngine::is_playback_or_tail_active(int tail_ms) const {
    if (playing_active_.load()) return true;
    int64_t end_ms = last_playback_end_ms_.load();
    if (end_ms <= 0) return false;
    return (steady_now_ms() - end_ms) < static_cast<int64_t>(tail_ms);
}

void AudioEngine::play_wake_chime() {
    const auto& pcm = wake_feedback_pcm();
    play_pcm(pcm.data(), pcm.size()/2, 48000, 2, false, 0, false, -1, true);
}

void AudioEngine::play_quick_command_chime() {
    // Short acknowledgement, distinct from wake/error; no audio-focus request.
    const int sr = 48000, frames = sr / 10;
    std::vector<int16_t> pcm(static_cast<size_t>(frames) * 2);
    for (int i = 0; i < frames; ++i) {
        const double envelope = std::min(1.0, i / 240.0) *
            std::min(1.0, (frames - 1 - i) / 960.0);
        const double phase = 2.0 * kPi * 1046.5 * i / sr;
        const auto sample = static_cast<int16_t>(std::sin(phase) * envelope * 5000.0);
        pcm[i * 2] = pcm[i * 2 + 1] = sample;
    }
    play_pcm(pcm.data(), frames, sr, 2, false, 0, false, -1, true);
}

void AudioEngine::play_error_chime() {
    // Soft descending tone (~220 ms @ 48 kHz)
    const int sr = 48000;
    const int n1 = sr * 95 / 1000;
    const int n2 = sr * 125 / 1000;
    const int total = n1 + n2;
    std::vector<int16_t> pcm(static_cast<size_t>(total) * 2);
    double phase = 0.0;
    for (int i = 0; i < total; ++i) {
        double f = (i < n1) ? 440.0 : 311.13; // A4 -> D#4
        phase += 2.0 * kPi * f / sr;
        int local = (i < n1) ? i : (i - n1);
        int seg_len = (i < n1) ? n1 : n2;
        double env = 1.0;
        if (local < 240) env = local / 240.0;
        else if (local > seg_len - 560) env = std::max(0.0, (seg_len - local) / 560.0);
        int16_t v = static_cast<int16_t>(std::sin(phase) * env * 9500.0);
        pcm[i * 2] = v;
        pcm[i * 2 + 1] = v;
    }
    play_pcm(pcm.data(), static_cast<size_t>(total), sr, 2, false, 0, false, -1, true);
}

void AudioEngine::play_timer_alarm() {
    // Crisp, unmistakable 4-pulse crystal bell alarm triad (~1.55s @ 48 kHz)
    const int sr = 48000;
    const double freqs[4] = {659.25, 880.00, 1046.50, 1318.51};
    const int note_n = sr * 105 / 1000;
    const int gap_n = sr * 75 / 1000;
    const int cycle_n = note_n * 3 + gap_n;
    const int total = cycle_n * 4;
    std::vector<int16_t> pcm(static_cast<size_t>(total) * 2, 0);
    for (int rep = 0; rep < 4; ++rep) {
        int base = rep * cycle_n;
        double phase = 0.0;
        double harm_phase = 0.0;
        for (int note = 0; note < 3; ++note) {
            double f = freqs[(note + (rep % 2)) % 4];
            int nbase = base + note * note_n;
            for (int k = 0; k < note_n; ++k) {
                phase += 2.0 * kPi * f / sr;
                harm_phase += 4.0 * kPi * f / sr;
                double env = 1.0;
                if (k < 260) env = k / 260.0;
                else if (k > note_n - 520) env = std::max(0.0, (note_n - k) / 520.0);
                double sig = (std::sin(phase) + 0.30 * std::sin(harm_phase)) * env * 13800.0;
                int16_t v = static_cast<int16_t>(std::clamp(static_cast<int>(std::lround(sig)), -30000, 30000));
                int idx = (nbase + k) * 2;
                pcm[idx] = v;
                pcm[idx + 1] = v;
            }
        }
    }
    play_pcm(pcm.data(), static_cast<size_t>(total), sr, 2);
}

void AudioEngine::warm_up_output(int silence_ms) {
    const int sr = 48000;
    const int frames = (sr * std::clamp(silence_ms, 20, 300)) / 1000;
    std::vector<int16_t> silence(static_cast<size_t>(frames) * 2, 0);
    play_pcm(silence.data(), static_cast<size_t>(frames), sr, 2);
}

void AudioEngine::play_startup_chime() {
    // Rich Station Max boot signature: soft fade-in, controlled headroom to avoid start burst/clipping (~2.4s @ 48 kHz)
    const int sr = 48000;
    const int total = sr * 24 / 10; // 2.4s
    std::vector<int16_t> pcm(static_cast<size_t>(total) * 2, 0);

    struct Note { double freq; double start_s; double dur_s; double amp; double pan; };
    const Note notes[] = {
        {130.81, 0.06, 2.20, 3400.0,  0.00}, // C3 foundation
        {261.63, 0.16, 1.90, 2700.0, -0.25}, // C4
        {392.00, 0.30, 1.80, 2500.0,  0.25}, // G4
        {493.88, 0.46, 1.75, 2400.0, -0.35}, // B4
        {587.33, 0.62, 1.65, 2300.0,  0.35}, // D5
        {659.25, 0.80, 1.55, 2150.0, -0.15}, // E5
        {783.99, 0.98, 1.38, 2050.0,  0.15}, // G5
        {1046.50,1.18, 1.18, 1750.0,  0.00}, // C6 shimmer
    };

    double sub_phase = 0.0;
    for (int i = 0; i < total; ++i) {
        double t = static_cast<double>(i) / sr;
        double master_fade = std::min(1.0, t / 0.045);
        // Sub-bass warm sweep 48 -> 65.4 Hz
        double sub_f = 48.0 + 17.41 * std::min(1.0, t / 0.85);
        sub_phase += 2.0 * kPi * sub_f / sr;
        double sub_env = (t < 0.08) ? (t / 0.08) : std::exp(-(t - 0.08) * 1.45);
        double sub_s = std::sin(sub_phase) * sub_env * 5200.0;

        double l_sum = sub_s;
        double r_sum = sub_s;
        for (const auto& n : notes) {
            if (t >= n.start_s && t < n.start_s + n.dur_s) {
                double dt = t - n.start_s;
                double atk = std::min(1.0, dt / 0.022);
                double rel = std::min(1.0, (n.start_s + n.dur_s - t) / 0.28);
                double dec = std::exp(-dt * 2.1);
                double env = atk * rel * dec;
                double s = (std::sin(2.0 * kPi * n.freq * dt) + 0.16 * std::sin(4.0 * kPi * n.freq * dt)) * env * n.amp;
                double g_l = 0.5 * (1.0 - n.pan * 0.6);
                double g_r = 0.5 * (1.0 + n.pan * 0.6);
                l_sum += s * g_l * 2.05;
                r_sum += s * g_r * 2.05;
            }
        }
        l_sum *= master_fade;
        r_sum *= master_fade;
        pcm[i * 2] = static_cast<int16_t>(std::clamp(static_cast<int>(std::lround(l_sum)), -28000, 28000));
        pcm[i * 2 + 1] = static_cast<int16_t>(std::clamp(static_cast<int>(std::lround(r_sum)), -28000, 28000));
    }
    play_pcm(pcm.data(), static_cast<size_t>(total), sr, 2);
}

void AudioEngine::play_bt_chime(const std::string& kind) {
    const int sr = 48000;
    struct BtTone { double freq; double start_s; double dur_s; double amp; };
    std::vector<BtTone> tones;
    double dur_s = 0.55;
    if (kind == "discoverable" || kind == "pairing") {
        tones = {
            {587.33, 0.00, 0.14, 4800.0},
            {880.00, 0.11, 0.16, 4800.0},
            {1174.66,0.23, 0.30, 4200.0},
        };
        dur_s = 0.56;
    } else if (kind == "off" || kind == "disconnected") {
        tones = {
            {783.99, 0.00, 0.13, 4500.0},
            {523.25, 0.11, 0.16, 4500.0},
            {392.00, 0.24, 0.28, 4200.0},
        };
        dur_s = 0.55;
    } else { // connected / enable
        tones = {
            {261.63, 0.00, 0.48, 3000.0},
            {523.25, 0.00, 0.18, 4600.0},
            {659.25, 0.12, 0.20, 4600.0},
            {1046.50,0.24, 0.34, 4200.0},
        };
        dur_s = 0.62;
    }

    const int total = static_cast<int>(sr * dur_s);
    std::vector<int16_t> pcm(static_cast<size_t>(total) * 2, 0);
    for (int i = 0; i < total; ++i) {
        double t = static_cast<double>(i) / sr;
        double sum = 0.0;
        for (const auto& tn : tones) {
            if (t >= tn.start_s && t < tn.start_s + tn.dur_s) {
                double dt = t - tn.start_s;
                double atk = std::min(1.0, dt / 0.008);
                double rel = std::min(1.0, (tn.start_s + tn.dur_s - t) / 0.08);
                double dec = std::exp(-dt * 4.5);
                sum += std::sin(2.0 * kPi * tn.freq * dt) * atk * rel * dec * (tn.amp * 1.9);
            }
        }
        int16_t v = static_cast<int16_t>(std::clamp(static_cast<int>(std::lround(sum)), -30000, 30000));
        pcm[i * 2] = v;
        pcm[i * 2 + 1] = v;
    }
    play_pcm(pcm.data(), static_cast<size_t>(total), sr, 2);
}

void AudioEngine::play_test_tone(int freq_hz, int duration_ms, bool sweep) {
    const int sr = 48000;
    int total = (sr * std::clamp(duration_ms, 100, 4000)) / 1000;
    std::vector<int16_t> pcm(static_cast<size_t>(total) * 2);
    double phase = 0.0;
    for (int i = 0; i < total; ++i) {
        double f = sweep ? (90.0 + (4500.0 * i) / total) : static_cast<double>(freq_hz);
        phase += 2.0 * kPi * f / sr;
        double env = 1.0;
        if (i < 1200) env = i / 1200.0;
        else if (i > total - 1500) env = (total - i) / 1500.0;
        int16_t v = static_cast<int16_t>(std::sin(phase) * env * 12000.0);
        pcm[i * 2] = v;
        pcm[i * 2 + 1] = v;
    }
    play_pcm(pcm.data(), total, sr, 2);
}

void AudioEngine::emit_playback_metrics_and_ref(const int16_t* stereo_48k, size_t frames, bool need_spec,
                                              int& reference_sum, int& reference_samples,
                                              std::vector<int16_t>& mono16k,
                                              std::vector<int16_t>& playback_reference) {
    if (!stereo_48k || frames == 0) return;
    double sq = 0.0;
    mono16k.clear();
    int spec_sum = 0;
    int spec_cnt = 0;
    for (size_t k = 0; k < frames; ++k) {
        int32_t m = (static_cast<int32_t>(stereo_48k[k * 2]) + stereo_48k[k * 2 + 1]) / 2;
        sq += static_cast<double>(m) * m;
        if (need_spec) {
            spec_sum += m;
            if (++spec_cnt == 3) {
                mono16k.push_back(static_cast<int16_t>(spec_sum / 3));
                spec_sum = spec_cnt = 0;
            }
        }
    }
    float rms = static_cast<float>(std::sqrt(sq / static_cast<double>(std::max<size_t>(1, frames))));
    playback_rms_.store(std::clamp(rms / 9000.0f, 0.0f, 1.0f));
    if (need_spec && mono16k.size() >= 64) {
        bool ext_fresh = false;
        {
            std::lock_guard<std::mutex> lk(stat_mu_);
            ext_fresh = (std::chrono::steady_clock::now() - ext_spec_tp_) <= std::chrono::milliseconds(350);
        }
        if (!ext_fresh) {
            mic_spec_zero_sent_.store(false);
            spec_cb_(compute_spectrum_16k(mono16k.data(), mono16k.size()));
        }
    }
    WsAudioCallback ref_cb_copy;
    {
        std::lock_guard<std::mutex> lk(ws_cb_mu_);
        ref_cb_copy = playback_reference_cb_;
    }
    if (ref_cb_copy) {
        playback_reference.clear();
        for (size_t i = 0; i < frames; ++i) {
            reference_sum += stereo_48k[i * 2] + stereo_48k[i * 2 + 1];
            if (++reference_samples == 3) {
                playback_reference.push_back(static_cast<int16_t>(reference_sum / 6));
                reference_sum = reference_samples = 0;
            }
        }
        if (!playback_reference.empty()) {
            ref_cb_copy(playback_reference.data(), playback_reference.size());
        }
    }
}

bool AudioEngine::play_alsa_fallback(PlayChunk& chunk, bool& has_chunk, size_t& chunk_off, uint64_t active_epoch,
                                     const std::string& aaudio_err) {
    const auto asound_probe = hw::probe_live_asound();
    if (!asound_probe.has_hw_card()) {
        {
            std::lock_guard<std::mutex> lk(stat_mu_);
            playback_error_ = "no_pcm_device";
            pcm_card_present_ = false;
            hw_card_index_ = -1;
            cards_summary_ = asound_probe.cards_summary;
            aaudio_playback_error_ = aaudio_err;
            playback_error_detail_ = "AMLAUGESOUND card absent (cards=" + asound_probe.cards_summary + ")" +
                                     (aaudio_err.empty() ? "" : "; aaudio: " + aaudio_err);
        }
        LOGW("AudioEngine", "Fallback ALSA playback skipped: no hardware card (cards=%s, aaudio=%s)",
             asound_probe.cards_summary.c_str(), aaudio_err.c_str());
        has_chunk = false;
        return false;
    }

    bool prefer_hdmi = false;
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        prefer_hdmi = !chunk.assistant && (cfg_.effective_route() == "hdmi");
    }
    const int hw_card = asound_probe.hw_card_index();
    const auto candidates = hw::select_playback_pcm_candidates(asound_probe.pcm_entries, hw_card, prefer_hdmi);

    struct PlayAttempt { int fmt; unsigned int period; };
    const PlayAttempt attempts[] = {
        {SNDRV_PCM_FORMAT_S16_LE, 512},
        {SNDRV_PCM_FORMAT_S16_LE, 1024},
        {SNDRV_PCM_FORMAT_S32_LE, 512},
        {SNDRV_PCM_FORMAT_S32_LE, 1024},
    };

    int fd = -1;
    int pcm_fmt = SNDRV_PCM_FORMAT_S16_LE;
    unsigned int period = 512;
    std::string opened_dev;
    int primary_err = 0;
    bool saw_busy = false;
    std::string first_stage_err;

    for (const auto& cand : candidates) {
        for (const auto& att : attempts) {
            unsigned int try_per = att.period;
            std::string stage_err;
            errno = 0;
            int cand_fd = open_alsa_pcm(cand.dev_path.c_str(), false, 48000, 2, att.fmt,
                                        try_per, 4, &try_per, &stage_err);
            if (cand_fd >= 0) {
                fd = cand_fd;
                pcm_fmt = att.fmt;
                period = try_per;
                opened_dev = cand.dev_path;
                break;
            }
            const int e = errno ? errno : EIO;
            if (first_stage_err.empty() && !stage_err.empty()) {
                first_stage_err = stage_err;
            }
            if (e == EBUSY || e == EAGAIN) {
                saw_busy = true;
                if (primary_err == 0) primary_err = e;
                if (first_stage_err.empty()) first_stage_err = stage_err;
                break;
            }
            if (e == ENOENT || e == ENODEV || e == ENXIO || e == EACCES || e == EPERM) {
                if (primary_err == 0) primary_err = e;
                break;
            }
            if (primary_err == 0) primary_err = e;
        }
        if (fd >= 0) break;
    }

    if (fd < 0) {
        const int err = saw_busy ? EBUSY : (primary_err ? primary_err : ENOENT);
        std::string cards_sum = asound_probe.cards_summary;
        int cur_idx = hw_card;
        const bool card_present = check_pcm_card_present(&cards_sum, &cur_idx);
        {
            std::lock_guard<std::mutex> lk(stat_mu_);
            playback_error_ = capture_error_code(err);
            pcm_card_present_ = card_present;
            hw_card_index_ = cur_idx;
            cards_summary_ = cards_sum;
            aaudio_playback_error_ = aaudio_err;
            playback_error_detail_ = first_stage_err;
            if (!aaudio_err.empty()) {
                if (!playback_error_detail_.empty()) playback_error_detail_ += "; ";
                playback_error_detail_ += "aaudio: " + aaudio_err;
            }
        }
        LOGW("AudioEngine", "Fallback ALSA playback unavailable on card %d (%s)", hw_card, first_stage_err.c_str());
        has_chunk = false;
        return false;
    }

    {
        std::lock_guard<std::mutex> lk(stat_mu_);
        playback_error_.clear();
        playback_error_detail_.clear();
        aaudio_playback_error_ = aaudio_err;
        pcm_card_present_ = true;
        hw_card_index_ = hw_card;
        cards_summary_ = asound_probe.cards_summary;
    }
    LOGI("AudioEngine", "Playback switched to direct ALSA %s (48000 Hz, 2 ch, fmt=%s, period=%u)",
         opened_dev.c_str(), pcm_fmt == SNDRV_PCM_FORMAT_S32_LE ? "S32" : "S16", period);
    last_frames_read_.store(-1);
    render_reference_.begin(active_epoch);
    playing_active_.store(true);

    std::vector<int16_t> mono16k;
    mono16k.reserve(512);
    std::vector<int16_t> playback_reference;
    playback_reference.reserve(342);
    std::vector<int16_t> pad_buf(static_cast<size_t>(period) * 2, 0);
    std::vector<int16_t> carry_buf(static_cast<size_t>(period) * 2, 0);
    size_t carry_frames = 0;
    uint32_t carry_hold_id = 0;
    std::vector<int32_t> tx32_buf(pcm_fmt == SNDRV_PCM_FORMAT_S32_LE ? (static_cast<size_t>(period) * 2) : 0);
    int reference_sum = 0;
    int reference_samples = 0;

    // A successful ioctl may accept only part of a period. Count only that prefix.
    auto write_alsa_period = [&](const int16_t* ptr, uint64_t ep, size_t& written) -> bool {
        written = 0;
        if (pcm_fmt == SNDRV_PCM_FORMAT_S32_LE) {
            for (size_t i = 0; i < tx32_buf.size(); ++i) {
                tx32_buf[i] = static_cast<int32_t>(static_cast<uint32_t>(static_cast<uint16_t>(ptr[i])) << 16);
            }
        }
        int recoveries = 0;
        while (written < period && running_.load() && playback_epoch_.load() == ep) {
            struct snd_xferi xfer {};
            xfer.buf = pcm_fmt == SNDRV_PCM_FORMAT_S32_LE
                ? static_cast<void*>(tx32_buf.data() + written * 2)
                : static_cast<void*>(const_cast<int16_t*>(ptr + written * 2));
            xfer.frames = period - written;
            const int rc = ioctl(fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &xfer);
            if (rc == 0 && xfer.result > 0 && static_cast<size_t>(xfer.result) <= period - written) {
                render_reference_.write(ptr + written * 2, static_cast<size_t>(xfer.result), steady_now_ms());
                written += static_cast<size_t>(xfer.result);
                recoveries = 0;
                continue;
            }
            const int write_error = rc < 0 ? errno : (xfer.result < 0 ? -xfer.result : EIO);
            if (write_error == EINTR) continue;
            if ((write_error == EPIPE || write_error == ESTRPIPE) && recoveries++ == 0) {
                if (write_error == ESTRPIPE) ioctl(fd, SNDRV_PCM_IOCTL_RESUME);
                ioctl(fd, SNDRV_PCM_IOCTL_PREPARE);
                continue;
            }
            LOGW("AudioEngine", "ALSA playback write error: %s", strerror(write_error));
            return false;
        }
        return written == period && running_.load() && playback_epoch_.load() == ep;
    };

    // Carry partial periods across consecutive PlayChunks so streamed chunks never inject mid-stream zero-pad clicks.
    auto flush_carry_alsa = [&](uint64_t ep) -> bool {
        if (carry_frames == 0) return true;
        bool need_spec = static_cast<bool>(spec_cb_);
        if (need_spec) {
            std::lock_guard<std::mutex> lk(spec_needed_mu_);
            if (spec_needed_cb_) need_spec = spec_needed_cb_();
        }
        std::fill(carry_buf.begin() + carry_frames * 2, carry_buf.end(), 0);
        size_t written = 0;
        const bool complete = write_alsa_period(carry_buf.data(), ep, written);
        const size_t real_written = std::min(carry_frames, written);
        if (real_written > 0) {
            emit_playback_metrics_and_ref(carry_buf.data(), real_written, need_spec,
                                          reference_sum, reference_samples, mono16k, playback_reference);
            last_playback_end_ms_.store(steady_now_ms());
            if (carry_hold_id) note_hold_written(carry_hold_id, real_written);
        }
        carry_frames = 0;
        carry_hold_id = 0;
        return complete;
    };

    auto write_chunk_alsa = [&](const std::vector<int16_t>& buf, size_t& off, uint64_t ep,
                                uint32_t hold_id) -> bool {
        size_t total_frames = buf.size() / 2;
        bool need_spec = static_cast<bool>(spec_cb_);
        if (need_spec) {
            std::lock_guard<std::mutex> lk(spec_needed_mu_);
            if (spec_needed_cb_) need_spec = spec_needed_cb_();
        }
        while (off < total_frames && running_.load() && playback_epoch_.load() == ep) {
            if (chunk.room_session >= 0 && !room_.may_play(chunk.room_session, steady_now_ms())) return false;
            size_t avail = total_frames - off;
            if (carry_frames > 0 && hold_id != carry_hold_id) {
                if (!flush_carry_alsa(ep)) return false;
            }
            if (carry_frames > 0) {
                const size_t take = std::min<size_t>(period - carry_frames, avail);
                std::memcpy(carry_buf.data() + carry_frames * 2, buf.data() + off * 2, take * 2 * sizeof(int16_t));
                const size_t prev_carry = carry_frames;
                const uint32_t prev_hid = carry_hold_id;
                carry_frames += take;
                off += take;
                if (carry_frames < period) {
                    if (hold_id && prev_hid == 0) carry_hold_id = hold_id;
                    break;
                }
                size_t written = 0;
                const bool complete = write_alsa_period(carry_buf.data(), ep, written);
                if (written > 0) {
                    emit_playback_metrics_and_ref(carry_buf.data(), written, need_spec,
                                                  reference_sum, reference_samples, mono16k, playback_reference);
                    last_playback_end_ms_.store(steady_now_ms());
                    const size_t w_prev = std::min(prev_carry, written);
                    const size_t w_new = (written > prev_carry) ? (written - prev_carry) : 0;
                    if (prev_hid && w_prev > 0) note_hold_written(prev_hid, w_prev);
                    if (hold_id && w_new > 0) note_hold_written(hold_id, w_new);
                }
                carry_frames = 0;
                carry_hold_id = 0;
                if (!complete) return false;
                continue;
            }
            if (avail < period) {
                std::memcpy(carry_buf.data(), buf.data() + off * 2, avail * 2 * sizeof(int16_t));
                carry_frames = avail;
                carry_hold_id = hold_id;
                off += avail;
                break;
            }
            const int16_t* ptr = buf.data() + off * 2;
            size_t written = 0;
            const bool complete = write_alsa_period(ptr, ep, written);
            if (written > 0) {
                emit_playback_metrics_and_ref(ptr, written, need_spec,
                                              reference_sum, reference_samples, mono16k, playback_reference);
                off += written;
                last_playback_end_ms_.store(steady_now_ms());
                if (hold_id) note_hold_written(hold_id, written);
            }
            if (!complete) return false;
        }
        return running_.load() && playback_epoch_.load() == ep;
    };

    PlaybackStreamClock keepalive;
    bool ok_stream = write_chunk_alsa(chunk.samples_48k_stereo, chunk_off, active_epoch, chunk.hold_id);
    if (ok_stream) {
        if (chunk.room_session >= 0) {
            prec_room_play_done_ms_.store(steady_now_ms());
            prec_room_play_done_.store(true);
        }
        has_chunk = false;
        chunk_off = 0;
        keepalive.on_real_audio(steady_now_ms(), chunk.hold);
    }
    while (ok_stream && running_.load() && playback_epoch_.load() == active_epoch) {
        PlayChunk next_c;
        bool got_next = false;
        {
            std::unique_lock<std::mutex> lk(play_mu_);
            if (play_q_.empty()) {
                play_cv_.wait_for(lk, std::chrono::milliseconds(chunk.clocked ? 90 : 10),
                                  [&] {
                                      return !running_.load() ||
                                             !play_q_.empty() ||
                                             playback_epoch_.load() != active_epoch;
                                  });
            }
            if (!running_.load() || playback_epoch_.load() != active_epoch) break;
            if (!play_q_.empty() && play_q_.front().assistant != chunk.assistant) {
                if (keepalive.tail_reported_done) break;
            } else if (!play_q_.empty()) {
                next_c = std::move(play_q_.front());
                play_q_.pop();
                got_next = true;
            }
        }
        if (!got_next) {
            if (carry_frames > 0 && !flush_carry_alsa(active_epoch)) {
                ok_stream = false;
                break;
            }
            chunk.clocked = false;
            if (keepalive.on_empty(steady_now_ms()) == PlaybackGapAction::CloseStream) break;
            if (keepalive.consume_tail_done_edge()) {
                playback_rms_.store(0.0f);
                last_playback_end_ms_.store(steady_now_ms());
                playing_active_.store(false);
            }
            std::fill(pad_buf.begin(), pad_buf.end(), 0);
            size_t silence_written = 0;
            if (!write_alsa_period(pad_buf.data(), active_epoch, silence_written)) {
                ok_stream = false;
                break;
            }
            continue;
        }
        if (next_c.epoch != active_epoch) break;
        chunk = std::move(next_c);
        chunk_off = 0;
        has_chunk = !chunk.samples_48k_stereo.empty();
        if (!has_chunk) continue;
        playing_active_.store(true);
        ok_stream = write_chunk_alsa(chunk.samples_48k_stereo, chunk_off, active_epoch, chunk.hold_id);
        if (ok_stream) {
            if (chunk.room_session >= 0) {
                prec_room_play_done_ms_.store(steady_now_ms());
                prec_room_play_done_.store(true);
            }
            has_chunk = false;
            chunk_off = 0;
            keepalive.on_real_audio(steady_now_ms(), chunk.hold);
        }
    }

    if (running_.load() && playback_epoch_.load() == active_epoch) {
        flush_carry_alsa(active_epoch);
        ioctl(fd, SNDRV_PCM_IOCTL_DRAIN);
    } else {
        ioctl(fd, SNDRV_PCM_IOCTL_DROP);
    }
    ::close(fd);
    playback_rms_.store(0.0f);
    if (!keepalive.tail_reported_done) {
        last_playback_end_ms_.store(steady_now_ms());
    }
    playing_active_.store(false);
    has_chunk = false;
    return true;
}

void AudioEngine::playback_loop() {
    // Keep the current chunk across AAudio reopen attempts so a route switch
    // (e.g. Speaker <-> HDMI Out) resumes seamlessly instead of truncating TTS.
    PlayChunk chunk;
    bool has_chunk = false;
    size_t chunk_off = 0;
    int chunk_reopens = 0;
    std::string last_aaudio_play_err;
    int speaker_id=0;

    while (running_.load()) {
        if (!has_chunk) {
            std::unique_lock<std::mutex> lk(play_mu_);
            playback_chunk_in_flight_ = false;
            play_cv_.wait(lk, [&] { return !running_.load() || !play_q_.empty(); });
            if (!running_.load()) break;
            chunk = std::move(play_q_.front());
            play_q_.pop();
            chunk_off = 0;
            chunk_reopens = 0;
            last_aaudio_play_err.clear();
            has_chunk = !chunk.samples_48k_stereo.empty();
            playback_chunk_in_flight_ = has_chunk;
        }
        if (!has_chunk) continue;

        uint64_t active_epoch = chunk.epoch;
        if (active_epoch != playback_epoch_.load()) {
            has_chunk = false;
            continue;
        }

        // Pre-roll for streamed replies: give the next chunk up to 250 ms to
        // arrive before the stream opens, so a slow first packet does not
        // start the reply with a 0.5 s fragment followed by a gap.
        if (chunk.hold && chunk_off == 0 && chunk_reopens == 0) {
            std::unique_lock<std::mutex> lk(play_mu_);
            play_cv_.wait_for(lk, std::chrono::milliseconds(250), [&] {
                return !running_.load() || !play_q_.empty() ||
                       playback_epoch_.load() != active_epoch;
            });
        }

        if (!running_.load() || playback_epoch_.load() != active_epoch) {
            has_chunk = false;
            continue;
        }

        bool speaker = chunk.assistant && voice_port_ && !AudioConfig::jack_inserted.load();
        if (speaker && !speaker_id) speaker_id = voice_port_();
        VoiceSpeakerScope speaker_scope(voice_enable_, speaker);
        if (!g_aa.handle || (speaker && (!speaker_id || !g_aa.builder_setDeviceId || !g_aa.stream_getDeviceId))) {
            last_aaudio_play_err = !g_aa.handle ? "libaaudio.so not loaded" : "no built-in speaker port";
            play_alsa_fallback(chunk, has_chunk, chunk_off, active_epoch, last_aaudio_play_err);
            continue;
        }

        AAudioStreamBuilder* b = nullptr;
        aaudio_result_t cb_r = g_aa.createStreamBuilder(&b);
        if (cb_r != AAUDIO_OK || !b) {
            last_aaudio_play_err = format_aaudio_fail("createBuilder", cb_r);
            play_alsa_fallback(chunk, has_chunk, chunk_off, active_epoch, last_aaudio_play_err);
            continue;
        }
        g_aa.builder_setDirection(b, AAUDIO_DIRECTION_OUTPUT);
        if (speaker) {
            g_aa.builder_setDeviceId(b, speaker_id);
#ifdef __ANDROID__
            if (g_aa.builder_setContentType) g_aa.builder_setContentType(b, AAUDIO_CONTENT_TYPE_SPEECH);
#endif
        }
        g_aa.builder_setSampleRate(b, 48000);
        g_aa.builder_setChannelCount(b, 2);
        g_aa.builder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
        g_aa.builder_setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);
        g_aa.builder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_NONE);

        last_frames_read_.store(-1);
        AAudioStream* out_s = nullptr;
        aaudio_result_t r = g_aa.builder_openStream(b, &out_s);
        g_aa.builder_delete(b);
        if (r != AAUDIO_OK || !out_s) {
            last_aaudio_play_err = format_aaudio_fail("openStream", r);
            LOGW("AudioEngine", "Failed to open playback AAudio stream: %s", g_aa.err_str(r));
            if (++chunk_reopens >= 3) {
                play_alsa_fallback(chunk, has_chunk, chunk_off, active_epoch, last_aaudio_play_err);
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(40));
            }
            continue;
        }
        aaudio_result_t start_r = g_aa.stream_requestStart(out_s);
        if (start_r != AAUDIO_OK) {
            last_aaudio_play_err = format_aaudio_fail("requestStart", start_r);
            LOGW("AudioEngine", "Failed to start playback AAudio stream: %s", g_aa.err_str(start_r));
            g_aa.stream_close(out_s);
            if (++chunk_reopens >= 3) {
                play_alsa_fallback(chunk, has_chunk, chunk_off, active_epoch, last_aaudio_play_err);
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(40));
            }
            continue;
        }

        {
            std::lock_guard<std::mutex> lk(stat_mu_);
            playback_error_.clear();
            playback_error_detail_.clear();
            aaudio_playback_error_.clear();
        }
        render_reference_.begin(active_epoch);
        playing_active_.store(true);
        std::vector<int16_t> mono16k;
        mono16k.reserve(512);
        std::vector<int16_t> playback_reference;
        playback_reference.reserve(342);
        int reference_sum = 0;
        int reference_samples = 0;
        constexpr size_t kStepFrames = 480; // 10 ms @ 48 kHz for tighter keepalive wakeup
        std::vector<int16_t> silence_20ms(kStepFrames * 2, 0);
        auto write_aaudio_silence = [&](size_t frames, uint64_t ep, bool& disconnected) -> bool {
            disconnected = false;
            size_t off = 0;
            while (off < frames && running_.load() && playback_epoch_.load() == ep) {
                int32_t to_write = static_cast<int32_t>(std::min<size_t>(1024, frames - off));
                aaudio_result_t wr = g_aa.stream_write(
                    out_s, silence_20ms.data() + (off % kStepFrames) * 2,
                    std::min<int32_t>(to_write, static_cast<int32_t>(kStepFrames - (off % kStepFrames))),
                    1000000000LL);
                if (wr <= 0) {
                    disconnected = true;
                    return false;
                }
                render_reference_.write(nullptr, static_cast<size_t>(wr), steady_now_ms());
                off += static_cast<size_t>(wr);
            }
            return running_.load() && playback_epoch_.load() == ep;
        };

        auto write_chunk = [&](const std::vector<int16_t>& buf, size_t& off, uint64_t ep, bool& disconnected, uint32_t hold_id) -> bool {
            disconnected = false;
            size_t total_frames = buf.size() / 2;
            bool need_spec = static_cast<bool>(spec_cb_);
            if (need_spec) {
                std::lock_guard<std::mutex> lk(spec_needed_mu_);
                if (spec_needed_cb_) need_spec = spec_needed_cb_();
            }
            while (off < total_frames && running_.load() && playback_epoch_.load() == ep) {
                if (chunk.room_session >= 0 && !room_.may_play(chunk.room_session, steady_now_ms())) return false;
                int32_t to_write = static_cast<int32_t>(std::min<size_t>(1024, total_frames - off));
                aaudio_result_t wr = g_aa.stream_write(out_s, buf.data() + off * 2, to_write, 1000000000LL);
                if (wr <= 0) {
                    disconnected = true;
                    return false;
                }
                render_reference_.write(buf.data() + off * 2, static_cast<size_t>(wr), steady_now_ms());
                emit_playback_metrics_and_ref(buf.data() + off * 2, static_cast<size_t>(wr), need_spec,
                                              reference_sum, reference_samples, mono16k, playback_reference);
                off += static_cast<size_t>(wr);
                last_playback_end_ms_.store(steady_now_ms());
                if (hold_id) note_hold_written(hold_id, static_cast<size_t>(wr));
                if (g_aa.stream_getFramesRead) {
                    const int64_t fr = g_aa.stream_getFramesRead(out_s);
                    if (fr >= 0) last_frames_read_.store(fr);
                }
            }
            return running_.load() && playback_epoch_.load() == ep;
        };

        bool disconnected = false;
        // Brief zero-PCM pre-warm when starting from standby so AudioHAL unmute does not swallow opening syllables.
        constexpr size_t kWarmupFrames = (48000 * PlaybackKeepaliveTracker::kStreamWarmupMs) / 1000;
        bool ok_stream = (chunk_off > 0)
            ? true
            : write_aaudio_silence(kWarmupFrames, active_epoch, disconnected);
        if (speaker && ok_stream) {
            const int actual=g_aa.stream_getDeviceId(out_s);
            LOGI("AudioEngine","Voice output port requested=%d actual=%d",speaker_id,actual);
            if (actual!=speaker_id) {
                speaker_id=0; // AudioPolicy can reassign ports after a service restart.
                disconnected=true;
                ok_stream=false;
            }
        }
        if (ok_stream) {
            ok_stream = write_chunk(chunk.samples_48k_stereo, chunk_off, active_epoch, disconnected, chunk.hold_id);
        }
        PlaybackStreamClock keepalive;
        if (ok_stream) {
            if (chunk.room_session >= 0) {
                prec_room_play_done_ms_.store(steady_now_ms());
                prec_room_play_done_.store(true);
            }
            has_chunk = false;
            chunk_off = 0;
            chunk_reopens = 0;
            keepalive.on_real_audio(steady_now_ms(), chunk.hold);
        }
        // Drain hardware/AudioFlinger tail cleanly and hold stream warm across chunk gaps without reopening.
        while (ok_stream && running_.load() && playback_epoch_.load() == active_epoch) {
            PlayChunk next_c;
            bool got_next = false;
            {
                std::unique_lock<std::mutex> lk(play_mu_);
                if (play_q_.empty()) {
                    play_cv_.wait_for(lk, std::chrono::milliseconds(chunk.clocked ? 90 : 10),
                                      [&] {
                                          return !running_.load() ||
                                                 !play_q_.empty() ||
                                                 playback_epoch_.load() != active_epoch;
                                      });
                }
                if (!running_.load() || playback_epoch_.load() != active_epoch) break;
                if (!play_q_.empty() && play_q_.front().assistant != chunk.assistant) {
                    // Keep the next source queued for a fresh output. Drain the
                    // current tail before closing, without a 1.2 s warm wait.
                    if (keepalive.tail_reported_done) break;
                } else if (!play_q_.empty()) {
                    next_c = std::move(play_q_.front());
                    play_q_.pop();
                    got_next = true;
                }
            }
            if (!got_next) {
                chunk.clocked = false;
                if (keepalive.on_empty(steady_now_ms()) == PlaybackGapAction::CloseStream) break;
                if (keepalive.consume_tail_done_edge()) {
                    playback_rms_.store(0.0f);
                    last_playback_end_ms_.store(steady_now_ms());
                    playing_active_.store(false);
                }
                if (!write_aaudio_silence(kStepFrames, active_epoch, disconnected)) {
                    ok_stream = false;
                    break;
                }
                continue;
            }
            if (next_c.epoch != active_epoch) break;
            chunk = std::move(next_c);
            chunk_off = 0;
            chunk_reopens = 0;
            has_chunk = !chunk.samples_48k_stereo.empty();
            if (!has_chunk) continue;
            playing_active_.store(true);
            ok_stream = write_chunk(chunk.samples_48k_stereo, chunk_off, active_epoch, disconnected, chunk.hold_id);
            if (ok_stream) {
                if (chunk.room_session >= 0) {
                    prec_room_play_done_ms_.store(steady_now_ms());
                    prec_room_play_done_.store(true);
                }
                has_chunk = false;
                chunk_off = 0;
                keepalive.on_real_audio(steady_now_ms(), chunk.hold);
            }
        }

        const bool should_retry_aaudio =
            disconnected && has_chunk && chunk_off < (chunk.samples_48k_stereo.size() / 2) &&
            running_.load() && playback_epoch_.load() == active_epoch;

        playback_rms_.store(0.0f);
        if (!keepalive.tail_reported_done) {
            last_playback_end_ms_.store(steady_now_ms());
        }
        playing_active_.store(false);
        last_frames_read_.store(-1);
        g_aa.stream_requestStop(out_s);
        g_aa.stream_close(out_s);

        if (should_retry_aaudio) {
            if (++chunk_reopens < 3) {
                LOGI("AudioEngine", "Playback AAudio stream disconnected on route change; reopening (%d/3)", chunk_reopens);
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            } else {
                play_alsa_fallback(chunk, has_chunk, chunk_off, active_epoch, "stream disconnected during write");
            }
        } else {
            has_chunk = false;
        }
    }
}

std::vector<uint8_t> AudioEngine::export_recent_wav(int seconds) {
    seconds = std::clamp(seconds, 1, 10);
    size_t want = static_cast<size_t>(seconds) * 16000;
    std::vector<int16_t> samples;
    {
        std::lock_guard<std::mutex> lk(wav_mu_);
        size_t take = mic_muted() ? 0 : std::min(want, wav_filled_);
        samples.resize(take);
        size_t start = (wav_head_ + kWavRingMax - take) % kWavRingMax;
        for (size_t i = 0; i < take; ++i) {
            samples[i] = wav_ring_[(start + i) % kWavRingMax];
        }
    }

    uint32_t data_bytes = static_cast<uint32_t>(samples.size() * sizeof(int16_t));
    std::vector<uint8_t> wav(44 + data_bytes);
    memcpy(wav.data() + 0, "RIFF", 4);
    write_le32(wav.data() + 4, 36 + data_bytes);
    memcpy(wav.data() + 8, "WAVE", 4);
    memcpy(wav.data() + 12, "fmt ", 4);
    write_le32(wav.data() + 16, 16);
    write_le16(wav.data() + 20, 1);     // PCM
    write_le16(wav.data() + 22, 1);     // Mono
    write_le32(wav.data() + 24, 16000); // Rate
    write_le32(wav.data() + 28, 32000); // ByteRate
    write_le16(wav.data() + 32, 2);     // BlockAlign
    write_le16(wav.data() + 34, 16);    // BitsPerSample
    memcpy(wav.data() + 36, "data", 4);
    write_le32(wav.data() + 40, data_bytes);
    if (data_bytes > 0) {
        memcpy(wav.data() + 44, samples.data(), data_bytes);
    }
    return wav;
}

json::Value AudioEngine::get_status_json() {
    using json::Value;
    Value obj = Value::make_obj();
    obj["captureEnabled"] = Value::make_bool(capture_enabled_.load());
    obj["sampleRate"] = Value::make_int(active_sample_rate_.load());
    obj["channels"] = Value::make_int(active_channels_.load());
    obj["playingTts"] = Value::make_bool(playing_active_.load());
    obj["agcGain"] = Value::make_num(std::round(last_agc_gain_.load() * 100.0) / 100.0);
    obj["noiseFloor"] = Value::make_num(std::round(last_noise_floor_.load()));
    const bool live = active_channels_.load() > 0 && capture_enabled_.load() && !mic_muted();
    const int source = live ? aec_source_.load() : 0;
    const bool active = source && aec_active_.load();
    const int ns = live ? ns_level_.load() : -1;
    obj["erleDb"] = Value::make_num(active ? std::round(last_erle_db_.load() * 10.0) / 10.0 : 0.0);
    obj["aecEngine"] = Value::make_str(source == 3 ? "Yandex VQE (installed library)" : source ? "WebRTC AEC3" : "OFF");
    obj["aecReference"] = Value::make_str(source == 3 ? "speaker_adc_C0D0c" : source == 2 ? "loopback" : source == 1 ? "playback" : "none");
    obj["stockFeedbackRms"] = Value::make_num(source == 3 ? stock_feedback_rms_.load() : 0.0f);
    obj["sourceMicChannels"] = Value::make_int(source == 3 ? 7 : active_channels_.load());
    obj["stockSpotterReady"] = Value::make_bool(source == 3 && stock_spotter_ready_.load());
    obj["stockSpotterDetections"] = Value::make_int(stock_spotter_detections_.load());
    obj["aecActive"] = Value::make_bool(active);
    obj["aecAligned"] = Value::make_bool(active && echo_reference_aligned());
    obj["aecDelayMs"] = Value::make_int(active ? aec_delay_ms_.load() : 0);
    obj["apmErrors"] = Value::make_int(static_cast<int>(apm_errors_.load()));
    obj["nsEngine"] = Value::make_str(source == 3 ? "Yandex VQE (preset)" : ns >= 0 ? "WebRTC NS2" : "OFF");
    obj["nsLevel"] = Value::make_str(source == 3 ? "factory" : ns < 0 ? "off" : ns == 3 ? "adaptive" : ns == 1 ? "moderate" : "high");

    Value meters = Value::make_arr();
    {
        std::lock_guard<std::mutex> lk(stat_mu_);
        obj["backend"] = Value::make_str(capture_backend_);
        obj["captureError"] = Value::make_str(capture_error_);
        obj["captureErrorDetail"] = Value::make_str(capture_error_detail_);
        obj["captureBusyHolder"] = Value::make_str(capture_busy_holder_);
        obj["playbackError"] = Value::make_str(playback_error_);
        obj["playbackErrorDetail"] = Value::make_str(playback_error_detail_);
        obj["aaudioCaptureError"] = Value::make_str(aaudio_capture_error_);
        obj["aaudioPlaybackError"] = Value::make_str(aaudio_playback_error_);
        obj["hwCardIndex"] = Value::make_int(hw_card_index_);
        obj["cardsSummary"] = Value::make_str(cards_summary_);
        obj["pcmCardPresent"] = Value::make_bool(pcm_card_present_);
        obj["monoRms"] = Value::make_num(mono_rms_);
        for (float v : ch_rms_) {
            meters.push(Value::make_num(std::round(v)));
        }
    }
    obj["halRecoveries"] = Value::make_int(hal_recoveries_.load());
    obj["halRecoveryExhausted"] = Value::make_bool(hal_recovery_exhausted_.load());
    obj["halRecoveryGaveUp"] = Value::make_bool(hal_recovery_gave_up_.load());
    obj["halRecoveryMaxAttempts"] = Value::make_int(AudioRecoveryTracker::kMaxConsecutiveRestarts);
    obj["channelRms"] = std::move(meters);
    return obj;
}

void AudioEngine::run_cli_probe() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    printf("=== OpenStation Audio Probe ===\n");
    if (!g_aa.load()) {
        printf("ERROR: cannot load libaaudio.so\n");
        return;
    }

    const int cfgs[][3] = {
        {16, 48000, AAUDIO_INPUT_PRESET_UNPROCESSED},
        {16, 16000, AAUDIO_INPUT_PRESET_VOICE_RECOGNITION},
        {2, 48000, AAUDIO_INPUT_PRESET_VOICE_RECOGNITION},
        {1, 16000, AAUDIO_INPUT_PRESET_GENERIC},
    };
    for (const auto& c : cfgs) {
        AAudioStream* s = open_aaudio_input(c[0], c[1], c[2]);
        printf("Try AAudio ch=%d rate=%d preset=%d -> %s\n",
               c[0], c[1], c[2], s ? "OK" : "FAIL");
        if (s) {
            int32_t ch = g_aa.stream_getChannelCount(s);
            int32_t rate = g_aa.stream_getSampleRate(s);
            printf("  Actual: rate=%d ch=%d fmt=%d\n", rate, ch, g_aa.stream_getFormat(s));
            aaudio_result_t st = g_aa.stream_requestStart(s);
            if (st == AAUDIO_OK) {
                int32_t frames = rate / 10; // 100 ms * 5 = 500 ms
                std::vector<int16_t> buf(static_cast<size_t>(frames) * ch);
                double sq[16] = {0};
                int64_t tot_f = 0;
                for (int r = 0; r < 5; ++r) {
                    aaudio_result_t n = g_aa.stream_read(s, buf.data(), frames, 500000000LL);
                    if (n > 0) {
                        tot_f += n;
                        for (int f = 0; f < n; ++f) {
                            for (int k = 0; k < std::min(ch, 16); ++k) {
                                double v = buf[f * ch + k];
                                sq[k] += v * v;
                            }
                        }
                    }
                }
                printf("  Captured %lld frames. Per-ch RMS:\n", static_cast<long long>(tot_f));
                for (int k = 0; k < std::min(ch, 16); ++k) {
                    double rms = tot_f > 0 ? std::sqrt(sq[k] / tot_f) : 0.0;
                    printf("    ch[%2d] = %.1f\n", k, rms);
                }
                g_aa.stream_requestStop(s);
            } else {
                printf("  requestStart FAILED: %d (%s)\n", st, g_aa.err_str(st));
            }
            g_aa.stream_close(s);
        }
    }

    const auto asound_probe = hw::probe_live_asound();
    const std::string i2c_codecs = hw::scan_sysfs_i2c_audio_codecs();
    printf("ALSA cards: %s (primary hw card=%d)\n",
           asound_probe.cards_summary.c_str(), asound_probe.hw_card_index());
    printf("I2C audio codecs: %s\n", i2c_codecs.empty() ? "none" : i2c_codecs.c_str());

    if (asound_probe.has_hw_card()) {
        const auto cands = hw::select_capture_pcm_candidates(asound_probe.pcm_entries, asound_probe.hw_card_index());
        for (const auto& cand : cands) {
            errno = 0;
            unsigned int probe_per = 1024;
            std::string stage_err;
            int pcm_fd = open_alsa_pcm(cand.dev_path.c_str(), true, 48000, 16, SNDRV_PCM_FORMAT_S16_LE,
                                       1024, 4, &probe_per, &stage_err);
            printf("Raw ALSA 16ch %s (%s, period=%u): %s\n", cand.dev_path.c_str(), cand.port_name.c_str(),
                   probe_per, pcm_fd >= 0 ? "OPENED & CONFIGURED" : stage_err.c_str());
            if (pcm_fd >= 0) {
                std::vector<int16_t> buf(probe_per * 16);
                double sq[16] = {0};
                long tot_f = 0;
                for (int r = 0; r < 10; ++r) {
                    struct snd_xferi xfer {};
                    xfer.buf = buf.data();
                    xfer.frames = probe_per;
                    if (ioctl(pcm_fd, SNDRV_PCM_IOCTL_READI_FRAMES, &xfer) == 0 && xfer.result > 0) {
                        tot_f += static_cast<long>(xfer.result);
                        for (long f = 0; f < static_cast<long>(xfer.result); ++f) {
                            for (int k = 0; k < 16; ++k) {
                                double v = buf[f * 16 + k];
                                sq[k] += v * v;
                            }
                        }
                    }
                }
                printf("  Raw ALSA captured %ld frames. Per-ch RMS:\n", tot_f);
                for (int k = 0; k < 16; ++k) {
                    printf("    ch[%2d] = %.1f\n", k, tot_f > 0 ? std::sqrt(sq[k] / tot_f) : 0.0);
                }
                ioctl(pcm_fd, SNDRV_PCM_IOCTL_DROP);
                ::close(pcm_fd);
                break;
            }
        }
    } else {
        printf("Raw ALSA capture skipped: AMLAUGESOUND card missing\n");
    }
    usleep(80000);
}

} // namespace openstation
