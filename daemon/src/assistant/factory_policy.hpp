#pragma once

#include "assistant/factory_speech.hpp"

namespace openstation {

enum class LocalTarget { None, Wake, Interrupt, EndReply, EndDialog, Alarm, Volume, RoomLight, Player };

struct LocalContext {
    bool awake, reply, initial, named, ringing, music;
    bool wake_enabled, interrupt_enabled, music_enabled;
    bool light_enabled = false;
};

// Do not split words from a named Live request into independent,
// state-changing shortcuts. Emergency interruption remains local.
inline LocalTarget during_live(LocalTarget target, FactorySpeech::Word word,
                               bool live, bool read_only, bool playing_reply) {
    if (!live || (!read_only && playing_reply)) return target;
    if (target==LocalTarget::Player && (word==FactorySpeech::Stop || word==FactorySpeech::Enough))
        return LocalTarget::EndDialog;
    if (target==LocalTarget::RoomLight || target==LocalTarget::Player || target==LocalTarget::Volume)
        return LocalTarget::None;
    return target;
}

// A pending reply has priority over the music it ducked. A wake chime alone
// must not steal a transport command addressed to an already playing track.
inline LocalTarget local_target(FactorySpeech::Word word, const LocalContext& c) {
    using T = LocalTarget;
    using W = FactorySpeech;
    const bool stop = word == W::Stop || word == W::Enough;
    const bool volume = word == W::Louder || word == W::Quieter;
    if (word == W::Wake) {
        if (!c.wake_enabled || c.initial) return T::None;
        if (c.reply && !c.interrupt_enabled) return T::None;
        // A DAC tail may outlive the session. There is no live session
        // to interrupt in that case, so dispatch a fresh activation.
        if (c.reply && c.awake) return T::Interrupt;
        return c.awake ? T::None : T::Wake;
    }
    if (c.ringing) return stop && (c.wake_enabled || c.music_enabled) ? T::Alarm : T::None;
    if (word == W::LightOn || word == W::LightOff) {
        // A named or compound request belongs to GPT. Never execute its
        // lighting fragment independently or change a lamp during an alarm.
        return c.wake_enabled && c.light_enabled && !c.awake && !c.reply && !c.named && !c.initial
            ? T::RoomLight : T::None;
    }
    if ((c.reply && !c.initial) || c.named) {
        if (!c.interrupt_enabled) return T::None;
        if (stop) return T::EndReply;
        if (volume) return T::Volume;
    }
    const bool player = c.music && c.music_enabled && c.wake_enabled;
    if (volume && (c.awake || (c.music_enabled && c.wake_enabled))) return T::Volume;
    if (stop && c.awake && !player) return c.interrupt_enabled ? T::EndDialog : T::None;
    if (player && (stop || word == W::Pause || word == W::Next || word == W::Previous))
        return T::Player;
    return T::None;
}

} // namespace openstation
