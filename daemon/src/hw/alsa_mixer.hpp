#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#include "hw/alsa_mixer_policy.hpp"
#include "utils/json_min.hpp"

namespace openstation {

struct MixerControlMeta {
    unsigned int numid = 0;
    std::string name;
    int type = 0; // SNDRV_CTL_ELEM_TYPE_*
    unsigned int count = 0;
    long min_val = 0;
    long max_val = 0;
    std::vector<std::string> enum_names;
};

class AlsaMixer {
public:
    AlsaMixer() = default;
    ~AlsaMixer();

    /**
     * Opens the ALSA mixer control node. When `card < 0`, scans `/proc/asound/cards`
     * for the primary hardware audio card (skipping virtual `Loopback` cards).
     */
    bool init(int card = -1);
    void close();
    bool is_open() const;
    bool hw_card_present() const;
    int card_index() const;
    int hw_revision() const;
    std::string card_id() const;
    std::string cards_summary() const;
    std::string codec_family() const;

    bool set_int(const std::string& name, long value, int idx = 0);
    bool get_int(const std::string& name, long& out, int idx = 0);
    bool set_bool(const std::string& name, bool value);
    bool get_bool(const std::string& name, bool& out);
    bool set_enum(const std::string& name, const std::string& choice);
    bool set_enum_idx(const std::string& name, unsigned int idx);
    bool get_enum(const std::string& name, std::string& out);

    // High-level Yandex Station Max audio routing & hardware controls
    bool apply_output_route(const std::string& route, bool hp_plugged, bool muted = false, bool voice_speaker = false);
    // Isolates SY6045S stereo output channels on master ("left" | "right" | "stereo").
    // Returns true if the board exposes independent Ch1/Ch2 switches.
    bool apply_stereo_pair_channel(const std::string& channel);
    bool reload_amp_defaults();
    // Generic playback-volume control for boards without the Max TAS5825M/SY6045S
    // control set (Station Midi: dual FS2105 on AMLAUGESOUND). Maps percent onto
    // every Playback Volume control (0..max) using the FS210x 0.19 dB/step TLV and
    // toggles DAC Mute Switch when present. Safe no-op on Max codecs.
    bool apply_midi_volume(int percent, bool muted);
    std::vector<std::string> control_names() const;
    json::Value get_status_json();

private:
    bool refresh_controls();
    bool control_name_contains(const std::string& name, const char* needle) const;
    struct WriteTarget { unsigned int numid = 0; unsigned int count = 0; int type = 0; long min_val = 0; long max_val = 0; std::string name; };
    bool set_control_raw(const WriteTarget& ctl, long value, int idx);
    std::vector<WriteTarget> find_controls(const char* needle, bool playback_volume_only = false) const;
    std::vector<WriteTarget> find_controls_ci(const std::string& needle, bool playback_volume_only = false) const;
    int fd_ = -1;
    int card_index_ = -1;
    int hw_revision_ = 0;
    bool hw_card_present_ = false;
    std::string card_id_;
    std::string cards_summary_;
    std::string codec_family_ = "unknown";
    mutable std::mutex mu_;
    std::unordered_map<std::string, MixerControlMeta> controls_;
    std::vector<MixerControlMeta> control_list_;
};

} // namespace openstation
