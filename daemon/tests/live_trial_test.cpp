#include "assistant/live_trial.hpp"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>

using openstation::live_v3::Trial;
using openstation::live_v3::ActionBoundary;

static void action_boundaries() {
    Trial turn(1000);
    turn.preroll(24000);
    assert(turn.ready_at(3000));
    turn.claim();
    assert(!turn.has_input()); // receiving an unsolicited tool request is not microphone audio
    assert(!turn.heard_through(1000,nullptr,0));
    for (int i=0;i<100;++i) turn.before_write(3000+i*20);
    assert(turn.has_input());
    // 2 s sent = 1.5 s of saved prefix and only 0.5 s after activation.
    assert(turn.heard_through(1500,nullptr,0));
    assert(!turn.heard_through(1501,nullptr,0));
    ActionBoundary behind;
    behind.seal(turn,1800,false,nullptr,0);
    assert(behind.blocked() && !behind.settled(7000));

    // A real unsent fragment must override a late speech detector.
    std::vector<int16_t> tail(3*320+1,0);
    assert(turn.heard_through(1500,tail.data(),tail.size()));
    tail.back()=261;
    ActionBoundary audible;
    audible.seal(turn,1500,false,tail.data(),tail.size());
    assert(audible.blocked());
    tail.back()=0;
    std::fill_n(tail.data()+320,320,-49);
    assert(!turn.heard_through(1500,tail.data(),tail.size()));
    std::fill_n(tail.data()+320,320,-48);
    assert(turn.heard_through(1500,tail.data(),tail.size()));

    ActionBoundary clean;
    assert(!clean.settled(9999));
    clean.seal(turn,1500,false,tail.data(),tail.size());
    assert(!clean.settled(1849) && clean.settled(1850));
    clean.observe(1500,true); // onset during an assistant filler
    clean.observe(1500,false);
    assert(clean.blocked() && !clean.settled(3000));
    ActionBoundary before_tool;
    before_tool.watch(1200);
    before_tool.observe(1210,false);
    before_tool.seal(turn,1210,false,nullptr,0);
    assert(before_tool.blocked()); // the tail was sent but ASR has not finalized it
    ActionBoundary changed;
    changed.seal(turn,1500,false,nullptr,0);
    changed.observe(1501,false);
    assert(changed.blocked());
}

int main() {
    action_boundaries();
    using openstation::live_v3::quiet_prefix;
    std::vector<int16_t> pcm(75*320,0);
    assert(quiet_prefix(pcm.data(),pcm.size())==40*320);
    pcm[25*320+23]=300;
    assert(quiet_prefix(pcm.data(),pcm.size())==15*320);
    pcm[25*320+23]=0;
    std::fill(pcm.begin()+12*320,pcm.end(),49);
    assert(quiet_prefix(pcm.data(),pcm.size())==2*320);
    pcm.front()=-32768;
    assert(!quiet_prefix(pcm.data(),pcm.size()));
    assert(!quiet_prefix(nullptr,10));
    assert(!quiet_prefix(pcm.data(),0));
    Trial failed(1000);
    assert(!failed.ready_at(5800));
    assert(failed.untouched());

    Trial wake(1000);
    assert(wake.ready_at(2050));
    assert(!wake.ready_at(2050));
    assert(wake.due(2050) && wake.untouched());
    assert(!wake.answer(2050));
    wake.before_write(2050);
    assert(!wake.untouched());
    assert(!wake.due(2069) && wake.due(2070));
    wake.before_write(2180);
    assert(!wake.due(2181) && wake.due(2200));
    const std::string names = "▁а ли са @алиса\nАлис\nЯндекс";
    for (auto s : {"А","Али","Алис","Алиса","Алиса, Алиса.", "Яндекс!", " ... "}) {
        wake.transcript(s, names);
        assert(!wake.question() && !wake.answer(2800));
    }
    assert(!wake.wait_over(5999,1800,false));
    assert(wake.seal_capture(6000,1800,false));
    assert(wake.wait_over(6000,1800,false));
    assert(!wake.wait_over(6000,1800,true));
    assert(wake.wait_over(6480,1800,true));
    assert(!wake.wait_over(6490,5900,false));
    wake.transcript("Алиса, сколько будет 18 плюс 7?",names);
    assert(wake.question() && !wake.wait_over(7760,6100,false));
    wake.delegate(8000);
    assert(wake.awaiting_tool() && !wake.due(8190));
    wake.turn_end(8100);
    assert(!wake.drained(13200,true,false));
    wake.tool_complete(13400);
    assert(!wake.drained(13410,true,false));
    assert(wake.answer(13500));
    wake.turn_end(13600);
    assert(!wake.drained(14400,false,false)); // no audio yet
    assert(wake.answer(14600));
    assert(!wake.drained(15100,true,false));
    assert(!wake.drained(15600,true,true));
    assert(wake.drained(15600,true,false));
    assert(wake.wait_over(76000,75999,true));
    Trial numeric(0);
    numeric.ready_at(20);
    numeric.before_write(21);
    numeric.transcript("Алиса 5",names);
    assert(numeric.question());
    Trial slow(0);
    slow.preroll(24000);
    assert(slow.ready_at(4200));
    for(int t=4200;t<5000;t+=20) slow.before_write(t);
    assert(slow.seal_capture(5000,1800,false));
    assert(!slow.wait_over(5000,1800,false)); // 800 ms of pre-roll sent
    assert(!slow.wait_over(6000,1800,false));
    assert(slow.wait_over(9600,1800,false));
    Trial timeout(0);
    timeout.ready_at(100);
    timeout.before_write(100);
    timeout.transcript("Который час?",names);
    timeout.delegate(2000);
    assert(!timeout.wait_over(19999,1100,false));
    assert(timeout.wait_over(20000,1100,false));
    timeout.tool_complete(12100);
    assert(!timeout.drained(18000,true,false));
    assert(timeout.wait_over(24100,1100,false));
    Trial unsolicited(0);
    unsolicited.delegate(20);
    assert(!unsolicited.untouched() && !unsolicited.replying());
}
