#include "assistant/sntp_packet.hpp"
#include <cassert>

static void put32(uint8_t* p, uint32_t n) {
    p[0] = n >> 24; p[1] = n >> 16; p[2] = n >> 8; p[3] = n;
}

static void put_stamp(uint8_t* p, int64_t ns) {
    put32(p, static_cast<uint32_t>(ns / openstation::kSntpNs + 2208988800ULL));
    put32(p + 4, static_cast<uint32_t>((uint64_t(ns % openstation::kSntpNs) << 32)
                                       / openstation::kSntpNs));
}

static void test_probe_window() {
    using namespace openstation;
    constexpr int64_t ms = 1000000;
    constexpr int64_t utc = 1767225600LL * kSntpNs;
    const SntpWindow boot{false, 0, 1800 * ms};
    const SntpWindow automatic{true, utc, 1800 * ms};
    // System time restored during an Android settings lookup or DNS request.
    assert(boot.check(utc + 41 * ms, 41 * ms) == SntpStep::ClockRestored);
    assert(boot.check(utc + 1900 * ms, 1900 * ms) == SntpStep::ClockRestored);
    assert(boot.check(30 * ms, 30 * ms) == SntpStep::Probe);
    assert(automatic.check(utc + 30 * ms, 30 * ms) == SntpStep::Probe);
    assert(automatic.check(utc + 130 * ms, 30 * ms) == SntpStep::Stop);
    // Even if later samples run at the right rate the original window is stale.
    assert(automatic.check(utc + 500 * ms, 400 * ms) == SntpStep::Stop);
    assert(automatic.check(utc + 1800 * ms, 1800 * ms) == SntpStep::Stop);
    assert(automatic.poll_ms(1) == 150);
    assert(automatic.poll_ms(1720 * ms) == 80);
    assert(automatic.poll_ms(1800 * ms) == 0);
    assert(automatic.poll_ms(-1) == 0);
    const SntpEstimate estimate{utc + 27 * ms, 27 * ms, 10 * ms};
    assert(estimate.needs_step());
    assert(!estimate.needs_step(23 * ms));
    assert(!estimate.needs_step(25 * ms));
    assert(estimate.needs_step(-26 * ms));
}

static void test_sntp_precision() {
    using namespace openstation;
    constexpr int64_t ms = 1000000;
    constexpr int64_t epoch = 1767225600LL * kSntpNs;
    // Outbound and inbound 20 ms, 8 ms server processing. Cross a seconds boundary.
    const int64_t utc_start = epoch + 970 * ms;
    uint8_t stamp[8], reply[48]{};
    auto estimate = [&](int64_t skew, int64_t rtt = 48 * ms, int64_t jump = 0) {
        const int64_t sent = utc_start + skew;
        put_stamp(stamp, sent);
        std::memcpy(reply + 24, stamp, sizeof(stamp));
        SntpEstimate result{};
        estimate_sntp_reply(reply, sizeof(reply), stamp, sent, sent + rtt + jump, rtt, result);
        return result;
    };
    reply[0] = 0x24; reply[1] = 2;
    put_stamp(reply + 32, utc_start + 20 * ms);
    put_stamp(reply + 40, utc_start + 28 * ms);
    const auto fast = estimate(540 * ms);
    assert(fast.offset_ns >= -540 * ms - 1 && fast.offset_ns <= -540 * ms + 1);
    assert(fast.uncertainty_ns >= 20 * ms - 1 && fast.uncertainty_ns <= 20 * ms + 1);
    assert(fast.needs_step());
    assert(estimate(-518 * ms).offset_ns >= 518 * ms - 1 && estimate(-518 * ms).needs_step());
    assert(!estimate(14 * ms).needs_step() && estimate(14 * ms).target_ns);
    assert(estimate(-utc_start).needs_step()); // Bootstrap an invalid 1970 clock.
    assert(!estimate(15 * ms, 100 * ms).needs_step()); // 46 ms path uncertainty.
    assert(!estimate(540 * ms, 151 * ms).target_ns);
    assert(!estimate(540 * ms, 0).target_ns);
    assert(!estimate(540 * ms, 2 * ms).target_ns); // Processing longer than RTT.
    assert(!estimate(540 * ms, 48 * ms, -20 * ms).target_ns);
    assert(!estimate(540 * ms, 48 * ms, 8 * ms).target_ns);
    put32(reply + 8, 65536); // 1 s source dispersion.
    assert(!estimate(540 * ms).target_ns);
    put32(reply + 8, 0); put32(reply + 4, 65536);
    assert(!estimate(540 * ms).target_ns);
    put32(reply + 4, 0); reply[0] = 0x14;
    assert(!estimate(540 * ms).target_ns);
    reply[0] = 0x1c;
    assert(estimate(540 * ms).needs_step()); // Version 3.
    reply[1] = 0;
    assert(!estimate(540 * ms).target_ns);
    reply[1] = 2;
    std::memset(reply + 32, 0, 8);
    assert(!estimate(540 * ms).target_ns); // Missing T2.
    put_stamp(reply + 32, utc_start + 29 * ms);
    assert(!estimate(540 * ms).target_ns); // T2 > T3.
    // NTP seconds wrap during server processing.
    const int64_t wrap = 2085978496LL * kSntpNs;
    put_stamp(reply + 32, wrap - 4 * ms);
    put_stamp(reply + 40, wrap + 4 * ms);
    const auto rolled = estimate(wrap - 24 * ms - utc_start);
    assert(rolled.target_ns >= wrap + 24 * ms - 1 && rolled.target_ns <= wrap + 24 * ms + 1);

    SntpTime target{};
    const auto received = utc_start + 588 * ms;
    auto apply = [&](bool automatic, int64_t age, int64_t jump = 0) {
        return sntp_target_at_apply(fast, received, received + age + jump, age, automatic, target);
    };
    assert(!apply(false, 40 * ms)); // A manual setting during the probe wins.
    assert(!apply(true, 40 * ms, 100 * ms));
    assert(!apply(true, 40 * ms, -160 * ms));
    assert(!apply(true, 1100 * ms));
    assert(!apply(true, -1));
    assert(apply(true, 85 * ms));
    assert(target.seconds == epoch / kSntpNs + 1);
    assert(target.nanoseconds >= 103 * ms - 1 && target.nanoseconds <= 103 * ms + 1);
    assert(!allowed_http_bootstrap(false, 0));
    assert(!allowed_http_bootstrap(true, epoch / kSntpNs));
    assert(allowed_http_bootstrap(true, 0));
}

int main() {
    test_probe_window();
    test_sntp_precision();
    const uint8_t request_stamp[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    uint8_t reply[48]{};
    reply[0] = 0x24;
    reply[1] = 2;
    std::memcpy(reply + 24, request_stamp, 8);
    openstation::SntpTime t;
    constexpr int64_t earliest = 1735689600LL;
    constexpr int64_t latest = 2524608000LL;
    put32(reply + 40, static_cast<uint32_t>(1767225600ULL + 2208988800ULL));
    put32(reply + 44, 0x80000000U);
    assert(openstation::parse_sntp_reply(reply, sizeof(reply), request_stamp, earliest, latest, t));
    assert(t.seconds == 1767225600 && t.nanoseconds == 500000000);
    put32(reply + 40, static_cast<uint32_t>(2208988800ULL + 2208988800ULL)); // 2040, after NTP rollover
    assert(openstation::parse_sntp_reply(reply, sizeof(reply), request_stamp, earliest, latest, t));
    assert(t.seconds == 2208988800LL);
    reply[0] = 0xe4;
    assert(!openstation::parse_sntp_reply(reply, sizeof(reply), request_stamp, earliest, latest, t));
    reply[0] = 0x24; reply[1] = 0;
    assert(!openstation::parse_sntp_reply(reply, sizeof(reply), request_stamp, earliest, latest, t));
    reply[1] = 2; reply[24] ^= 1;
    assert(!openstation::parse_sntp_reply(reply, sizeof(reply), request_stamp, earliest, latest, t));
    assert(!openstation::parse_sntp_reply(reply, 47, request_stamp, earliest, latest, t));

    int64_t hsec = 0;
    assert(openstation::parse_http_date_rfc1123("Fri, 18 Dec 2026 03:00:00 GMT", earliest, latest, hsec));
    assert(hsec == 1797562800LL);
    assert(openstation::parse_http_date_rfc1123("18 Dec 2026 03:00:00 GMT", earliest, latest, hsec));
    assert(!openstation::parse_http_date_rfc1123("invalid date", earliest, latest, hsec));
}
