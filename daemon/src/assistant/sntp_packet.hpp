#pragma once

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace openstation {

struct SntpTime {
    int64_t seconds = 0;
    long nanoseconds = 0;
};

inline uint32_t sntp_u32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

constexpr int64_t kSntpNs = 1000000000LL;
constexpr int64_t kSntpMaxRttNs = 150000000;
constexpr int64_t kSntpMinSec = 1735689600LL; // 2025-01-01 UTC
constexpr int64_t kSntpMaxSec = 2524608000LL; // 2050-01-01 UTC

inline bool valid_wall_time(int64_t sec) {
    return sec >= kSntpMinSec && sec < kSntpMaxSec;
}

inline bool allowed_http_bootstrap(bool automatic, int64_t current_sec) {
    return automatic && !valid_wall_time(current_sec);
}

inline int64_t sntp_timestamp_ns(const uint8_t* p) {
    const uint32_t seconds = sntp_u32(p);
    const uint32_t fraction = sntp_u32(p + 4);
    if (!seconds && !fraction) return 0;
    constexpr uint64_t offset = 2208988800ULL;
    const uint64_t ntp = seconds < offset ? uint64_t(seconds) + (1ULL << 32) : seconds;
    return static_cast<int64_t>(ntp - offset) * kSntpNs +
           static_cast<int64_t>((uint64_t(fraction) * kSntpNs) >> 32);
}

inline bool parse_sntp_reply(const uint8_t* reply, size_t size, const uint8_t* request_timestamp,
                             int64_t earliest, int64_t latest, SntpTime& out) {
    if (size < 48 || (reply[0] >> 6) == 3 || (reply[0] & 7) != 4 ||
        reply[1] == 0 || reply[1] > 15 || std::memcmp(reply + 24, request_timestamp, 8) != 0) return false;
    const int64_t ns = sntp_timestamp_ns(reply + 40);
    if (!ns || ns / kSntpNs < earliest || ns / kSntpNs >= latest) return false;
    out = {ns / kSntpNs, static_cast<long>(ns % kSntpNs)};
    return true;
}

struct SntpEstimate {
    int64_t target_ns = 0; // UTC at receipt
    int64_t offset_ns = 0;
    int64_t uncertainty_ns = 0;

    bool needs_step(int64_t delta_ns) const {
        const auto limit = std::max<int64_t>(25000000, uncertainty_ns);
        return delta_ns < -limit || delta_ns > limit;
    }
    bool needs_step() const { return needs_step(offset_ns); }
};

// Suspend or an independent clock adjustment invalidates the sampled offset.
inline bool sntp_stable_interval(int64_t start_ns, int64_t end_ns, int64_t elapsed_ns) {
    if (start_ns < 0 || end_ns < start_ns || elapsed_ns < 0) return false;
    const auto jump = end_ns - start_ns - elapsed_ns;
    return jump >= -5000000 && jump <= 5000000;
}

// An out-of-policy sample can be retried. A clock change or lost
// auto-time permission must instead end the entire series of probes.
enum class SntpStep { Probe, ClockRestored, Synchronized, Stop };

struct SntpWindow {
    bool forced;
    int64_t first_wall_ns;
    int64_t budget_ns;

    SntpStep check(int64_t wall_ns, int64_t elapsed_ns) const {
        if (!forced && valid_wall_time(wall_ns / kSntpNs)) return SntpStep::ClockRestored;
        if (elapsed_ns >= budget_ns || !sntp_stable_interval(first_wall_ns, wall_ns, elapsed_ns))
            return SntpStep::Stop;
        return SntpStep::Probe;
    }
    int poll_ms(int64_t elapsed_ns) const {
        if (elapsed_ns < 0 || elapsed_ns >= budget_ns) return 0;
        return static_cast<int>(std::min(budget_ns - elapsed_ns, kSntpMaxRttNs) / 1000000);
    }
};

inline bool estimate_sntp_reply(const uint8_t* reply, size_t size, const uint8_t* request_timestamp,
                                int64_t sent_ns, int64_t received_ns, int64_t elapsed_ns, SntpEstimate& out) {
    SntpTime tx;
    if (!parse_sntp_reply(reply, size, request_timestamp, kSntpMinSec, kSntpMaxSec, tx) ||
        ((reply[0] >> 3) & 7) < 3 || ((reply[0] >> 3) & 7) > 4 ||
        elapsed_ns <= 0 || elapsed_ns > kSntpMaxRttNs ||
        !sntp_stable_interval(sent_ns, received_ns, elapsed_ns)) return false;

    const int64_t t2 = sntp_timestamp_ns(reply + 32);
    const int64_t t3 = tx.seconds * kSntpNs + tx.nanoseconds;
    if (!valid_wall_time(t2 / kSntpNs) || t3 < t2 || t3 - t2 > elapsed_ns) return false;
    const int64_t reverse_ns = (elapsed_ns - (t3 - t2)) / 2;
    // Root delay (signed 16.16 seconds) and dispersion (unsigned 16.16).
    const int64_t root_delay = static_cast<int32_t>(sntp_u32(reply + 4));
    const int64_t root_error = (std::max<int64_t>(0, root_delay) / 2 + sntp_u32(reply + 8)) * kSntpNs / 65536;
    const int64_t target = t3 + reverse_ns;
    if (root_error + reverse_ns > 100000000 || !valid_wall_time(target / kSntpNs)) return false;
    out = {target, target - received_ns, root_error + reverse_ns};
    return true;
}

// Re-check after consulting the system settings provider. Its latency must not
// become clock error, and an intervening manual change must never be undone.
inline bool sntp_target_at_apply(const SntpEstimate& estimate, int64_t received_ns,
                                 int64_t now_ns, int64_t elapsed_ns, bool automatic, SntpTime& target) {
    if (!automatic || elapsed_ns > kSntpNs || !sntp_stable_interval(received_ns, now_ns, elapsed_ns) ||
        !valid_wall_time(estimate.target_ns / kSntpNs)) return false;
    const int64_t utc_ns = estimate.target_ns + elapsed_ns;
    if (!valid_wall_time(utc_ns / kSntpNs)) return false;
    target = {utc_ns / kSntpNs, static_cast<long>(utc_ns % kSntpNs)};
    return true;
}

// Parses standard HTTP `Date` header (RFC 1123 GMT, e.g. "Fri, 18 Dec 2026 03:00:00 GMT")
// into UTC Unix epoch seconds. Pure civil-date conversion independent of host TZ or timegm().
inline bool parse_http_date_rfc1123(const std::string& hdr, int64_t earliest, int64_t latest, int64_t& out_sec) {
    auto comma = hdr.find(',');
    std::string s = (comma != std::string::npos) ? hdr.substr(comma + 1) : hdr;
    size_t i = 0;
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    s = s.substr(i);

    int day = 0, year = 0, hh = 0, mm = 0, ss = 0;
    char mon_s[8] = {};
    if (std::sscanf(s.c_str(), "%d %3s %d %d:%d:%d", &day, mon_s, &year, &hh, &mm, &ss) != 6) {
        return false;
    }
    if (day < 1 || day > 31 || year < 1970 || year > 2100 ||
        hh < 0 || hh > 23 || mm < 0 || mm > 59 || ss < 0 || ss > 60) {
        return false;
    }
    for (int k = 0; k < 3; ++k) {
        mon_s[k] = static_cast<char>(std::tolower(static_cast<unsigned char>(mon_s[k])));
    }
    static constexpr const char* kMonths[12] = {
        "jan", "feb", "mar", "apr", "may", "jun",
        "jul", "aug", "sep", "oct", "nov", "dec"
    };
    int month = 0;
    for (int m = 0; m < 12; ++m) {
        if (std::strcmp(mon_s, kMonths[m]) == 0) {
            month = m + 1;
            break;
        }
    }
    if (month == 0) return false;

    // Howard Hinnant civil-from-epoch algorithm (days since 1970-01-01).
    int y = year - (month <= 2 ? 1 : 0);
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned m_adj = static_cast<unsigned>(month + (month > 2 ? -3 : 9));
    const unsigned doy = (153u * m_adj + 2u) / 5u + static_cast<unsigned>(day - 1);
    const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    const int64_t days = static_cast<int64_t>(era) * 146097LL + static_cast<int64_t>(doe) - 719468LL;
    const int64_t epoch = days * 86400LL + static_cast<int64_t>(hh) * 3600LL +
                          static_cast<int64_t>(mm) * 60LL + static_cast<int64_t>(ss);
    if (epoch < earliest || epoch >= latest) return false;
    out_sec = epoch;
    return true;
}

} // namespace openstation
