#include "assistant/factory_speech.hpp"
#include "assistant/factory_detection.hpp"
#include "assistant/factory_light.hpp"
#include "assistant/fft512.hpp"
#include "utils/logger.hpp"
#include <mbedtls/sha256.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>

namespace openstation {
namespace {
using Clock = std::chrono::steady_clock;
int64_t tick() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

// Fixed members of the installed Max system APK. Do not copy vendor
// weights into the build. A different graph must be validated separately.
struct Asset { const char* path; size_t size; const char* sha; };
constexpr Asset command{"command/acoustic_model.nnet", 686840,
    "e21b1f9217ef2b67860292c1073724a1c27c2db5ca2fa0598617a335b15610cd"};
constexpr Asset vad{"vad/acoustic_model.nnet", 100149,
    "ea71b5e24fea00eee8e88ddf222419564409337222b143460795946f4227d9cc"};
constexpr Asset primary{"activation/alisa/acoustic_model.nnet", 583109,
    "a3af95cebbf1b5cb783712cc9a87772445bc8370eea5e983fa23494809007823"};
constexpr Asset alternate{"activation/yandex/acoustic_model.nnet", 588143,
    "6bd426b3a5fd135275de53c20c486dba2d9293c9ea165b687b95f1a21ccc5baf"};
constexpr Asset projection{"activation/alisa/lda.mat", 14575,
    "43f59f67a3ad3d92a95271315e30b1528e8a05866316414401f966a78c6899de"};

std::string installed(const Asset& asset) {
#ifdef __ANDROID__
    // Only the constants above enter this command. BusyBox reports a ZIP
    // trailer error after the member, so verify the bytes independently.
    const std::string cmd = std::string("/vendor/xbin/unzip -p /system/priv-app/ServicesIosdk/ServicesIosdk.apk "
        "assets/quark/spotter_models/") + asset.path + " 2>/dev/null";
    FILE* f = popen(cmd.c_str(), "r");
    if (!f) return {};
    std::string data(asset.size + 1, '\0');
    const size_t n = fread(data.data(), 1, data.size(), f);
    pclose(f);
    unsigned char hash[32];
    if (n != asset.size ||
        mbedtls_sha256(reinterpret_cast<const unsigned char*>(data.data()), n, hash, 0) != 0)
        return {};
    const char* hex = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(hash); ++i)
        if (asset.sha[2*i] != hex[hash[i] >> 4] || asset.sha[2*i+1] != hex[hash[i] & 15]) return {};
    data.resize(n);
    return data;
#else
    (void)asset;
    return {};
#endif
}

// Reader for the verified little-endian Nnet3 components. The command
// network has a second Bluetooth head, deliberately outside this vocabulary.
struct Layer {
    enum Type { Affine, Temporal, Bias, Scale, Relu, HardSwish } type;
    size_t rows = 0, cols = 0;
    std::vector<float> weights, bias;
};
struct Network {
    std::vector<Layer> layers;

    bool load(const std::string& bytes, size_t outputs) {
        size_t pos = 0;
        auto seek = [&](const char* marker) {
            pos = bytes.find(marker, pos);
            if (pos == std::string::npos) return false;
            pos += std::strlen(marker);
            return true;
        };
        auto read = [&](auto& value) {
            if (pos + sizeof(value) > bytes.size()) return false;
            std::memcpy(&value, bytes.data() + pos, sizeof(value));
            pos += sizeof(value);
            return true;
        };
        auto scalar = [&](auto& value) { return pos < bytes.size() && bytes[pos++] == 4 && read(value); };
        auto vector = [&](auto& v) {
            uint32_t n;
            if (!seek("FV ") || !scalar(n) || n != v.size()) return false;
            for (float& x : v) if (!read(x)) return false;
            return true;
        };
        layers.clear();
        size_t width = 40;
        while (layers.size() < 60 && seek("<ComponentName> ")) {
            auto& layer = layers.emplace_back();
            const auto open = bytes.find('<', pos);
            if (open == std::string::npos) return false;
            const auto kind = bytes.substr(open, bytes.find('>', open) - open);
            if (kind == "<FixedScaleComponent" || kind == "<FixedBiasComponent") {
                layer.type = kind == "<FixedScaleComponent" ? Layer::Scale : Layer::Bias;
                layer.bias.resize(width);
                if (!vector(layer.bias)) return false;
            } else if (kind == "<RectifiedLinearComponent" || kind == "<hardswish") {
                layer.type = kind == "<hardswish" ? Layer::HardSwish : Layer::Relu;
            } else {
                if (kind == "<Q16FixedAffineComponent") layer.type = Layer::Affine;
                else if (kind == "<Q16GroupConvCorouComponent") layer.type = Layer::Temporal;
                else return false;
                uint32_t rows, cols;
                float factor;
                if (!seek("<S> ") || !scalar(factor) || !seek("SIM ") || !scalar(rows) || !scalar(cols))
                    return false;
                if (!rows || rows > 356 || !cols || cols > 356 ||
                    (layer.type == Layer::Temporal ? rows != width : cols != width)) return false;
                width = layer.rows = rows;
                layer.cols = cols;
                layer.weights.resize(rows * cols);
                layer.bias.resize(rows);
                for (auto& x : layer.weights) {
                    int16_t q;
                    if (!read(q)) return false;
                    x = q * factor;
                }
                if (!vector(layer.bias)) return false;
                if (width == outputs) return true;
            }
        }
        return false;
    }
};

float dot(const float* x, const float* y, size_t n) {
    // Independent accumulators let the ARM compiler vectorize without
    // relaxing floating point semantics across the daemon.
    float a = 0, b = 0, c = 0, d = 0;
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        a += x[i]*y[i]; b += x[i+1]*y[i+1];
        c += x[i+2]*y[i+2]; d += x[i+3]*y[i+3];
    }
    for (; i < n; ++i) a += x[i]*y[i];
    return (a+b)+(c+d);
}

class Decoder {
    struct Memory { std::vector<float> data; size_t head = 0; };
    std::vector<Memory> history_;
    const Network* model_ = nullptr;
public:
    void set(const Network& net) {
        model_ = &net;
        history_.clear();
        for (auto& l : net.layers) if (l.type == Layer::Temporal)
            history_.push_back({std::vector<float>(2*l.rows*l.cols), 0});
    }
    void reset() {
        for (auto& h : history_) {
            std::fill(h.data.begin(), h.data.end(), 0.f);
            h.head = 0;
        }
    }
    void infer(const float* features, float* scores) {
        float first[356], second[356];
        float *input = first, *output = second;
        std::copy_n(features, 40, input);
        size_t width = 40, temporal = 0;
        for (const auto& layer : model_->layers) {
            switch (layer.type) {
            case Layer::Bias:
                for (size_t i=0; i<width; ++i) input[i] += layer.bias[i];
                continue;
            case Layer::Scale:
                for (size_t i=0; i<width; ++i) input[i] *= layer.bias[i];
                continue;
            case Layer::Relu:
                for (size_t i=0; i<width; ++i) input[i] = std::max(input[i], 0.f);
                continue;
            case Layer::HardSwish:
                for (size_t i=0; i<width; ++i) input[i] *= std::clamp(input[i]+3.f,0.f,6.f)/6.f;
                continue;
            default: break;
            }
            const auto n = layer.cols;
            auto* h = layer.type == Layer::Temporal ? &history_[temporal++] : nullptr;
            for (size_t row = 0; row < layer.rows; ++row) {
                const float* x = input;
                if (h) {
                    // Mirrored ring supplies chronological samples to a
                    // per-channel FIR. Right context contributes to latency.
                    auto* history = h->data.data() + row * 2 * n;
                    history[h->head] = history[h->head + n] = input[row];
                    x = history + h->head + 1;
                }
                output[row] = layer.bias[row] + dot(layer.weights.data() + row*n, x, n);
            }
            if (h) h->head = (h->head + 1) % n;
            width = layer.rows;
            std::swap(input, output);
        }
        const float peak = *std::max_element(input, input + width);
        float sum = 0;
        for (size_t i=0; i<width; ++i) sum += scores[i] = std::exp(input[i]-peak);
        for (size_t i=0; i<width; ++i) scores[i] /= sum;
    }
};

template<size_t N> struct MelBank {
    struct Bin { size_t left; float fraction; };
    std::array<Bin, 257> bins{};
    MelBank() {
        auto mel = [](double hz) { return std::log1p(hz / 700); };
        for (size_t k = 1; k < 256; ++k) {
            const double b = (N+1) * (mel(k * 31.25) - mel(20)) / (mel(8000) - mel(20));
            const auto idx = static_cast<size_t>(b);
            bins[k] = {idx, static_cast<float>(b - idx)};
        }
    }
    void apply(const float* magnitude, float* out) const {
        float energy[N+2]{};
        for (size_t i = 1; i < 256; ++i) {
            const auto bin = bins[i];
            const float power = magnitude[i] * magnitude[i];
            energy[bin.left] += power * (1 - bin.fraction);
            energy[bin.left+1] += power * bin.fraction;
        }
        for (size_t i=0; i<N; ++i) out[i] = std::log(std::max(energy[i+1], 1e-7f));
    }
};

struct Models {
    Network commands, activity, name, second;
    Radix2Fft512 fft;
    MelBank<40> mel;
    MelBank<23> cepstral;
    std::array<float, 400> window{};
    float dct[13][23]{};
    float lda[40][91]{};
    bool first_ok = false, second_ok = false, vad_ok = false;
    bool load() {
        if (!commands.load(installed(command), 22)) return false;
        vad_ok = activity.load(installed(vad), 2);
        auto matrix = installed(projection);
        first_ok = matrix.size() == sizeof(lda) + 15 && name.load(installed(primary), 2);
        if (first_ok) std::memcpy(lda, matrix.data()+15, sizeof(lda));
        second_ok = second.load(installed(alternate), 2);
        constexpr double pi = 3.14159265358979323846;
        for (size_t i = 0; i < window.size(); ++i)
            window[i] = std::pow(0.5 - 0.5 * std::cos(2*pi*i/399), 0.85);
        for (int k=1; k<13; ++k)
            for (int j=0; j<23; ++j)
                dct[k][j] = std::sqrt(2./23) * std::cos(pi*k*(j+.5)/23) * (1+11*std::sin(pi*k/22));
        return true;
    }
};
using Word = FactorySpeech::Word;
using Scores = std::array<float, FactorySpeech::Count>;
// Values from the installed command graph. Both next-track labels and both
// resume labels share an action, with independent confidence thresholds.
constexpr int labels[] = {12, 13, 16, 17, 14, 1, 2, 10, 15, 11};
constexpr float thresholds[] = {.7f, .105f, .326f, .609f, .238f, .705f, .284f, .681f, .2f, .451f};
constexpr Word actions[] = {Word::Stop, Word::Enough, Word::Louder, Word::Quieter,
    Word::Pause, Word::Next, Word::Previous, Word::Play, Word::Next, Word::Play};

struct Result {
    Scores scores{};
    Word word = Word::Count;
    FactoryVad::Phase phase = FactoryVad::Phase::Quiet;
};

// One streaming state per audio direction. PCM is never written to disk.
class Stream {
    const Models& models_;
    Decoder commands_, activity_, wake_;
    FactoryLight lights_;
    bool alt_ = false, reference_ = false;
    std::array<float,400> pcm_{};
    size_t used_ = 0, frames_ = 0;
    std::array<std::array<float,8>,10> command_scores_{};
    std::array<float,16> wake_scores_{};
    std::array<std::array<float,13>,600> means_{};
    std::array<double,13> sum_{};
    std::array<float,91> splice_{};
    FactoryVad vad_;
    uint32_t rng_ = 42;

    void project(float energy, const float* spectrum, float* features) {
        float mel[23];
        models_.cepstral.apply(spectrum, mel);
        // Causal 6 s cepstral mean, seven frames, then the APK's 40x91 LDA.
        auto& row = means_[frames_ % means_.size()];
        std::memmove(splice_.data(), splice_.data()+13, 78*sizeof(float));
        for (size_t i=0; i<13; ++i) {
            const float coefficient = i ? dot(mel, models_.dct[i], 23) : energy;
            sum_[i] += coefficient - row[i];
            row[i] = coefficient;
            splice_[78+i] = coefficient - sum_[i] / std::min(frames_+1, means_.size());
        }
        for (size_t i=0; i<40; ++i) features[i] = dot(splice_.data(), models_.lda[i], 91);
    }

    Result step() {
        float mean = 0;
        for (float x : pcm_) mean += x;
        mean /= pcm_.size();
        float prev = pcm_.front() - mean, energy = 0;
        float frame[400], magnitude[257], mel[40];
        for (size_t i = 0; i < pcm_.size(); ++i) {
            const float x = pcm_[i] - mean;
            energy += x*x;
            frame[i] = (x - 0.97f * prev) * models_.window[i];
            prev = x;
        }
        models_.fft.magnitude<400>(frame, magnitude);
        models_.mel.apply(magnitude, mel);
        Result out;
        float voice = 0;
        if (models_.vad_ok && !reference_) {
            float p[2];
            activity_.infer(mel, p);
            voice = p[1];
            out.phase = vad_.observe(p[0], p[1]);
        }
        if (alt_ ? models_.second_ok : models_.first_ok) {
            float p[2], projected[40];
            if (!alt_) project(std::log(std::max(energy,1e-7f)), magnitude, projected);
            wake_.infer(alt_ ? mel : projected, p);
            wake_scores_[frames_ % 16] = p[1];
            float score = p[1];
            if (!alt_) {
                score = 0;
                for (float x : wake_scores_) score += x/16;
            }
            out.scores[Word::Wake] = score;
            if (score >= (alt_ ? .93f : .44f)) out.word = Word::Wake;
        }
        float p[22];
        commands_.infer(mel, p);
        for (size_t k=0; k<command_scores_.size(); ++k) {
            auto& recent = command_scores_[k];
            recent[frames_ % 8] = p[labels[k]];
            float value = 0;
            for (float x : recent) value += x / 8;
            auto& score = out.scores[actions[k]];
            score = std::max(score, value);
            if (value >= thresholds[k] && (out.word == Word::Count || k < 2)) out.word = actions[k];
        }
        const auto light = lights_.step(p, out.phase == FactoryVad::Phase::Talking,
                                         out.word != Word::Count, voice);
        out.scores[Word::LightOn] = light.on;
        out.scores[Word::LightOff] = light.off;
        if (out.word == Word::Count) out.word = light.word;
        ++frames_;
        return out;
    }
public:
    Stream(const Models& models, bool reference) : models_(models), reference_(reference) {
        commands_.set(models.commands);
        if (!reference && models.vad_ok) activity_.set(models.activity);
        if (models.first_ok) wake_.set(models.name);
    }
    void reset(bool alt) {
        if (alt_ != alt) {
            alt_ = alt;
            wake_.set(alt ? models_.second : models_.name);
        }
        commands_.reset();
        lights_.reset();
        activity_.reset();
        wake_.reset();
        used_ = frames_ = 0;
        vad_ = {};
        command_scores_ = {};
        wake_scores_ = {};
        means_ = {};
        splice_ = {};
        sum_ = {};
        rng_ = 42;
    }
    template<class Emit>
    void feed(const std::vector<int16_t>& samples, Emit emit) {
        for (auto sample : samples) {
            rng_ = 1664525u * rng_ + 1013904223u;
            pcm_[used_++] = sample * (1.f / 32.f) + (static_cast<float>(rng_ >> 16) - 32768.f) * 0.0000053f;
            if (used_ != pcm_.size()) continue;
            emit(step());
            used_ -= 160;
            std::memmove(pcm_.data(), pcm_.data() + 160, used_ * sizeof(float));
        }
    }
};
} // namespace

void FactorySpeech::start(Callback callback) {
    stop();
    {
        std::lock_guard<std::mutex> lock(mu_);
        quitting_ = false;
        loading_ = true;
        reference_until_ = {};
        hits_ = echoes_ = frames_ = drops_ = starts_ = ends_ = 0;
        mic_drops_ = mic_lost_ = clean_frames_ = clean_hits_ = clean_shed_ = 0;
        rejected_ = accepted_ = 0;
        for (auto& counters : volume_) counters.reset();
        last_quiet_ = {};
        lag_ = 0;
        vad_phase_ = FactoryVad::Phase::Quiet;
        for (auto& p : peak_) p = 0;
    }
    worker_ = std::thread(&FactorySpeech::run, this, std::move(callback));
}

void FactorySpeech::stop() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        quitting_ = true;
        ready_ = false;
        loading_ = false;
    }
    cv_.notify_one();
    if (worker_.joinable()) worker_.join();
    vad_phase_ = FactoryVad::Phase::Quiet;
    std::lock_guard<std::mutex> lock(mu_);
    mic_ = {};
    render_ = {};
}

void FactorySpeech::feed(const int16_t* pcm, size_t count, uint64_t epoch, bool reference, bool alt,
                         const int16_t* enhanced, bool standalone_volume) {
    if (!ready_ || !count || !pcm) return;
    const auto now = tick();
    constexpr size_t limit = 16 * 240;
    std::lock_guard<std::mutex> lock(mu_);
    if (quitting_ || !ready_) return;
    auto& q = reference ? render_ : mic_;
    const bool overflow = q.pcm.size() + count > limit;
    if (overflow) {
        ++drops_;
        if (!reference) {
            ++mic_drops_;
            mic_lost_.fetch_add(q.pcm.size()+count-std::min(count,limit));
        }
    }
    if (epoch != q.epoch || q.alternate != alt || now - q.end_ms > 240 || overflow) {
        q.alternate = alt;
        q.gap = true;
        q.pcm.clear();
        q.enhanced.clear();
        q.clean_gap=true;
    }
    if (!reference && enhanced) {
        q.enhanced.insert(q.enhanced.end(), enhanced+count-std::min(count,limit),enhanced+count);
    } else {
        q.enhanced.clear();
        q.clean_gap=true;
    }
    q.standalone_volume = !reference && standalone_volume;
    q.end_ms = now;
    q.epoch = epoch;
    q.pcm.insert(q.pcm.end(), pcm + count - std::min(count, limit), pcm + count);
    cv_.notify_one();
}

bool FactorySpeech::echoed(Word word, uint64_t epoch) const {
    std::lock_guard<std::mutex> lock(mu_);
    return reference_epoch_ == epoch && tick() < reference_until_[word];
}

void FactorySpeech::run(Callback callback) {
    Models models;
    if (!models.load()) {
        loading_ = false;
        LOGI("FactorySpeech", "No compatible command model, keeping wake decoder");
        return;
    }
    // All streams read the same immutable weights. Extra command decoding
    // uses existing post-AEC samples only during playback, never extra capture.
    Stream mic(models,false), render(models,true), clean(models,true);
    Input in, out;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (quitting_) return;
        primary_ready_ = models.first_ok && models.vad_ok;
        alternate_ready_ = models.second_ok && models.vad_ok;
        ready_ = true;
        loading_ = false;
    }
    LOGI("FactorySpeech", "Local models ready (primary=%d alternate=%d activity=%d)",
         models.first_ok, models.second_ok, models.vad_ok);
    FactoryDetection decision;
    StandaloneVolume idle;
    bool idle_mode = false;
    bool reset_clean = true;
    while (true) {
        {
            std::unique_lock<std::mutex> lock(mu_);
            auto wake = [&] { return quitting_ || !mic_.pcm.empty() || !render_.pcm.empty(); };
            if (decision.pending == Count) cv_.wait(lock, wake);
            else cv_.wait_until(lock, Clock::time_point(std::chrono::milliseconds(decision.due)), wake);
            if (quitting_) return;
            auto take = [](Input& src, Input& dest) {
                dest.pcm.clear();
                src.pcm.swap(dest.pcm);
                dest.enhanced.clear();
                src.enhanced.swap(dest.enhanced);
                dest.clean_gap=std::exchange(src.clean_gap,false);
                dest.epoch = src.epoch;
                dest.end_ms = src.end_ms;
                dest.alternate = src.alternate;
                dest.standalone_volume = src.standalone_volume;
                dest.gap = std::exchange(src.gap, false);
            };
            take(render_, out);
            take(mic_, in);
        }
        if (out.gap) render.reset(out.alternate);
        render.feed(out.pcm, [&](const Result& r) {
            for (int w = 0; w < Count; ++w) {
                if (r.scores[w] < 0.1f) continue;
                std::lock_guard<std::mutex> lock(mu_);
                if (reference_epoch_ != out.epoch) reference_until_ = {};
                reference_epoch_ = out.epoch;
                reference_until_[w] = out.end_ms + 1500;
            }
        });
        if (in.gap || (!in.pcm.empty() && idle_mode != in.standalone_volume)) {
            idle_mode = in.standalone_volume;
            idle.reset();
            if (StandaloneVolume::volume(decision.pending)) decision.reset();
        }
        if (in.gap) {
            mic.reset(in.alternate);
            vad_phase_ = FactoryVad::Phase::Quiet;
            for (auto& p : peak_) p = 0;
            decision.reset();
        }
        mic.feed(in.pcm, [&](const Result& r) {
            ++frames_;
            const auto prior = vad_phase_.load();
            if (r.phase != prior) {
                vad_phase_ = r.phase;
                if (r.phase == FactoryVad::Phase::Talking) ++starts_;
                else if (prior == FactoryVad::Phase::Talking) ++ends_;
            }
            for (int w = 0; w < Count; ++w) {
                const int value = static_cast<int>(r.scores[w] * 1000);
                if (value > peak_[w]) peak_[w] = value;
            }
            auto word = r.word;
            if (idle_mode) {
                for (Word direction : {Quieter, Louder}) {
                    auto& counts = volume_[direction == Louder];
                    if (word != direction) {
                        if (r.scores[direction] >= .2f) ++counts.weak;
                    } else if (r.phase == FactoryVad::Phase::Quiet) ++counts.quiet;
                    else if (r.phase == FactoryVad::Phase::Starting) ++counts.starting;
                    else ++counts.talking;
                }
                const float score = StandaloneVolume::volume(word) ? r.scores[word] : 0;
                QuietWindow summary;
                word = idle.observe(word, score, r.phase, r.scores[Quieter], &summary);
                if (summary.duration) {
                    std::lock_guard<std::mutex> guard(mu_);
                    last_quiet_ = summary;
                }
                if (StandaloneVolume::volume(word)) ++volume_[word == Louder].isolated;
            }
            decision.offer(word,in.epoch,in.end_ms,false);
        });
        if (in.clean_gap || in.gap) reset_clean=true;
        if (!in.enhanced.empty()) {
            // Under overload shed only the supplemental decoder. Never add
            // latency by replaying old mic blocks or delaying the primary.
            if (in.enhanced.size()>16*100 || tick()-in.end_ms>70) {
                ++clean_shed_;
                reset_clean=true;
            } else {
                if (reset_clean) clean.reset(in.alternate);
                reset_clean=false;
                clean.feed(in.enhanced,[&](const Result& r) {
                    ++clean_frames_;
                    if (!idle_mode || !StandaloneVolume::volume(r.word))
                        decision.offer(r.word,in.epoch,in.end_ms,true);
                });
            }
        }
        if (!in.pcm.empty()) lag_ = std::max<int64_t>(0, tick()-in.end_ms);
        decision.deliver(tick(),[&](Word w, uint64_t epoch) {
            if (!echoed(w,epoch)) return false;
            ++echoes_;
            if (StandaloneVolume::volume(w)) ++volume_[w == Louder].echo;
            return true;
        },[&](Word w,uint64_t epoch,bool enhanced) {
            if (!callback(w,epoch)) {
                if (StandaloneVolume::volume(w)) ++volume_[w == Louder].rejected;
                ++rejected_;
                return false;
            }
            if (StandaloneVolume::volume(w)) ++volume_[w == Louder].applied;
            ++accepted_;
            if (enhanced) ++clean_hits_;
            if (w==Stop || w==Enough) ++hits_;
            return true;
        });
    }
}
} // namespace openstation
