#pragma once
#include <charconv>
#include <functional>
#include <string_view>

namespace openstation {
// The output port number is assigned by AudioPolicy, not the ALSA card index.
// Accept exactly the built-in loudspeaker in the available OUTPUT list.
inline int speaker_port(std::string_view dump) {
    constexpr auto marker = "- Available output devices:";
    const auto start=dump.find(marker);
    if (start==dump.npos) return 0;
    dump.remove_prefix(start);
    dump=dump.substr(0,dump.find("- Available input devices:"));
    int id=0;
    while (!dump.empty()) {
        auto end=dump.find('\n');
        auto line=dump.substr(0,end);
        if (auto pos=line.find("- id:"); pos!=line.npos) {
            line.remove_prefix(pos+5);
            while (!line.empty() && line.front()==' ') line.remove_prefix(1);
            id=0;
            auto p=std::from_chars(line.data(),line.data()+line.size(),id);
            if (p.ec!=std::errc{} || id<=0) id=0;
        } else if (line.find("- type:")!=line.npos) {
            const auto type=line.substr(0,line.find_last_not_of(" \r\t")+1);
            constexpr std::string_view speaker="- type: AUDIO_DEVICE_OUT_SPEAKER";
            if (type.size()>=speaker.size() && type.substr(type.size()-speaker.size())==speaker) return id;
            id=0;
        }
        if (end==dump.npos) break;
        dump.remove_prefix(end+1);
    }
    return 0;
}

// Match the lifetime of the hardware stream, not the conversational state.
// Includes the first syllable, the audio tail, cancellation and open errors.
class VoiceSpeakerScope {
    const std::function<void(bool)>& callback_;
    bool active_;
public:
    VoiceSpeakerScope(const std::function<void(bool)>& cb, bool active)
        : callback_(cb), active_(active && bool(cb)) { if (active_) callback_(true); }
    VoiceSpeakerScope(const VoiceSpeakerScope&)=delete;
    VoiceSpeakerScope& operator=(const VoiceSpeakerScope&)=delete;
    ~VoiceSpeakerScope() { if (active_) callback_(false); }
};
} // namespace openstation
