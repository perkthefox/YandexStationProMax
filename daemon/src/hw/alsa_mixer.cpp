#include "hw/alsa_mixer.hpp"
#include "config.hpp"
#include "hw/alsa_card_discovery.hpp"
#include "hw/hw_bus_probe.hpp"
#include "utils/logger.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sound/asound.h>
#include <sys/ioctl.h>
#if defined(__ANDROID__)
#include <sys/system_properties.h>
#endif
#include <unistd.h>

namespace openstation {

namespace {
bool write_sysfs(const char* path, const char* val) {
    int fd = open(path, O_WRONLY);
    if (fd < 0) return false;
    ssize_t n = write(fd, val, strlen(val));
    close(fd);
    return n > 0;
}

bool contains_ci(const std::string& s, const char* needle) {
    if (!needle || !*needle) return false;
    std::string low = s;
    for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    std::string n = needle;
    for (char& c : n) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return low.find(n) != std::string::npos;
}

int read_hardware_revision() {
#if defined(__ANDROID__)
    char buf[PROP_VALUE_MAX] {};
    if (__system_property_get("ro.boot.hardware.revision", buf) > 0) {
        return std::atoi(buf);
    }
#endif
    return 0;
}
} // namespace

AlsaMixer::~AlsaMixer() {
    close();
}

void AlsaMixer::close() {
    std::lock_guard<std::mutex> lk(mu_);
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    card_index_ = -1;
    hw_card_present_ = false;
}

bool AlsaMixer::init(int card) {
    const int rev = read_hardware_revision();
    const auto probe = hw::probe_live_asound();

    int target_card = card;
    std::string found_id;
    bool found_hw = false;
    if (card < 0) {
        if (probe.hw_card) {
            target_card = probe.hw_card->index;
            found_id = probe.hw_card->id;
            found_hw = true;
        }
    } else {
        target_card = card;
        for (const auto& c : probe.cards) {
            if (c.index == card) {
                found_id = c.id;
                found_hw = !hw::is_loopback_card_id(c.id) && !hw::is_loopback_card_id(c.name);
                break;
            }
        }
        if (probe.cards.empty()) {
            found_hw = true; // /proc/asound/cards unreadable fallback
        }
    }

    std::lock_guard<std::mutex> lk(mu_);
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    hw_revision_ = rev;
    cards_summary_ = probe.cards_summary;
    card_id_ = found_id;
    hw_card_present_ = false;
    card_index_ = -1;
    codec_family_ = "unknown";

    if (target_card < 0 || !found_hw) {
        if (probe.cards.empty()) {
            LOGW("AlsaMixer", "No ALSA sound cards registered in /proc/asound/cards (hw_revision=%d)", hw_revision_);
        } else {
            LOGW("AlsaMixer", "No AMLAUGESOUND hardware card found (cards=%s, hw_revision=%d); refusing virtual Loopback card",
                 cards_summary_.c_str(), hw_revision_);
        }
        return false;
    }

    char dev[64];
    snprintf(dev, sizeof(dev), "/dev/snd/controlC%d", target_card);
    fd_ = open(dev, O_RDWR | O_CLOEXEC);
    if (fd_ < 0) {
        LOGE("AlsaMixer", "Failed to open %s (%s): %s", dev, found_id.c_str(), strerror(errno));
        return false;
    }
    if (!refresh_controls()) {
        LOGE("AlsaMixer", "Failed to enumerate mixer controls on %s", dev);
        ::close(fd_);
        fd_ = -1;
        return false;
    }
    card_index_ = target_card;
    hw_card_present_ = true;
    // Bound chips are stronger evidence than aliases exposed by mixed vendor kernels.
    const auto amps = hw::scan_i2c_audio();
    if (amps.tas_bound && !amps.sy_bound &&
        (controls_.count("Tweeters DSP Playback Volume") || controls_.count("Woofer DSP Playback Volume"))) {
        codec_family_ = "ti_tas5825";
    } else if (controls_.count("Woofer Master Playback Volume") || controls_.count("Tweeters Master Playback Volume")) {
        codec_family_ = "sy6045s";
    } else if (controls_.count("Tweeters DSP Playback Volume") || controls_.count("Woofer DSP Playback Volume") ||
               controls_.count("Headphone HPA Volume")) {
        codec_family_ = "ti_tas5825";
    } else if (contains_ci(found_id, "AMLAUGESOUND") || contains_ci(found_id, "AUGESOUND") ||
               contains_ci(found_id, "MESON")) {
        // Station Midi (Amlogic A5 / AMLAUGESOUND): dual Fourier Semi FS2105.
        // Exposes generic PCM Playback Volume / DAC Mute Switch controls instead of
        // the Max TAS5825M/SY6045S control set.
        codec_family_ = "fs2105";
    }
    LOGI("AlsaMixer", "Opened %s (id=%s, %zu controls, codec=%s, cards=%s, hw_revision=%d, i2c tas=%d/%d sy=%d/%d)",
         dev, found_id.empty() ? "?" : found_id.c_str(), controls_.size(),
         codec_family_.c_str(), cards_summary_.c_str(), hw_revision_,
         amps.tas_online, amps.tas_total, amps.sy_bound, amps.sy_total);
    for (const auto& m : control_list_) {
        std::string enum_tail;
        if (!m.enum_names.empty()) {
            enum_tail = " items=[";
            for (size_t i = 0; i < m.enum_names.size() && i < 8; ++i) {
                if (i) enum_tail += ",";
                enum_tail += m.enum_names[i];
            }
            if (m.enum_names.size() > 8) enum_tail += ",...";
            enum_tail += "]";
        }
        LOGI("AlsaMixer", "  ctl numid=%u '%s' type=%d count=%u range=%ld..%ld%s",
             m.numid, m.name.c_str(), m.type, m.count, m.min_val, m.max_val, enum_tail.c_str());
    }
    return true;
}

bool AlsaMixer::is_open() const {
    std::lock_guard<std::mutex> lk(mu_);
    return fd_ >= 0 && hw_card_present_;
}

bool AlsaMixer::hw_card_present() const {
    std::lock_guard<std::mutex> lk(mu_);
    return hw_card_present_;
}

int AlsaMixer::card_index() const {
    std::lock_guard<std::mutex> lk(mu_);
    return card_index_;
}

int AlsaMixer::hw_revision() const {
    std::lock_guard<std::mutex> lk(mu_);
    return hw_revision_;
}

std::string AlsaMixer::card_id() const {
    std::lock_guard<std::mutex> lk(mu_);
    return card_id_;
}

std::string AlsaMixer::cards_summary() const {
    std::lock_guard<std::mutex> lk(mu_);
    return cards_summary_;
}

std::string AlsaMixer::codec_family() const {
    std::lock_guard<std::mutex> lk(mu_);
    return codec_family_;
}

bool AlsaMixer::refresh_controls() {
    controls_.clear();
    control_list_.clear();
    struct snd_ctl_elem_list elist {};
    if (ioctl(fd_, SNDRV_CTL_IOCTL_ELEM_LIST, &elist) < 0) {
        return false;
    }
    if (elist.count == 0) return true;
    std::vector<struct snd_ctl_elem_id> ids(elist.count);
    elist.offset = 0;
    elist.space = elist.count;
    elist.pids = ids.data();
    if (ioctl(fd_, SNDRV_CTL_IOCTL_ELEM_LIST, &elist) < 0) {
        return false;
    }

    for (unsigned int i = 0; i < elist.used; ++i) {
        struct snd_ctl_elem_info info {};
        info.id = ids[i];
        if (ioctl(fd_, SNDRV_CTL_IOCTL_ELEM_INFO, &info) < 0) continue;

        MixerControlMeta meta;
        meta.numid = info.id.numid;
        meta.name = reinterpret_cast<const char*>(info.id.name);
        meta.type = info.type;
        meta.count = info.count;
        if (info.type == SNDRV_CTL_ELEM_TYPE_INTEGER) {
            meta.min_val = info.value.integer.min;
            meta.max_val = info.value.integer.max;
        } else if (info.type == SNDRV_CTL_ELEM_TYPE_BOOLEAN) {
            meta.min_val = 0;
            meta.max_val = 1;
        } else if (info.type == SNDRV_CTL_ELEM_TYPE_ENUMERATED) {
            unsigned int items = info.value.enumerated.items;
            meta.min_val = 0;
            meta.max_val = items > 0 ? static_cast<long>(items - 1) : 0;
            for (unsigned int e = 0; e < items; ++e) {
                info.value.enumerated.item = e;
                if (ioctl(fd_, SNDRV_CTL_IOCTL_ELEM_INFO, &info) == 0) {
                    meta.enum_names.emplace_back(info.value.enumerated.name);
                } else {
                    meta.enum_names.emplace_back("");
                }
            }
        }
        control_list_.push_back(meta);
        controls_[meta.name] = std::move(meta);
    }
    return true;
}

bool AlsaMixer::control_name_contains(const std::string& name, const char* needle) const {
    if (!needle || !*needle) return false;
    std::string low = name;
    std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    std::string n = needle;
    std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return low.find(n) != std::string::npos;
}

std::vector<AlsaMixer::WriteTarget> AlsaMixer::find_controls_ci(const std::string& needle,
                                                                bool playback_volume_only) const {
    std::vector<WriteTarget> out;
    std::string n = needle;
    std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    for (const auto& m : control_list_) {
        std::string low = m.name;
        std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (!n.empty() && low.find(n) == std::string::npos) continue;
        if (playback_volume_only) {
            if (low.find("playback volume") == std::string::npos) continue;
            if (low.find("capture") != std::string::npos) continue;
            if (low.find("headphone") != std::string::npos) continue;
            if (low.find("hdmi") != std::string::npos) continue;
            if (low.find("loopback") != std::string::npos) continue;
        }
        WriteTarget w;
        w.numid = m.numid;
        w.count = m.count;
        w.type = m.type;
        w.min_val = m.min_val;
        w.max_val = m.max_val;
        w.name = m.name;
        out.push_back(std::move(w));
    }
    return out;
}

std::vector<AlsaMixer::WriteTarget> AlsaMixer::find_controls(const char* needle,
                                                             bool playback_volume_only) const {
    return find_controls_ci(needle ? needle : "", playback_volume_only);
}

bool AlsaMixer::set_control_raw(const WriteTarget& ctl, long value, int idx) {
    long lo = std::min(ctl.min_val, ctl.max_val);
    long hi = std::max(ctl.min_val, ctl.max_val);
    if (value < lo) value = lo;
    if (value > hi) value = hi;
    struct snd_ctl_elem_value val {};
    val.id.numid = ctl.numid;
    if (ioctl(fd_, SNDRV_CTL_IOCTL_ELEM_READ, &val) < 0) return false;
    if (idx < 0) {
        for (unsigned int i = 0; i < ctl.count && i < 128; ++i) val.value.integer.value[i] = value;
    } else {
        if (static_cast<unsigned int>(idx) >= ctl.count || idx >= 128) return false;
        val.value.integer.value[idx] = value;
    }
    if (ioctl(fd_, SNDRV_CTL_IOCTL_ELEM_WRITE, &val) < 0) {
        LOGW("AlsaMixer", "Failed to set %s=%ld: %s", ctl.name.c_str(), value, strerror(errno));
        return false;
    }
    return true;
}

std::vector<std::string> AlsaMixer::control_names() const {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<std::string> out;
    out.reserve(control_list_.size());
    for (const auto& m : control_list_) out.push_back(m.name);
    return out;
}

bool AlsaMixer::apply_midi_volume(int percent, bool muted) {
    std::lock_guard<std::mutex> lk(mu_);
    if (fd_ < 0) return false;
    percent = std::clamp(percent, 0, 100);
    const bool want_mute = muted || percent <= 0;

    // FS210x TLV: 0.19 dB per step, 0 dB at max_val. Map 100% -> 0 dB and
    // 1% -> -49.5 dB, so the lower end of the UI range is actually audible.
    const double target_db = want_mute ? -100.0 : -0.5 * static_cast<double>(100 - percent);
    bool wrote_volume = false;
    int first_old = -1, first_new = -1;
    std::string first_name;
    for (const auto& m : control_list_) {
        std::string low = m.name;
        std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (low.find("playback volume") == std::string::npos) continue;
        if (low.find("capture") != std::string::npos || low.find("headphone") != std::string::npos ||
            low.find("hdmi") != std::string::npos || low.find("loopback") != std::string::npos) continue;
        long maxv = std::max(m.min_val, m.max_val);
        long minv = std::min(m.min_val, m.max_val);
        long raw = 0;
        if (!want_mute && maxv > 0) {
            const double steps = (target_db + 0.19 * static_cast<double>(maxv)) / 0.19;
            raw = static_cast<long>(std::llround(steps));
            raw = std::clamp(raw, minv, maxv);
        }
        WriteTarget w;
        w.numid = m.numid; w.count = m.count; w.type = m.type;
        w.min_val = m.min_val; w.max_val = m.max_val; w.name = m.name;
        if (first_old < 0) {
            struct snd_ctl_elem_value v {};
            v.id.numid = m.numid;
            if (ioctl(fd_, SNDRV_CTL_IOCTL_ELEM_READ, &v) == 0 && m.count > 0) first_old = static_cast<int>(v.value.integer.value[0]);
            first_name = m.name;
        }
        if (set_control_raw(w, raw, -1)) {
            if (first_new < 0) first_new = static_cast<int>(raw);
            wrote_volume = true;
        }
    }
    // DAC mute bits: 1 = muted, 0 = unmuted on FS210x.
    for (const auto& m : control_list_) {
        std::string low = m.name;
        std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (low.find("dac mute") == std::string::npos && low.find("dacmute") == std::string::npos) continue;
        if (low.find("hdmi") != std::string::npos || low.find("headphone") != std::string::npos) continue;
        WriteTarget w;
        w.numid = m.numid; w.count = m.count; w.type = m.type;
        w.min_val = m.min_val; w.max_val = m.max_val; w.name = m.name;
        if (set_control_raw(w, want_mute ? 1 : 0, -1)) wrote_volume = true;
    }
    if (wrote_volume && (first_new != first_old)) {
        LOGI("AlsaMixer", "Midi volume %d%% (%s): %s %d -> %d (codec=%s)",
             percent, want_mute ? "muted" : "live", first_name.c_str(), first_old, first_new,
             codec_family_.c_str());
    }
    return wrote_volume;
}

bool AlsaMixer::get_int(const std::string& name, long& out, int idx) {
    std::lock_guard<std::mutex> lk(mu_);
    if (fd_ < 0) return false;
    auto it = controls_.find(name);
    if (it == controls_.end()) return false;
    struct snd_ctl_elem_value val {};
    val.id.numid = it->second.numid;
    if (ioctl(fd_, SNDRV_CTL_IOCTL_ELEM_READ, &val) < 0) return false;
    if (idx < 0 || static_cast<unsigned int>(idx) >= it->second.count || idx >= 128) return false;
    out = val.value.integer.value[idx];
    return true;
}

bool AlsaMixer::set_int(const std::string& name, long value, int idx) {
    std::lock_guard<std::mutex> lk(mu_);
    if (fd_ < 0) return false;
    auto it = controls_.find(name);
    if (it == controls_.end()) return false;
    long lo = std::min(it->second.min_val, it->second.max_val);
    long hi = std::max(it->second.min_val, it->second.max_val);
    if (value < lo) value = lo;
    if (value > hi) value = hi;

    struct snd_ctl_elem_value val {};
    val.id.numid = it->second.numid;
    if (ioctl(fd_, SNDRV_CTL_IOCTL_ELEM_READ, &val) < 0) return false;
    if (idx < 0) {
        for (unsigned int i = 0; i < it->second.count && i < 128; ++i) {
            val.value.integer.value[i] = value;
        }
    } else {
        if (static_cast<unsigned int>(idx) >= it->second.count || idx >= 128) return false;
        val.value.integer.value[idx] = value;
    }
    if (ioctl(fd_, SNDRV_CTL_IOCTL_ELEM_WRITE, &val) < 0) {
        LOGW("AlsaMixer", "Failed to set %s=%ld: %s", name.c_str(), value, strerror(errno));
        return false;
    }
    return true;
}

bool AlsaMixer::get_bool(const std::string& name, bool& out) {
    long v = 0;
    if (!get_int(name, v, 0)) return false;
    out = (v != 0);
    return true;
}

bool AlsaMixer::set_bool(const std::string& name, bool value) {
    return set_int(name, value ? 1 : 0, -1);
}

bool AlsaMixer::get_enum(const std::string& name, std::string& out) {
    std::lock_guard<std::mutex> lk(mu_);
    if (fd_ < 0) return false;
    auto it = controls_.find(name);
    if (it == controls_.end() || it->second.type != SNDRV_CTL_ELEM_TYPE_ENUMERATED) return false;
    struct snd_ctl_elem_value val {};
    val.id.numid = it->second.numid;
    if (ioctl(fd_, SNDRV_CTL_IOCTL_ELEM_READ, &val) < 0) return false;
    unsigned int idx = val.value.enumerated.item[0];
    if (idx < it->second.enum_names.size()) {
        out = it->second.enum_names[idx];
        return true;
    }
    return false;
}

bool AlsaMixer::set_enum_idx(const std::string& name, unsigned int idx) {
    std::lock_guard<std::mutex> lk(mu_);
    if (fd_ < 0) return false;
    auto it = controls_.find(name);
    if (it == controls_.end() || it->second.type != SNDRV_CTL_ELEM_TYPE_ENUMERATED) return false;
    if (idx >= it->second.enum_names.size()) return false;
    struct snd_ctl_elem_value val {};
    val.id.numid = it->second.numid;
    val.value.enumerated.item[0] = idx;
    return ioctl(fd_, SNDRV_CTL_IOCTL_ELEM_WRITE, &val) == 0;
}

bool AlsaMixer::set_enum(const std::string& name, const std::string& choice) {
    std::lock_guard<std::mutex> lk(mu_);
    if (fd_ < 0) return false;
    auto it = controls_.find(name);
    if (it == controls_.end() || it->second.type != SNDRV_CTL_ELEM_TYPE_ENUMERATED) return false;
    for (unsigned int i = 0; i < it->second.enum_names.size(); ++i) {
        if (it->second.enum_names[i] == choice) {
            struct snd_ctl_elem_value val {};
            val.id.numid = it->second.numid;
            val.value.enumerated.item[0] = i;
            return ioctl(fd_, SNDRV_CTL_IOCTL_ELEM_WRITE, &val) == 0;
        }
    }
    return false;
}

bool AlsaMixer::apply_output_route(const std::string& route, bool hp_plugged, bool muted, bool voice_speaker) {
    if (!is_open()) return false;
    const bool hdmi_on = route == "hdmi" || (AudioConfig::hdmi_max && route == "both");
    bool spk_on = true;
    bool hp_on = false;
    if (route == "speakers") {
        spk_on = true;
        hp_on = false;
    } else if (route == "headphones") {
        spk_on = false;
        hp_on = true;
    } else if (route == "both") {
        spk_on = true;
        hp_on = !hdmi_on;
    } else if (hdmi_on) {
        spk_on = voice_speaker;
        hp_on = false;
    } else {
        // "auto": follow physical 3.5mm jack switch
        spk_on = !hp_plugged;
        hp_on = hp_plugged;
    }

    // STBY Switch On = standby/muted, Off = active
    bool ok = true;
    bool cur_b = false;
    if (get_bool("Woofer STBY Switch", cur_b)) ok &= set_bool("Woofer STBY Switch", !spk_on);
    if (get_bool("Tweeters STBY Switch", cur_b)) ok &= set_bool("Tweeters STBY Switch", !spk_on);
    if (get_bool("Woofer Master Playback Switch", cur_b)) ok &= set_bool("Woofer Master Playback Switch", spk_on && !muted);
    if (get_bool("Tweeters Master Playback Switch", cur_b)) ok &= set_bool("Tweeters Master Playback Switch", spk_on && !muted);
    if (get_bool("Headphone Headphone Switch", cur_b)) ok &= set_bool("Headphone Headphone Switch", hp_on && !muted);
    // Early TI PCM1774 boards (rev <= 2) invert mute polarity: 0 = unmuted, 1 = muted.
    bool hpa_mute_cur = false;
    if (get_bool("Headphone HPA Mute Switch", hpa_mute_cur)) {
        ok &= set_bool("Headphone HPA Mute Switch", !(hp_on && !muted));
    }

    // Some vendor builds expose an ALSA HDMI mute switch; others route HDMI
    // strictly through Android AudioPolicy. Never address by numeric index.
    bool hdmi_mute_cur = false;
    if (get_bool("Audio hdmi-out mute", hdmi_mute_cur)) {
        ok &= set_bool("Audio hdmi-out mute", !hdmi_on || muted);
    }
    const char* lb_src = loopback_source_for_revision(route == "hdmi" && !voice_speaker, hw_revision());
    const bool has_lb_control = controls_.count("Loopback tmdin lb source") > 0;
    if (has_lb_control) {
        if (!set_enum("Loopback tmdin lb source", lb_src)) {
            LOGW("AlsaMixer", "Unable to select %s loopback reference", lb_src);
            ok = false;
        }
    } else if (codec_family_ != "fs2105") {
        // Station Max boards expose this selector; absence elsewhere is not a routing failure.
        LOGW("AlsaMixer", "Unable to select %s loopback reference", lb_src);
        ok = false;
    }

    if (codec_family_ == "fs2105") {
        // FS210x DAC mute bits live in DAC Mute Switch (1 = muted). Unmute when speakers
        // are routed and not volume-muted; keep the amp unmuted for future playback otherwise.
        for (const auto& m : control_list_) {
            std::string low = m.name;
            std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            if (low.find("dac mute") == std::string::npos) continue;
            if (low.find("hdmi") != std::string::npos || low.find("headphone") != std::string::npos) continue;
            WriteTarget w;
            w.numid = m.numid; w.count = m.count; w.type = m.type;
            w.min_val = m.min_val; w.max_val = m.max_val; w.name = m.name;
            const bool amp_muted = muted || !spk_on;
            if (set_control_raw(w, amp_muted ? 1 : 0, -1)) ok = true;
        }
    }

    LOGI("AlsaMixer", "Applied route '%s' (hp_plugged=%d, muted=%d -> spk=%d hp=%d hdmi=%d lb=%s ok=%d)",
         route.c_str(), hp_plugged ? 1 : 0, muted ? 1 : 0,
         spk_on ? 1 : 0, hp_on ? 1 : 0, hdmi_on ? 1 : 0, lb_src, ok ? 1 : 0);
    return ok;
}

bool AlsaMixer::apply_stereo_pair_channel(const std::string& channel) {
    bool cur = false;
    const bool has_w1 = get_bool("Woofer Ch1 Playback Switch", cur);
    const bool has_w2 = get_bool("Woofer Ch2 Playback Switch", cur);
    const bool has_t1 = get_bool("Tweeters Ch1 Playback Switch", cur);
    const bool has_t2 = get_bool("Tweeters Ch2 Playback Switch", cur);
    if (!has_w1 && !has_w2 && !has_t1 && !has_t2) return false;

    const bool ch1_on = (channel != "right");
    const bool ch2_on = (channel != "left");
    bool ok = true;
    if (has_w1) ok &= set_bool("Woofer Ch1 Playback Switch", ch1_on);
    if (has_w2) ok &= set_bool("Woofer Ch2 Playback Switch", ch2_on);
    if (has_t1) ok &= set_bool("Tweeters Ch1 Playback Switch", ch1_on);
    if (has_t2) ok &= set_bool("Tweeters Ch2 Playback Switch", ch2_on);
    LOGI("AlsaMixer", "Stereo pair HW channel='%s' (Ch1=%d Ch2=%d ok=%d)",
         channel.c_str(), ch1_on ? 1 : 0, ch2_on ? 1 : 0, ok ? 1 : 0);
    return ok;
}

bool AlsaMixer::reload_amp_defaults() {
    bool a = write_sysfs("/tmp/amp_woofer_default_settings", "1\n");
    bool b = write_sysfs("/tmp/amp_mihi_default_settings", "1\n");
    if (!a) a = write_sysfs("/sys/bus/i2c/drivers/tas5825m/2-004d/default_settings", "1\n");
    if (!b) b = write_sysfs("/sys/bus/i2c/drivers/tas5825m/2-004c/default_settings", "1\n");
    LOGI("AlsaMixer", "Reloaded amplifier factory defaults (%s): woofer=%d tweeters=%d",
         codec_family().c_str(), a ? 1 : 0, b ? 1 : 0);
    return a || b;
}

json::Value AlsaMixer::get_status_json() {
    using json::Value;
    Value obj = Value::make_obj();
    long v = 0;
    bool b = false;
    std::string e;

    obj["cardReady"] = Value::make_bool(is_open());
    obj["hwCardPresent"] = Value::make_bool(hw_card_present());
    obj["cardIndex"] = Value::make_int(card_index());
    obj["cardId"] = Value::make_str(card_id());
    obj["cardsSummary"] = Value::make_str(cards_summary());
    obj["codecFamily"] = Value::make_str(codec_family());
    obj["hwRevision"] = Value::make_int(hw_revision());
    const bool is_midi_status = (codec_family() == "fs2105");
    if (is_midi_status) {
        Value vols = Value::make_arr();
        std::string first_name, second_name;
        long first_val = -1, second_val = -1;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (fd_ >= 0) {
                for (const auto& m : control_list_) {
                    std::string low = m.name;
                    std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) {
                        return static_cast<char>(std::tolower(c));
                    });
                    if (low.find("playback volume") == std::string::npos) continue;
                    if (low.find("capture") != std::string::npos || low.find("headphone") != std::string::npos ||
                        low.find("hdmi") != std::string::npos || low.find("loopback") != std::string::npos) continue;
                    struct snd_ctl_elem_value val {};
                    val.id.numid = m.numid;
                    if (ioctl(fd_, SNDRV_CTL_IOCTL_ELEM_READ, &val) != 0) continue;
                    long v = m.count > 0 ? val.value.integer.value[0] : 0;
                    Value item = Value::make_obj();
                    item["name"] = Value::make_str(m.name);
                    item["value"] = Value::make_int(v);
                    item["min"] = Value::make_int(m.min_val);
                    item["max"] = Value::make_int(m.max_val);
                    vols.push(std::move(item));
                    if (first_name.empty()) { first_name = m.name; first_val = v; }
                    else if (second_name.empty()) { second_name = m.name; second_val = v; }
                }
                for (const auto& m : control_list_) {
                    std::string low = m.name;
                    std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) {
                        return static_cast<char>(std::tolower(c));
                    });
                    if (low.find("dac mute") == std::string::npos) continue;
                    struct snd_ctl_elem_value val {};
                    val.id.numid = m.numid;
                    if (ioctl(fd_, SNDRV_CTL_IOCTL_ELEM_READ, &val) == 0) {
                        obj["dacMuted"] = Value::make_bool(val.value.integer.value[0] != 0);
                    }
                    break;
                }
            }
            obj["controlCount"] = Value::make_int(static_cast<int64_t>(control_list_.size()));
        }
        obj["volumeControls"] = std::move(vols);
        if (first_val >= 0) obj["wooferVolume"] = Value::make_int(first_val);
        if (second_val >= 0) obj["tweetersVolume"] = Value::make_int(second_val);
    }
    const bool is_ti_status = (codec_family() == "ti_tas5825");
    if (is_ti_status) {
        if (get_int("Woofer Digital Playback Volume", v)) obj["wooferVolume"] = Value::make_int(v);
        if (get_int("Tweeters DSP Playback Volume", v)) obj["tweetersVolume"] = Value::make_int(v);
        if (get_int("Headphone HPA Volume", v)) obj["headphoneVolume"] = Value::make_int(v);
    } else {
        if (get_int("Woofer Master Playback Volume", v) || get_int("Woofer DSP Playback Volume", v)) obj["wooferVolume"] = Value::make_int(v);
        if (get_int("Tweeters Master Playback Volume", v) || get_int("Tweeters DSP Playback Volume", v)) obj["tweetersVolume"] = Value::make_int(v);
        if (get_int("Headphone DAC Playback Volume", v) || get_int("Headphone HPA Volume", v)) obj["headphoneVolume"] = Value::make_int(v);
    }
    if (get_bool("Woofer Master Playback Switch", b)) obj["wooferSwitch"] = Value::make_bool(b);
    if (get_bool("Tweeters Master Playback Switch", b)) obj["tweetersSwitch"] = Value::make_bool(b);
    if (get_bool("Woofer STBY Switch", b)) obj["wooferStandby"] = Value::make_bool(b);
    if (get_bool("Tweeters STBY Switch", b)) obj["tweetersStandby"] = Value::make_bool(b);
    if (get_bool("Woofer EQ Switch", b)) obj["wooferEq"] = Value::make_bool(b);
    if (get_bool("Woofer DRC Switch", b)) obj["wooferDrc"] = Value::make_bool(b);
    if (get_bool("Tweeters EQ Switch", b)) obj["tweetersEq"] = Value::make_bool(b);
    if (get_bool("Tweeters DRC Switch", b)) obj["tweetersDrc"] = Value::make_bool(b);
    if (get_bool("Headphone Headphone Switch", b)) obj["headphoneSwitch"] = Value::make_bool(b);
    if (get_bool("Headphones Jack", b)) obj["headphonesJack"] = Value::make_bool(b);
    if (get_int("PDM HCIC shift gain (~ 6dB * value)", v)) obj["pdmGain"] = Value::make_int(v);
    if (get_enum("PDM Filter Mode", e)) obj["pdmFilter"] = Value::make_str(e);
    if (get_enum("Loopback Enable", e)) obj["loopbackEnable"] = Value::make_str(e);
    return obj;
}

} // namespace openstation
