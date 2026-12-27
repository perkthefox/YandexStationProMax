#include "assistant/realtime_standby.hpp"

#include <cassert>
#include <cstdio>

using namespace openstation::realtime_standby;

int main() {
    constexpr int64_t now = 9400, wall = 1800000000;
    Health h;
    h.ready_ms = h.confirmed_ms = now;
    assert(!h.expired(now,wall));
    assert(!h.expired(now+max_age_ms-1,wall));
    assert(h.expired(now-1,wall));
    assert(h.expired(now+max_age_ms,wall));
    h.expires_at = wall+121;
    assert(!h.expired(now,wall));
    assert(h.expired(now+1000,wall+1));
    assert(h.expired(now+1000,wall+200));
    assert(h.alive(now) && !h.ping_due(now+19999));
    assert(!h.pong("unsolicited",now));
    const auto ping = h.ping(now+20000);
    assert(!h.ping_due(now+22000));
    assert(!h.pong("stale",now+20900));
    assert(h.alive(now+29999) && !h.alive(now+30000));
    assert(!h.pong(ping,now+30000));
    assert(h.pong(ping,now+20500));
    assert(!h.pong(ping,now+20501));
    assert(!h.ping_due(now+40499));
    assert(h.ping_due(now+40500));
    auto next = h.ping(now+40500);
    assert(!h.pong(ping,now+40505));
    assert(h.pong(next,now+41000));
    assert(!h.alive(now+71000)); // worker stalled even without a pending ping

    Backoff b;
    assert(b.allowed(now));
    auto t = now;
    for (auto minutes : {2,5,15,30,60,60}) {
        b.failed(t);
        t += minutes*60000LL;
        assert(!b.allowed(t-1) && b.allowed(t));
    }
    b = {};
    b.failed(now,true);
    assert(!b.allowed(now+899999) && b.allowed(now+900000));
    b.failed(now+900000,true);
    assert(b.retry_ms==now+2700000);

    assert(retry_close(0,""));
    assert(retry_close(1000,"idle timeout"));
    assert(retry_close(1006,""));
    assert(!retry_close(1008,""));
    assert(!retry_close(4029,""));
    assert(!retry_close(1000,"Rate Limit"));
    assert(!retry_close(1011,"quota exceeded"));
    assert(!retry_close(1001,"Authorization failed"));
    std::puts("realtime_standby_test OK");
}
