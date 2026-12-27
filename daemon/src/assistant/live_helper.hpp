#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

namespace openstation {

// One verified, unprivileged WebRTC helper per voice turn. No arbitrary
// command, inherited environment, shell or path selected by a caller.
class LiveHelper final {
public:
    enum class Read { Line, Timeout, Closed, Error };

    LiveHelper() = default;
    ~LiveHelper() { close(); }
    LiveHelper(const LiveHelper&) = delete;
    LiveHelper& operator=(const LiveHelper&) = delete;

    static bool available();
    static bool consume_trial();
    static int64_t trial_ticket(bool take);
    static int64_t primary_ticket();
    // Pin the TV selection for one call. A new selection cannot resume
    // an old call, including when both files have the same timestamp.
    static std::function<bool()> watch_primary(int64_t ticket);
    bool start(bool status_only = false);
    bool send(const std::string& json, int timeout_ms = 100);
    Read read(std::string& json, int timeout_ms = 20);
    void close();

private:
    struct State;
    std::shared_ptr<State> snapshot();
    std::mutex lifecycle_;
    std::shared_ptr<State> state_;
};

} // namespace openstation
