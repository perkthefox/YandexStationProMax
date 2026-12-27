#include "assistant/live_standby.hpp"
#include <cassert>

class Peer {
public:
    explicit Peer(int& n) : n_(n) { ++n_; }
    ~Peer() { --n_; }
private:
    int& n_;
};

int main() {
    int peers=0;
    openstation::live_v3::Standby<Peer> s;
    assert(!s.pending() && !s.wanted(0) && !s.claim(0,11));
    s.prepare(100,10,std::make_unique<Peer>(peers));
    assert(s.pending() && peers==1);
    assert(!s.retire(100,11) && !s.wanted(100));
    assert(!s.claim(101,11));
    auto p=s.claim(100,11);
    assert(p && !s.pending() && !s.claim(100,11));
    assert(!s.retire(0,11) && peers==1); // active turn retains ownership
    p.reset();
    assert(!peers);
    s.prepare(150,10,{});
    assert(!s.wanted(150) && !s.pending()); // no retry loop
    assert(s.wanted(200));
    s.prepare(200,10,std::make_unique<Peer>(peers));
    auto canceled=s.retire(0,11);
    assert(canceled && !s.pending() && !s.claim(200,11));
    canceled.reset();
    s.prepare(300,10,std::make_unique<Peer>(peers));
    s.retire(301,11).reset();
    assert(!peers && s.wanted(301));

    s.prepare(310,500,std::make_unique<Peer>(peers));
    assert(!s.retire(310,18499) && peers==1);
    assert(!s.claim(310,18500)); // terminal timeout, even before the next poll
    s.retire(310,18500).reset();
    assert(!peers && !s.wanted(310));
    s.prepare(320,700,std::make_unique<Peer>(peers));
    assert(!s.claim(320,699)); // defensive against invalid clock snapshots
    s.retire(0,701).reset();
    assert(!peers);
}
