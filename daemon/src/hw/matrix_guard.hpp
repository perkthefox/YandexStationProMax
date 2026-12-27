#pragma once

#include "hw/matrix_tick.hpp"
#include "hw/native_clock_handoff.hpp"
#include "hw/alarm_output.hpp"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>
#ifdef __ANDROID__
#include <pthread.h>
#include <sys/resource.h>
#endif

namespace openstation {
// The regular renderer can block on SPI or rendering effects. Check the
// shared clock pixels independently, only while a local scene owns the panel.
// No polling when factory time is displayed. The regular writer remains
// responsible for frame updates, the ring and driver error recovery.
class MatrixGuard {
    using Frame = NativeClockHandoff::Frame;
    using Clock = std::chrono::steady_clock;
    static int64_t now_us() {
        return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
    }
    std::mutex mu_;
    std::condition_variable cv_;
    std::thread thread_;
    Frame target_{};
    uint8_t* panel_ = nullptr;
    MatrixTick tick_;
    bool quit_ = false;
    uint64_t update_ = 0;
    std::atomic<uint64_t> checks_{0}, repairs_{0};
    const AlarmOutput& alarm_;

    // Must run under mu_. The shared mapping is also updated by the driver.
    bool check(int64_t now, bool learn = true) {
        if (!panel_ || alarm_.android_active()) return false;
        ++checks_;
        Frame snapshot;
        std::memcpy(snapshot.data(),panel_,snapshot.size());
        if (snapshot == target_ || !is_clock(snapshot.data())) return false;
        // The native renderer is outside our mutex. Recheck the snapshot
        // before restoring so a subsequent notification is not overwritten.
        if (std::memcmp(panel_,snapshot.data(),snapshot.size()) != 0 || alarm_.android_active()) return false;
        std::memcpy(panel_,target_.data(),target_.size());
        // The previous scene is often a clock, but that tells us nothing
        // about when the factory renderer will submit its next frame.
        if (learn) tick_.observed(now);
        ++repairs_;
        return true;
    }

    void monitor() {
#ifdef __ANDROID__
        pthread_setname_np(pthread_self(),"MatrixGuard");
        // On this Linux driver a normal-priority check occasionally waits
        // ~19 ms behind rendering. Boost only this short-lived work, below
        // the audio capture thread. Keep normal scheduling if unavailable.
        (void)setpriority(PRIO_PROCESS, 0, -8);
#endif
        std::unique_lock<std::mutex> lk(mu_);
        while (!quit_) {
            if (!panel_) {
                cv_.wait(lk,[this]{ return quit_ || panel_; });
                continue;
            }
            const auto serial = update_;
            const auto now = now_us();
            const auto next = tick_.next(now,now + 1000000);
            if (!cv_.wait_for(lk,std::chrono::microseconds(next-now),
                              [&]{return quit_ || update_!=serial;}))
                check(now_us());
        }
    }

public:
    explicit MatrixGuard(const AlarmOutput& alarm) : alarm_(alarm) {}
    ~MatrixGuard() { stop(); }
    MatrixGuard(const MatrixGuard&) = delete;
    MatrixGuard& operator=(const MatrixGuard&) = delete;
    uint64_t checks() const { return checks_.load(); }
    uint64_t repairs() const { return repairs_.load(); }

    // The 25x16 factory clock consists of four 5x9 digit cells. The colon
    // can blink off independently. Never infer a clock from two dots alone.
    static bool is_clock(const uint8_t* data) {
        int count = 0;
        unsigned rows[4]{};
        for (size_t i=0;i<Frame{}.size();i+=3) {
            const uint8_t level = data[i];
            const int x = (i / 3) % 25, y = i / 75;
            if (x == 12 && (y == 5 || y == 9)) {
                if (level != data[i+1] || level != data[i+2]) return false;
                count += level != 0;
                continue;
            }
            if (level != data[i+1] || level != data[i+2] || (level && level != 255)) return false;
            if (!level) continue;
            if (y < 3 || y >= 12 || x == 5 || x == 19 || (x >= 11 && x <= 13)) return false;
            rows[x < 5 ? 0 : x < 11 ? 1 : x < 19 ? 2 : 3] |= 1u << (y-3);
            ++count;
        }
        if (!count) return true; // clock disabled by the factory service
        if (count < 40 || count > 150) return false;
        for (auto mask : rows) if ((mask & 0xFEu) != 0xFEu) return false;
        return true;
    }

    // Called just before normal output, including when a flat spectrum is
    // cached. Serialize local pixel copies with the monitor, not with SPI.
    bool publish(void* mapping, const std::vector<uint8_t>& desired) {
        std::lock_guard<std::mutex> lock(mu_);
        if (!mapping || desired.size()!=target_.size()) return false;
        if (!thread_.joinable()) {
            quit_ = false;
            try { thread_ = std::thread(&MatrixGuard::monitor,this); }
            catch (const std::system_error&) { return false; }
        }
        const bool start = !panel_;
        panel_ = static_cast<uint8_t*>(mapping);
        const auto now=now_us();
        if (start) tick_.start(now);
        // The old displayed frame belongs to us until the regular writer
        // submits the new one. A black-to-colour transition isn't a clock tick.
        const bool old_local = !start && !std::memcmp(panel_,target_.data(),target_.size());
        if (old_local && is_clock(target_.data()) &&
            std::memcmp(desired.data(),target_.data(),target_.size()) != 0 && !alarm_.android_active() &&
            !std::memcmp(panel_,target_.data(),target_.size()))
            std::memcpy(panel_,desired.data(),desired.size());
        std::memcpy(target_.data(),desired.data(),desired.size());
        const bool restored = !old_local && check(now, !start);
        if (start || restored) {
            ++update_;
            cv_.notify_one();
        }
        return true;
    }

    // Always detach before munmap, including on device recovery.
    void pause() {
        std::lock_guard<std::mutex> lock(mu_);
        if (!panel_) return;
        panel_ = nullptr;
        tick_.reset();
        ++update_;
        cv_.notify_one();
    }
    void stop() {
        {
            std::lock_guard<std::mutex> lock(mu_);
            panel_ = nullptr;
            tick_.reset();
            quit_ = true;
            cv_.notify_one();
        }
        if (thread_.joinable()) thread_.join();
    }
};

// IO SDK draws both the Max wheel arc and the front digits. A native turn
// borrows both displays, even while a spectrum would normally be updating.
// The caller serializes begin() against regular writes to the two devices.
class NativeDisplayHandoff {
public:
    using Time = std::chrono::steady_clock::time_point;
    static constexpr auto duration = std::chrono::milliseconds(2200);

    void begin(Time now, MatrixGuard& guard) {
        guard.pause(); // also detach the independent mapped-clock repair loop
        until_ = now + duration;
        restore_ = true;
    }
    bool volume_active(Time now) const { return now < until_; }
    bool active(Time now) const { return alarm_ || volume_active(now); }
    bool update_alarm(bool active, MatrixGuard& guard) {
        if (alarm_ == active) return false;
        alarm_ = active;
        if (active) {
            guard.pause();
            restore_ = true;
        }
        return true;
    }
    Time deadline() const { return until_; }
    // A real local OSD (remote, voice, panel) can take over immediately.
    void cancel() { until_ = {}; }
    bool take_restore(Time now) {
        if (active(now) || !restore_) return false;
        restore_ = false;
        return true;
    }

private:
    Time until_{};
    bool restore_ = false, alarm_ = false;
};
} // namespace openstation
