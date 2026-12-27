#include "assistant/factory_policy.hpp"
#include <cassert>

int main() {
    using namespace openstation;
    using W = FactorySpeech;
    using T = LocalTarget;
    // Read-only applies during capture, thinking, and the reply.
    for (bool speaking : {true,false}) {
        for (auto target : {T::Volume,T::Player,T::RoomLight}) {
            assert(during_live(target,W::Louder,true,true,speaking)==T::None);
            assert(during_live(target,W::Next,true,false,speaking)==(speaking?target:T::None));
            assert(during_live(target,W::Next,false,false,speaking)==target);
        }
        for (auto target : {T::Alarm,T::EndReply,T::EndDialog,T::Interrupt})
            assert(during_live(target,W::Stop,true,true,speaking)==target);
        assert(during_live(T::Player,W::Stop,true,true,speaking)==T::EndDialog);
    }
    LocalContext c{false,false,false,false,false,false,true,true,true};
    assert(local_target(W::Wake,c) == T::Wake);
    c.reply=true;
    assert(local_target(W::Wake,c)==T::Wake);
    c.interrupt_enabled=false;
    assert(local_target(W::Wake,c)==T::None);
    c.reply=false;
    c.interrupt_enabled=true;
    for (auto w : {W::Stop,W::Enough,W::Next,W::Previous,W::Pause,W::LightOn,W::LightOff})
        assert(local_target(w,c) == T::None);
    for (auto w : {W::Louder,W::Quieter}) assert(local_target(w,c) == T::Volume);
    for (auto w : {W::LightOn,W::LightOff}) {
        auto q = c;
        q.light_enabled = true;
        assert(local_target(w,q) == T::RoomLight);
        q.music = true;
        assert(local_target(w,q) == T::RoomLight);
        for (auto guard : {&LocalContext::awake, &LocalContext::reply, &LocalContext::initial,
                           &LocalContext::named, &LocalContext::ringing}) {
            q.*guard = true;
            assert(local_target(w,q) == T::None);
            q.*guard = false;
        }
        q.wake_enabled = false;
        assert(local_target(w,q) == T::None);
        assert(local_target(W::Louder,q) == T::None);
    }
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
