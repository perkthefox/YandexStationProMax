#include "assistant/factory_policy.hpp"
#include <cassert>

int main() {
    using namespace openstation;
    using W = FactorySpeech;
    using T = LocalTarget;
    LocalContext c{false,false,false,false,false,false,true,true,true};
    assert(local_target(W::Wake,c) == T::Wake);
    for (auto w : {W::Stop,W::Enough,W::Louder,W::Quieter,W::Next,W::Previous,W::Pause})
        assert(local_target(w,c) == T::None);
    c.music = true;
    for (auto w : {W::Stop,W::Enough,W::Next,W::Previous,W::Pause})
        assert(local_target(w,c) == T::Player);
    for (auto w : {W::Louder,W::Quieter}) assert(local_target(w,c) == T::Volume);
    c.awake = c.reply = true;
    assert(local_target(W::Wake,c) == T::Interrupt);
    for (auto w : {W::Stop,W::Enough}) assert(local_target(w,c) == T::EndReply);
    for (auto w : {W::Louder,W::Quieter}) assert(local_target(w,c) == T::Volume);
    c.interrupt_enabled = false;
    assert(local_target(W::Stop,c) == T::None);
    assert(local_target(W::Wake,c) == T::None);
    c.interrupt_enabled = true;
    c.initial = true;
    assert(local_target(W::Stop,c) == T::Player);
    c.initial = c.reply = false;
    c.named = true;
    assert(local_target(W::Enough,c) == T::EndReply);
    c.ringing = true;
    assert(local_target(W::Enough,c) == T::Alarm);
    assert(local_target(W::Next,c) == T::None);
    c.awake = c.ringing = c.named = false;
    c.music_enabled = false;
    assert(local_target(W::Stop,c) == T::None);
    assert(local_target(W::Louder,c) == T::None);
    c.wake_enabled = false;
    assert(local_target(W::Wake,c) == T::None);
}
