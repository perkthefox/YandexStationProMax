#include "assistant/giga_ezh_spotter.hpp"
#include "assistant/fft512.hpp"

#include "utils/logger.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <dlfcn.h>
#include <random>
#include <sys/stat.h>
#include <unistd.h>

namespace openstation {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr int kDitherSize = 16000;
constexpr float kDitherVal = 1e-8f;
constexpr float kPreemCoef = 0.97f;
// GigaEdge config.yaml uses timer=12 chunks of 50 ms (~600-700 ms); our inference step is 80 ms.
constexpr int kQuietSuppressSteps = 9; // 9 * 80 ms = 720 ms burst suppression after last hit

inline bool file_readable(const std::string& p) {
    struct stat st{};
    return !p.empty() && ::stat(p.c_str(), &st) == 0 && st.st_size > 1024;
}

inline int64_t file_size_bytes(const std::string& p) {
    struct stat st{};
    return (!p.empty() && ::stat(p.c_str(), &st) == 0) ? static_cast<int64_t>(st.st_size) : 0;
}

// Slaney mel scale (exact port from GigaEdge tri_filterbank.cc / librosa).
inline double slaney_hz_to_mel(double freq) {
    constexpr double f_sp = 200.0 / 3.0;
    constexpr double min_log_hz = 1000.0;
    constexpr double min_log_mel = min_log_hz / f_sp;
    const double logstep = std::log(6.4) / 27.0;
    if (freq >= min_log_hz) return min_log_mel + std::log(freq / min_log_hz) / logstep;
    return freq / f_sp;
}

inline double slaney_mel_to_hz(double mel) {
    constexpr double f_sp = 200.0 / 3.0;
    constexpr double min_log_hz = 1000.0;
    constexpr double min_log_mel = min_log_hz / f_sp;
    const double logstep = std::log(6.4) / 27.0;
    if (mel >= min_log_mel) return min_log_hz * std::exp(logstep * (mel - min_log_mel));
    return f_sp * mel;
}

inline std::vector<float> linspace_f(float start, float end, int num) {
    std::vector<float> out;
    if (num <= 0) return out;
    if (num == 1) {
        out.push_back(start);
        return out;
    }
    out.reserve(static_cast<size_t>(num));
    const float delta = (end - start) / static_cast<float>(num - 1);
    for (int i = 0; i < num - 1; ++i) out.push_back(start + delta * static_cast<float>(i));
    out.push_back(end);
    return out;
}

struct MelExtractor {
    std::vector<float> dither;
    std::array<float, GigaEzhSpotter::kFrameSamples> window{};
    std::vector<float> mel_bank; // [kNumBins * kNumMels] row-major like TriFilterbank
    Radix2Fft512 fft;
    size_t dither_pos = 0;

    MelExtractor() : dither(kDitherSize), mel_bank(GigaEzhSpotter::kNumBins * GigaEzhSpotter::kNumMels, 0.0f) {
        std::mt19937 rng(123456);
        std::uniform_real_distribution<float> dist(-1.0f, 1.0f);
        for (int i = 0; i < kDitherSize; ++i) dither[static_cast<size_t>(i)] = kDitherVal * dist(rng);

        // Symmetric Hanning window (is_window_periodic = false).
        for (int i = 0; i < GigaEzhSpotter::kFrameSamples; ++i) {
            window[static_cast<size_t>(i)] = static_cast<float>(
                0.5 * (1.0 - std::cos(2.0 * kPi * static_cast<double>(i) /
                                      static_cast<double>(GigaEzhSpotter::kFrameSamples - 1))));
        }

        const auto freqs = linspace_f(0.0f, 8000.0f, GigaEzhSpotter::kNumBins);
        const float min_mel = static_cast<float>(slaney_hz_to_mel(0.0));
        const float max_mel = static_cast<float>(slaney_hz_to_mel(8000.0));
        auto mels = linspace_f(min_mel, max_mel, GigaEzhSpotter::kNumMels + 2);
        for (auto& m : mels) m = static_cast<float>(slaney_mel_to_hz(static_cast<double>(m)));

        for (int i = 0; i < GigaEzhSpotter::kNumBins; ++i) {
            for (int j = 0; j < GigaEzhSpotter::kNumMels; ++j) {
                const float lo = (freqs[static_cast<size_t>(i)] - mels[static_cast<size_t>(j)]) /
                                 (mels[static_cast<size_t>(j + 1)] - mels[static_cast<size_t>(j)]);
                const float hi = (mels[static_cast<size_t>(j + 2)] - freqs[static_cast<size_t>(i)]) /
                                 (mels[static_cast<size_t>(j + 2)] - mels[static_cast<size_t>(j + 1)]);
                mel_bank[static_cast<size_t>(i * GigaEzhSpotter::kNumMels + j)] = std::max(0.0f, std::min(lo, hi));
            }
        }
    }

    void reset() { dither_pos = 0; }

    void compute_frame(const float* raw_320, float* out_64) {
        std::array<float, GigaEzhSpotter::kFrameSamples> f{};
        for (int i = 0; i < GigaEzhSpotter::kFrameSamples; ++i) {
            f[static_cast<size_t>(i)] = raw_320[i] + dither[(dither_pos + static_cast<size_t>(i)) % kDitherSize];
        }
        dither_pos = (dither_pos + GigaEzhSpotter::kStrideSamples) % kDitherSize;

        // Pre-emphasis (exact match to GigaEdge pre_emphasis.cc).
        for (int i = GigaEzhSpotter::kFrameSamples - 1; i > 0; --i) {
            f[static_cast<size_t>(i)] -= kPreemCoef * f[static_cast<size_t>(i - 1)];
        }
        f[0] *= (1.0f - kPreemCoef);

        for (int i = 0; i < GigaEzhSpotter::kFrameSamples; ++i) {
            f[static_cast<size_t>(i)] *= window[static_cast<size_t>(i)];
        }

        std::array<float, GigaEzhSpotter::kNumBins> mag{};
        fft.magnitude<GigaEzhSpotter::kFrameSamples>(f.data(), mag.data());

        for (int j = 0; j < GigaEzhSpotter::kNumMels; ++j) {
            float acc = 0.0f;
            for (int i = 0; i < GigaEzhSpotter::kNumBins; ++i) {
                acc += mag[static_cast<size_t>(i)] * mel_bank[static_cast<size_t>(i * GigaEzhSpotter::kNumMels + j)];
            }
            out_64[j] = std::log(std::max(acc, 1e-12f));
        }
    }
};

// Minimal opaque TFLite C API declarations (ABI-stable across TFLite 2.x / LiteRT 1.x).
struct TfLiteModel;
struct TfLiteInterpreterOptions;
struct TfLiteInterpreter;
struct TfLiteTensor;

struct TfLiteApi {
    void* handle = nullptr;
    TfLiteModel* (*model_create_from_file)(const char*) = nullptr;
    void (*model_delete)(TfLiteModel*) = nullptr;
    TfLiteInterpreterOptions* (*options_create)() = nullptr;
    void (*options_set_num_threads)(TfLiteInterpreterOptions*, int32_t) = nullptr;
    void (*options_delete)(TfLiteInterpreterOptions*) = nullptr;
    TfLiteInterpreter* (*interpreter_create)(const TfLiteModel*, const TfLiteInterpreterOptions*) = nullptr;
    void (*interpreter_delete)(TfLiteInterpreter*) = nullptr;
    int (*allocate_tensors)(TfLiteInterpreter*) = nullptr;
    int (*invoke)(TfLiteInterpreter*) = nullptr;
    int32_t (*get_input_count)(const TfLiteInterpreter*) = nullptr;
    int32_t (*get_output_count)(const TfLiteInterpreter*) = nullptr;
    TfLiteTensor* (*get_input)(const TfLiteInterpreter*, int32_t) = nullptr;
    const TfLiteTensor* (*get_output)(const TfLiteInterpreter*, int32_t) = nullptr;
    size_t (*tensor_bytes)(const TfLiteTensor*) = nullptr;
    int (*tensor_copy_from)(TfLiteTensor*, const void*, size_t) = nullptr;
    int (*tensor_copy_to)(const TfLiteTensor*, void*, size_t) = nullptr;

    bool load_lib(const std::string& path, std::string& err) {
        if (handle) return true;
        handle = ::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!handle) {
            const char* de = ::dlerror();
            err = std::string("dlopen ") + path + ": " + (de ? de : "unknown");
            return false;
        }
        auto sym = [&](auto& fn, const char* name) -> bool {
            void* p = ::dlsym(handle, name);
            if (!p) {
                err = std::string("missing symbol ") + name;
                return false;
            }
            std::memcpy(&fn, &p, sizeof(fn));
            return true;
        };
        const bool ok =
            sym(model_create_from_file, "TfLiteModelCreateFromFile") &&
            sym(model_delete, "TfLiteModelDelete") &&
            sym(options_create, "TfLiteInterpreterOptionsCreate") &&
            sym(options_set_num_threads, "TfLiteInterpreterOptionsSetNumThreads") &&
            sym(options_delete, "TfLiteInterpreterOptionsDelete") &&
            sym(interpreter_create, "TfLiteInterpreterCreate") &&
            sym(interpreter_delete, "TfLiteInterpreterDelete") &&
            sym(allocate_tensors, "TfLiteInterpreterAllocateTensors") &&
            sym(invoke, "TfLiteInterpreterInvoke") &&
            sym(get_input_count, "TfLiteInterpreterGetInputTensorCount") &&
            sym(get_output_count, "TfLiteInterpreterGetOutputTensorCount") &&
            sym(get_input, "TfLiteInterpreterGetInputTensor") &&
            sym(get_output, "TfLiteInterpreterGetOutputTensor") &&
            sym(tensor_bytes, "TfLiteTensorByteSize") &&
            sym(tensor_copy_from, "TfLiteTensorCopyFromBuffer") &&
            sym(tensor_copy_to, "TfLiteTensorCopyToBuffer");
        if (!ok) {
            ::dlclose(handle);
            handle = nullptr;
            return false;
        }
        return true;
    }

    ~TfLiteApi() {
        if (handle) {
            ::dlclose(handle);
            handle = nullptr;
        }
    }
};

} // namespace

struct GigaEzhSpotter::Impl {
    std::mutex mu;
    TfLiteApi api;
    TfLiteModel* model = nullptr;
    TfLiteInterpreterOptions* opts = nullptr;
    TfLiteInterpreter* interp = nullptr;
    int32_t num_inputs = 0;
    int32_t num_outputs = 0;
    size_t audio_input_bytes = 0;
    size_t pred_output_bytes = 0;
    std::vector<std::vector<uint8_t>> states; // states[i] mirrors input[i+1] / output[i+1]

    MelExtractor mel;
    std::vector<float> pcm_buf;
    std::vector<float> feat_batch; // accumulates up to kStepFrames * kNumMels (512)
    int quiet_steps_left = 0;
    double ema_ms = 0.0;

    void clear_model() {
        if (interp && api.interpreter_delete) {
            api.interpreter_delete(interp);
            interp = nullptr;
        }
        if (opts && api.options_delete) {
            api.options_delete(opts);
            opts = nullptr;
        }
        if (model && api.model_delete) {
            api.model_delete(model);
            model = nullptr;
        }
        states.clear();
        num_inputs = 0;
        num_outputs = 0;
        audio_input_bytes = 0;
        pred_output_bytes = 0;
    }

    void reset_states_locked() {
        mel.reset();
        pcm_buf.clear();
        feat_batch.clear();
        quiet_steps_left = 0;
        for (auto& s : states) std::fill(s.begin(), s.end(), 0);
    }

    ~Impl() { clear_model(); }
};

GigaEzhSpotter::GigaEzhSpotter() : impl_(std::make_unique<Impl>()) {}

GigaEzhSpotter::~GigaEzhSpotter() { unload(); }

bool GigaEzhSpotter::load(const std::string& model_path,
                          const std::string& lib_path,
                          int num_threads,
                          std::string* err_out) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    loaded_.store(false, std::memory_order_release);
    impl_->clear_model();

    auto fail = [&](const std::string& msg) {
        {
            std::lock_guard<std::mutex> el(err_mu_);
            last_error_ = msg;
        }
        if (err_out) *err_out = msg;
        LOGW("GigaEzh", "Load failed: %s", msg.c_str());
        return false;
    };

    if (!file_readable(lib_path)) return fail("Не найдена библиотека " + lib_path);
    if (!file_readable(model_path)) return fail("Не найдена модель " + model_path);

    std::string err;
    if (!impl_->api.load_lib(lib_path, err)) return fail(err);

    impl_->model = impl_->api.model_create_from_file(model_path.c_str());
    if (!impl_->model) return fail("TfLiteModelCreateFromFile failed");

    impl_->opts = impl_->api.options_create();
    if (!impl_->opts) {
        impl_->clear_model();
        return fail("TfLiteInterpreterOptionsCreate failed");
    }
    impl_->api.options_set_num_threads(impl_->opts, std::clamp(num_threads, 1, 4));

    impl_->interp = impl_->api.interpreter_create(impl_->model, impl_->opts);
    if (!impl_->interp) {
        impl_->clear_model();
        return fail("TfLiteInterpreterCreate failed");
    }
    if (impl_->api.allocate_tensors(impl_->interp) != 0) {
        impl_->clear_model();
        return fail("TfLiteInterpreterAllocateTensors failed");
    }

    impl_->num_inputs = impl_->api.get_input_count(impl_->interp);
    impl_->num_outputs = impl_->api.get_output_count(impl_->interp);
    if (impl_->num_inputs < 1 || impl_->num_outputs < 1 || impl_->num_inputs != impl_->num_outputs) {
        impl_->clear_model();
        return fail("Unexpected tensor counts in hotword.tflite");
    }

    impl_->audio_input_bytes = impl_->api.tensor_bytes(impl_->api.get_input(impl_->interp, 0));
    impl_->pred_output_bytes = impl_->api.tensor_bytes(impl_->api.get_output(impl_->interp, 0));
    const size_t expected_in = static_cast<size_t>(kStepFrames * kNumMels) * sizeof(float);
    if (impl_->audio_input_bytes != expected_in || impl_->pred_output_bytes < 2 * sizeof(float)) {
        impl_->clear_model();
        return fail("Unexpected input/output tensor size in hotword.tflite");
    }

    impl_->states.resize(static_cast<size_t>(impl_->num_inputs - 1));
    for (int32_t i = 1; i < impl_->num_inputs; ++i) {
        const size_t ib = impl_->api.tensor_bytes(impl_->api.get_input(impl_->interp, i));
        const size_t ob = impl_->api.tensor_bytes(impl_->api.get_output(impl_->interp, i));
        if (ib != ob) {
            impl_->clear_model();
            return fail("State tensor mismatch at index " + std::to_string(i));
        }
        impl_->states[static_cast<size_t>(i - 1)].assign(ib, 0);
    }

    impl_->reset_states_locked();
    {
        std::lock_guard<std::mutex> el(err_mu_);
        last_error_.clear();
        loaded_model_path_ = model_path;
    }
    loaded_.store(true, std::memory_order_release);
    LOGI("GigaEzh", "Loaded spotter.gigaezh (%d states, threads=%d, thr=%.3f)",
         impl_->num_inputs - 1, std::clamp(num_threads, 1, 4), threshold_.load());
    return true;
}

void GigaEzhSpotter::unload() {
    std::lock_guard<std::mutex> lk(impl_->mu);
    loaded_.store(false, std::memory_order_release);
    impl_->clear_model();
}

void GigaEzhSpotter::set_threshold(float threshold) {
    threshold_.store(std::clamp(threshold, 0.10f, 0.99f), std::memory_order_relaxed);
}

void GigaEzhSpotter::reset() {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->reset_states_locked();
}

std::vector<float> GigaEzhSpotter::extract_features_for_test(const float* norm_samples, size_t count) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    std::vector<float> out;
    if (!norm_samples || count < static_cast<size_t>(kFrameSamples)) return out;
    MelExtractor tmp;
    std::array<float, kNumMels> feat{};
    for (size_t off = 0; off + kFrameSamples <= count; off += kStrideSamples) {
        tmp.compute_frame(norm_samples + off, feat.data());
        out.insert(out.end(), feat.begin(), feat.end());
    }
    return out;
}

bool GigaEzhSpotter::feed_pcm16(const int16_t* samples, size_t count) {
    if (!samples || count == 0 || !loaded_.load(std::memory_order_acquire)) return false;
    std::vector<float> norm(count);
    for (size_t i = 0; i < count; ++i) norm[i] = static_cast<float>(samples[i]) / 32768.0f;
    return feed_16k(norm.data(), count, true);
}

bool GigaEzhSpotter::feed_16k(const float* samples, size_t count, bool already_normalized) {
    if (!samples || count == 0 || !loaded_.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (!impl_->interp) return false;

    const size_t old_sz = impl_->pcm_buf.size();
    impl_->pcm_buf.resize(old_sz + count);
    if (already_normalized) {
        std::memcpy(impl_->pcm_buf.data() + old_sz, samples, count * sizeof(float));
    } else {
        for (size_t i = 0; i < count; ++i) {
            impl_->pcm_buf[old_sz + i] = std::clamp(samples[i] / 32768.0f, -1.0f, 1.0f);
        }
    }

    std::array<float, kNumMels> feat{};
    size_t consumed = 0;
    while (consumed + kFrameSamples <= impl_->pcm_buf.size()) {
        impl_->mel.compute_frame(impl_->pcm_buf.data() + consumed, feat.data());
        impl_->feat_batch.insert(impl_->feat_batch.end(), feat.begin(), feat.end());
        consumed += kStrideSamples;
    }
    if (consumed > 0) {
        impl_->pcm_buf.erase(impl_->pcm_buf.begin(), impl_->pcm_buf.begin() + static_cast<ptrdiff_t>(consumed));
    }

    bool triggered = false;
    const size_t batch_floats = static_cast<size_t>(kStepFrames * kNumMels);
    const float thr = threshold_.load(std::memory_order_relaxed);
    std::vector<float> pred(impl_->pred_output_bytes / sizeof(float), 0.0f);

    while (impl_->feat_batch.size() >= batch_floats) {
        auto* in0 = impl_->api.get_input(impl_->interp, 0);
        if (impl_->api.tensor_copy_from(in0, impl_->feat_batch.data(), impl_->audio_input_bytes) != 0) break;
        for (int32_t i = 1; i < impl_->num_inputs; ++i) {
            auto* st_in = impl_->api.get_input(impl_->interp, i);
            const auto& buf = impl_->states[static_cast<size_t>(i - 1)];
            impl_->api.tensor_copy_from(st_in, buf.data(), buf.size());
        }

        const auto t0 = std::chrono::steady_clock::now();
        const int rc = impl_->api.invoke(impl_->interp);
        const double dt_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (rc != 0) break;

        impl_->ema_ms = (impl_->ema_ms <= 0.0) ? dt_ms : (impl_->ema_ms * 0.85 + dt_ms * 0.15);
        avg_invoke_ms_.store(impl_->ema_ms, std::memory_order_relaxed);
        steps_.fetch_add(1, std::memory_order_relaxed);

        // Copy updated recurrent/conv states back for next 80 ms step.
        for (int32_t i = 1; i < impl_->num_outputs; ++i) {
            const auto* st_out = impl_->api.get_output(impl_->interp, i);
            auto& buf = impl_->states[static_cast<size_t>(i - 1)];
            impl_->api.tensor_copy_to(st_out, buf.data(), buf.size());
        }

        const auto* out0 = impl_->api.get_output(impl_->interp, 0);
        impl_->api.tensor_copy_to(out0, pred.data(), impl_->pred_output_bytes);
        // predictions shape=[2, 2]: class 0 is "wake" (threshold 0.518), class 1 is "background".
        float wake_prob = pred[0];
        if (pred.size() >= 4) wake_prob = std::max(pred[0], pred[2]);
        last_score_.store(wake_prob, std::memory_order_relaxed);
        float prev_max = max_score_.load(std::memory_order_relaxed);
        while (wake_prob > prev_max && !max_score_.compare_exchange_weak(prev_max, wake_prob)) {}

        if (wake_prob >= thr) {
            if (impl_->quiet_steps_left == 0) {
                triggered = true;
                detections_.fetch_add(1, std::memory_order_relaxed);
                LOGI("GigaEzh", "Wake 'Ёж' detected! prob=%.3f (thr=%.3f, infer=%.1fms)", wake_prob, thr, dt_ms);
            }
            // Restart quiet suppression timer on every activation inside a burst (matches config.yaml).
            impl_->quiet_steps_left = kQuietSuppressSteps;
        } else if (impl_->quiet_steps_left > 0) {
            --impl_->quiet_steps_left;
        }

        impl_->feat_batch.erase(impl_->feat_batch.begin(),
                                impl_->feat_batch.begin() + static_cast<ptrdiff_t>(batch_floats));
    }

    return triggered;
}

json::Value GigaEzhSpotter::files_status_json(const std::string& model_path, const std::string& lib_path) {
    using json::Value;
    Value out = Value::make_obj();
    const bool lib_ok = file_readable(lib_path);
    const bool mod_ok = file_readable(model_path);
    const bool eou_ok = file_readable(kDefaultEouPath);
    out["libPresent"] = Value::make_bool(lib_ok);
    out["libSize"] = Value::make_int(file_size_bytes(lib_path));
    out["modelPresent"] = Value::make_bool(mod_ok);
    out["modelSize"] = Value::make_int(file_size_bytes(model_path));
    out["eouPresent"] = Value::make_bool(eou_ok);
    out["eouSize"] = Value::make_int(file_size_bytes(kDefaultEouPath));
    out["installed"] = Value::make_bool(lib_ok && mod_ok);
    return out;
}

json::Value GigaEzhSpotter::get_status_json() const {
    using json::Value;
    Value out = files_status_json();
    out["loaded"] = Value::make_bool(loaded_.load(std::memory_order_acquire));
    out["threshold"] = Value::make_num(threshold_.load(std::memory_order_relaxed));
    out["lastScore"] = Value::make_num(last_score_.load(std::memory_order_relaxed));
    out["maxScore"] = Value::make_num(max_score_.load(std::memory_order_relaxed));
    out["avgInvokeMs"] = Value::make_num(avg_invoke_ms_.load(std::memory_order_relaxed));
    out["detections"] = Value::make_int(static_cast<int64_t>(detections_.load(std::memory_order_relaxed)));
    out["steps"] = Value::make_int(static_cast<int64_t>(steps_.load(std::memory_order_relaxed)));
    {
        std::lock_guard<std::mutex> el(err_mu_);
        out["lastError"] = Value::make_str(last_error_);
        out["modelPath"] = Value::make_str(loaded_model_path_);
    }
    return out;
}

} // namespace openstation
