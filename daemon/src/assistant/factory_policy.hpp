#pragma once

#include "assistant/factory_speech.hpp"

namespace openstation {

enum class LocalTarget { None, Wake, Interrupt, EndReply, EndDialog, Alarm, Volume, Player };

struct LocalContext {
    bool awake, reply, initial, named, ringing, music;
    bool wake_enabled, interrupt_enabled, music_enabled;
};

// A pending reply has priority over the music it ducked. A wake chime alone
// must not steal a transport command addressed to an already playing track.
inline LocalTarget local_target(FactorySpeech::Word word, const LocalContext& c) {
    using T = LocalTarget;
    using W = FactorySpeech;
    const bool stop = word == W::Stop || word == W::Enough;
    const bool volume = word == W::Louder || word == W::Quieter;
    if (word == W::Wake) {
        if (!c.wake_enabled || c.initial) return T::None;
        if (c.reply) return c.interrupt_enabled ? T::Interrupt : T::None;
        return c.awake ? T::None : T::Wake;
    }
    if (c.ringing) return stop && (c.wake_enabled || c.music_enabled) ? T::Alarm : T::None;
    if ((c.reply && !c.initial) || c.named) {
        if (!c.interrupt_enabled) return T::None;
        if (stop) return T::EndReply;
        if (volume) return T::Volume;
    }
    const bool player = c.music && c.music_enabled && c.wake_enabled;
    if (volume && (player || c.awake)) return T::Volume;
    if (stop && c.awake && !player) return c.interrupt_enabled ? T::EndDialog : T::None;
    if (player && (stop || word == W::Pause || word == W::Next || word == W::Previous))
        return T::Player;
    return T::None;
}

} // namespace openstation
