#include "hw/input_monitor.hpp"
#include "platform/device_profile.hpp"
#include "hw/remote_keys.hpp"
#include "utils/logger.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace openstation {

namespace {
#ifndef SW_MUTE_DEVICE
#define SW_MUTE_DEVICE 14
#endif
constexpr int kKeyMute = 248;       // KEY_MICMUTE on gpio_keypad
constexpr int kKeyAction = 582;     // Custom Yandex Action button
constexpr int kRotaryUp = 104;      // KEY_PAGEUP on rotary-volume
constexpr int kRotaryDown = 109;    // KEY_PAGEDOWN on rotary-volume
constexpr int kSwHeadphone = 2;     // SW_HEADPHONE_INSERT
constexpr int kSwMuteDevice = SW_MUTE_DEVICE;

inline bool has_remote_capabilities(int fd) {
    unsigned char bits[KEY_MAX / 8 + 1] = {};
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(bits)), bits) < 0) return false;
    return has_remote_keys([&](int code) {
        return code >= 0 && code <= KEY_MAX && (bits[code / 8] & (1 << (code % 8))) != 0;
    });
}
} // namespace

InputMonitor::~InputMonitor() {
    stop();
}

void InputMonitor::sync_switches(int fd, DevRole role) {
    if (role == DevRole::Keypad) {
        unsigned char key_bits[KEY_MAX / 8 + 1] = {};
        if (ioctl(fd, EVIOCGKEY(sizeof(key_bits)), key_bits) < 0) return;
        const bool latched = (key_bits[kKeyMute / 8] & (1 << (kKeyMute % 8))) != 0;
        mute_latched_.store(latched);
        mute_tracker_.seed_state(latched);
        if (cb_) cb_(latched ? HwEventType::MuteSyncOn : HwEventType::MuteSyncOff);
        LOGI("InputMonitor", "Physical Mute switch: %s", latched ? "latched" : "released");
    } else if (role == DevRole::HeadphoneJack) {
        uint8_t sw_bits[16] = {};
        if (ioctl(fd, EVIOCGSW(sizeof(sw_bits)), sw_bits) < 0) return;
        const bool inserted = (sw_bits[kSwHeadphone / 8] & (1 << (kSwHeadphone % 8))) != 0;
        if (hp_plugged_.exchange(inserted) != inserted && running_.load() && cb_)
            cb_(inserted ? HwEventType::JackPlugged : HwEventType::JackUnplugged);
        LOGI("InputMonitor", "3.5mm jack: %s", inserted ? "plugged" : "unplugged");
    } else if (role == DevRole::MuteSwitch) {
        // Station Midi 'mute' gpio-keys device: hardware mic mute switch (SW_MUTE_DEVICE)
        // and/or KEY_MUTE. Both mean "microphone muted" while asserted.
        uint8_t sw_bits[16] = {};
        unsigned char key_bits[KEY_MAX / 8 + 1] = {};
        bool sw_muted = false;
        bool key_muted = false;
        if (ioctl(fd, EVIOCGSW(sizeof(sw_bits)), sw_bits) >= 0) {
            sw_muted = (sw_bits[kSwMuteDevice / 8] & (1 << (kSwMuteDevice % 8))) != 0;
        }
        if (ioctl(fd, EVIOCGKEY(sizeof(key_bits)), key_bits) >= 0) {
            key_muted = (key_bits[KEY_MUTE / 8] & (1 << (KEY_MUTE % 8))) != 0;
        }
        const bool latched = sw_muted || key_muted;
        mute_latched_.store(latched);
        mute_tracker_.seed_state(latched);
        if (cb_) cb_(latched ? HwEventType::MuteSyncOn : HwEventType::MuteSyncOff);
        LOGI("InputMonitor", "Physical Mute switch (gpio-keys): %s (sw=%d key=%d)",
             latched ? "latched" : "released", sw_muted ? 1 : 0, key_muted ? 1 : 0);
    }
}

void InputMonitor::scan_devices() {
    DIR* dir = opendir("/dev/input");
    if (!dir) {
        LOGE("InputMonitor", "Cannot open /dev/input: %s", strerror(errno));
        return;
    }

    struct dirent* ent;
    while ((ent = readdir(dir)) != nullptr) {
        if (strncmp(ent->d_name, "event", 5) != 0) continue;
        std::string path = std::string("/dev/input/") + ent->d_name;

        bool already_open = false;
        for (const auto& w : fds_) {
            if (w.path == path && w.fd >= 0) {
                already_open = true;
                break;
            }
        }
        if (already_open) continue;

        int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;

        char name[128] = {0};
        if (ioctl(fd, EVIOCGNAME(sizeof(name)), name) < 0) {
            ::close(fd);
            continue;
        }
        std::string sname(name);
        // Never watch our own uinput device (sending KEY_HOMEPAGE would self-trigger HomePress in an infinite loop)
        if (sname.find("OpenStation Virtual Remote") != std::string::npos) {
            ::close(fd);
            continue;
        }
        DevRole role;
        bool match = false;
        if (sname == "mute" || sname.find("mute-switch") != std::string::npos ||
            sname.find("mute-key") != std::string::npos) {
            role = DevRole::MuteSwitch;
            match = true;
            sync_switches(fd, role);
        } else if (sname.find("gpio_keypad") != std::string::npos) {
            role = DevRole::Keypad;
            match = true;
            sync_switches(fd, role);
        } else if (sname.find("rotary-volume") != std::string::npos) {
            // Max's vendor keylayout intentionally leaves codes 104/109
            // unmapped. IO SDK already owns the wheel, including acceleration
            // and feedback. Do not steal it or classify it as a BLE remote.
            if (platform::current_profile().kind == platform::DeviceKind::Max) {
                ::close(fd);
                continue;
            }
            role = DevRole::Rotary;
            match = true;
            // Exclusively grab rotary encoder so Android InputReader does not see phantom PAGE_UP/PAGE_DOWN
            if (ioctl(fd, EVIOCGRAB, 1) < 0) {
                LOGW("InputMonitor", "EVIOCGRAB failed on %s: %s", path.c_str(), strerror(errno));
            }
        } else if (sname.find("Headphones") != std::string::npos) {
            role = DevRole::HeadphoneJack;
            match = true;
            sync_switches(fd, role);
        } else if (sname.find("Remote") != std::string::npos ||
                   sname.find("remote") != std::string::npos ||
                   sname.find("YNDX") != std::string::npos ||
                   is_cec_input(sname) ||
                   sname.find("meson-ir") != std::string::npos ||
                   sname.find("amlogic_ir") != std::string::npos ||
                   sname.find("Bluetooth") != std::string::npos ||
                   sname.find("keypad") != std::string::npos ||
                   has_remote_capabilities(fd)) {
            role = DevRole::RemoteControl;
            match = true;
        }

        if (match) {
            LOGI("InputMonitor", "Watching %s (%s, role=%d)", path.c_str(), sname.c_str(), static_cast<int>(role));
            WatchedFd w;
            w.fd = fd;
            w.role = role;
            w.name = std::move(sname);
            w.path = std::move(path);
            fds_.push_back(std::move(w));
        } else {
            ::close(fd);
        }
    }
    closedir(dir);
}

bool InputMonitor::start(Callback cb) {
    if (running_.load()) stop();
    cb_ = std::move(cb);
    mute_tracker_ = {};
    scan_devices();
    running_.store(true);
    worker_ = std::thread(&InputMonitor::poll_loop, this);
    return true;
}

void InputMonitor::stop() {
    running_.store(false);
    if (worker_.joinable()) {
        worker_.join();
    }
    for (auto& w : fds_) {
        if (w.fd >= 0) {
            if (w.role == DevRole::Rotary) {
                ioctl(w.fd, EVIOCGRAB, 0);
            }
            ::close(w.fd);
        }
    }
    fds_.clear();
}

void InputMonitor::poll_loop() {
    using clock = std::chrono::steady_clock;
    clock::time_point last_home_press_tp{};
    clock::time_point last_power_press_tp{};
    clock::time_point last_vol_step_tp{};
    clock::time_point last_vol_mute_tp{};
    clock::time_point last_rescan_tp = clock::now();

    while (running_.load()) {
        auto now = clock::now();
        if (now - last_rescan_tp >= std::chrono::milliseconds(2500)) {
            scan_devices();
            last_rescan_tp = now;
        }
        std::vector<struct pollfd> pfds;
        pfds.reserve(fds_.size());
        for (const auto& w : fds_) {
            struct pollfd pfd {};
            pfd.fd = w.fd;
            pfd.events = POLLIN;
            pfds.push_back(pfd);
        }
        int ret = pfds.empty() ? (usleep(60000), 0) : poll(pfds.data(), pfds.size(), 60);
        now = clock::now();

        if (ret < 0) {
            if (errno == EINTR) continue;
            usleep(50000);
            continue;
        }
        bool removed_any = false;
        for (size_t i = 0; i < pfds.size(); ++i) {
            short evm = pfds[i].revents;
            if (evm & (POLLERR | POLLHUP | POLLNVAL)) {
                if (fds_[i].role == DevRole::RemoteControl && fds_[i].assistant_press.pressed() && cb_) cb_(HwEventType::RemoteAssistantRelease);
                LOGW("InputMonitor", "Closing dead input fd %s (%s)",
                     fds_[i].path.c_str(), fds_[i].name.c_str());
                ::close(fds_[i].fd);
                fds_[i].fd = -1;
                removed_any = true;
                continue;
            }
            if (!(evm & POLLIN)) continue;
            struct input_event ev {};
            while (true) {
                ssize_t nr = read(fds_[i].fd, &ev, sizeof(ev));
                if (nr == 0) {
                    if (fds_[i].role == DevRole::RemoteControl && fds_[i].assistant_press.pressed() && cb_) cb_(HwEventType::RemoteAssistantRelease);
                    LOGW("InputMonitor", "EOF on input %s", fds_[i].path.c_str());
                    ::close(fds_[i].fd);
                    fds_[i].fd = -1;
                    removed_any = true;
                    break;
                }
                if (nr < 0) {
                    if (errno == EINTR) continue;
                    if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                    if (fds_[i].role == DevRole::RemoteControl && fds_[i].assistant_press.pressed() && cb_) cb_(HwEventType::RemoteAssistantRelease);
                    LOGW("InputMonitor", "Read error on %s: %s", fds_[i].path.c_str(), strerror(errno));
                    ::close(fds_[i].fd);
                    fds_[i].fd = -1;
                    removed_any = true;
                    break;
                }
                if (nr != sizeof(ev)) break;
                auto& w = fds_[i];
                // After evdev overflow the queue contains an incomplete gesture.
                // Ignore it through SYN_REPORT and read the actual switch states.
                if (ev.type == EV_SYN && ev.code == SYN_DROPPED) {
                    w.sync_lost = true;
                    if (w.role == DevRole::RemoteControl && w.assistant_press.pressed() && cb_)
                        cb_(HwEventType::RemoteAssistantRelease);
                    w.assistant_press = {};
                    w.assistant_gesture.reset();
                    w.left_gesture.reset();
                    w.right_gesture.reset();
                    w.back_gesture.reset();
                    w.play_gesture.reset();
                }
                if (w.sync_lost) {
                    if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
                        w.sync_lost = false;
                        sync_switches(w.fd, w.role);
                    }
                    continue;
                }
                // Some boards expose remote Power through gpio_keypad, not the BLE input node.
                if (ev.type == EV_KEY && ev.value == 1 && is_remote_power_key(ev.code) &&
                    (fds_[i].role == DevRole::RemoteControl || fds_[i].role == DevRole::Keypad)) {
                    const auto pressed = clock::now();
                    if (pressed - last_power_press_tp >= std::chrono::milliseconds(350)) {
                        last_power_press_tp = pressed;
                        const bool from_cec = is_cec_input(fds_[i].name);
                        LOGI("InputMonitor", "Remote Power key detected (%d on %s, cec=%d)",
                             ev.code, fds_[i].name.c_str(), from_cec ? 1 : 0);
                        if (cb_) cb_(from_cec ? HwEventType::RemoteCecPower : HwEventType::RemotePower);
                    }
                } else if (fds_[i].role == DevRole::Rotary && ev.type == EV_KEY && ev.value == 1) {
                    if (ev.code == kRotaryUp) {
                        if (cb_) cb_(HwEventType::RotaryUp);
                    } else if (ev.code == kRotaryDown) {
                        if (cb_) cb_(HwEventType::RotaryDown);
                    }
                } else if (fds_[i].role == DevRole::Keypad && ev.type == EV_KEY) {
                    if (ev.code == kKeyMute && (ev.value == 0 || ev.value == 1)) {
                        const auto mres = mute_tracker_.on_switch_event(ev.value, now);
                        if (mres.mute != MuteButtonTracker::Action::None)
                            mute_latched_.store(mres.mute == MuteButtonTracker::Action::MuteOn);
                        if (mres.mute == MuteButtonTracker::Action::MuteOn) {
                            LOGI("InputMonitor", "Hardware Mute switch latched IN (val=1) -> MuteOn");
                            if (cb_) cb_(HwEventType::MuteOn);
                        } else if (mres.mute == MuteButtonTracker::Action::MuteOff) {
                            LOGI("InputMonitor", "Hardware Mute switch popped OUT (val=0) -> MuteOff");
                            if (cb_) cb_(HwEventType::MuteOff);
                        }
                        if (mres.bluetooth_toggle) {
                            LOGI("InputMonitor", "Hardware Mute 5-tap detected -> BluetoothToggle!");
                            if (cb_) cb_(HwEventType::BluetoothToggle);
                        }
                    } else if (ev.code == kKeyAction) {
                        const auto gesture = fds_[i].assistant_press.event(ev.value, clock::now());
                        if (gesture == RemoteAssistantGesture::Short) {
                            LOGI("InputMonitor", "Action button short press");
                            if (cb_) cb_(HwEventType::ActionShort);
                        } else if (gesture == RemoteAssistantGesture::Long) {
                            LOGI("InputMonitor", "Action button long press on release");
                            if (cb_) cb_(HwEventType::ActionLong);
                        }
                    }
                } else if (fds_[i].role == DevRole::MuteSwitch &&
                           ((ev.type == EV_SW && ev.code == kSwMuteDevice) ||
                            (ev.type == EV_KEY && ev.code == KEY_MUTE))) {
                    if (ev.value == 0 || ev.value == 1) {
                        const auto mres = mute_tracker_.on_switch_event(ev.value, now);
                        if (mres.mute != MuteButtonTracker::Action::None) {
                            mute_latched_.store(mres.mute == MuteButtonTracker::Action::MuteOn);
                            if (mres.mute == MuteButtonTracker::Action::MuteOn) {
                                LOGI("InputMonitor", "Hardware Mute switch latched IN (%s %d=1) -> MuteOn",
                                     ev.type == EV_SW ? "SW" : "KEY", ev.code);
                                if (cb_) cb_(HwEventType::MuteOn);
                            } else {
                                LOGI("InputMonitor", "Hardware Mute switch popped OUT (%s %d=0) -> MuteOff",
                                     ev.type == EV_SW ? "SW" : "KEY", ev.code);
                                if (cb_) cb_(HwEventType::MuteOff);
                            }
                        }
                        if (mres.bluetooth_toggle) {
                            LOGI("InputMonitor", "Hardware Mute 5-tap detected -> BluetoothToggle!");
                            if (cb_) cb_(HwEventType::BluetoothToggle);
                        }
                    }
                } else if (fds_[i].role == DevRole::HeadphoneJack && ev.type == EV_SW &&
                           ev.code == kSwHeadphone) {
                    bool plugged = (ev.value != 0);
                    hp_plugged_.store(plugged);
                    LOGI("InputMonitor", "3.5mm jack state -> %s", plugged ? "plugged" : "unplugged");
                    if (cb_) cb_(plugged ? HwEventType::JackPlugged : HwEventType::JackUnplugged);
                } else if (fds_[i].role == DevRole::RemoteControl && ev.type == EV_KEY) {
                    auto ev_now = clock::now();
                    if (is_remote_assistant_key(fds_[i].name, ev.code)) {
                        const bool was_down = fds_[i].assistant_press.pressed();
                        RemoteAssistantGesture rel_gesture = RemoteAssistantGesture::None;
                        if (ev.value == 0 && was_down) {
                            rel_gesture = fds_[i].assistant_press.event(ev.value, ev_now);
                            if (cb_) cb_(HwEventType::RemoteAssistantRelease);
                        }
                        if (remote_assistant_double_.load()) {
                            const auto g = fds_[i].assistant_gesture.event(ev.value, ev_now, true, 800, 340);
                            if (g == RemoteGesture::Short && cb_) cb_(HwEventType::RemoteAssistant);
                            else if (g == RemoteGesture::Double && cb_) cb_(HwEventType::RemoteAssistantDouble);
                            else if (g == RemoteGesture::Long && cb_) cb_(HwEventType::RemoteAssistantLong);
                        } else if (ev.value == 0 && was_down) {
                            if (rel_gesture == RemoteAssistantGesture::Short && cb_) cb_(HwEventType::RemoteAssistant);
                            else if (rel_gesture == RemoteAssistantGesture::Long && cb_) cb_(HwEventType::RemoteAssistantLong);
                        } else {
                            const auto gesture = fds_[i].assistant_press.event(ev.value, ev_now);
                            if (ev.value == 1 && !was_down && cb_) {
                                LOGI("InputMonitor", "Remote assistant key down");
                                cb_(HwEventType::RemoteAssistantDown);
                            }
                            if (gesture == RemoteAssistantGesture::Short && cb_) cb_(HwEventType::RemoteAssistant);
                            if (gesture == RemoteAssistantGesture::Long && cb_) cb_(HwEventType::RemoteAssistantLong);
                        }
                    } else if (ev.code == KEY_LEFT) {
                        if (fds_[i].left_gesture.event(ev.value, ev_now, false, 650) == RemoteGesture::Long && cb_) {
                            cb_(HwEventType::RemoteLeftLong);
                        }
                    } else if (ev.code == KEY_RIGHT) {
                        if (fds_[i].right_gesture.event(ev.value, ev_now, false, 650) == RemoteGesture::Long && cb_) {
                            cb_(HwEventType::RemoteRightLong);
                        }
                    } else if (ev.code == KEY_BACK || ev.code == KEY_ESC) {
                        if (fds_[i].back_gesture.event(ev.value, ev_now, false, 650) == RemoteGesture::Long && cb_) {
                            cb_(HwEventType::RemoteBackLong);
                        }
                    } else if (ev.code == KEY_PLAYPAUSE || ev.code == KEY_PLAYCD) {
                        if (fds_[i].play_gesture.event(ev.value, ev_now, true, 650, 360) == RemoteGesture::Double && cb_) {
                            cb_(HwEventType::RemotePlayDouble);
                        }
                    } else if (!is_cec_input(fds_[i].name) &&
                               (ev.code == KEY_VOLUMEUP || ev.code == KEY_VOLUMEDOWN) &&
                               (ev.value == 1 || ev.value == 2)) {
                        const auto min_gap = (ev.value == 1)
                                                 ? std::chrono::milliseconds(45)
                                                 : std::chrono::milliseconds(105);
                        if (ev_now - last_vol_step_tp >= min_gap) {
                            last_vol_step_tp = ev_now;
                            if (cb_) {
                                cb_(ev.code == KEY_VOLUMEUP ? HwEventType::RemoteVolumeUp
                                                            : HwEventType::RemoteVolumeDown);
                            }
                        }
                    } else if (!is_cec_input(fds_[i].name) && ev.code == KEY_MUTE && ev.value == 1) {
                        if (ev_now - last_vol_mute_tp >= std::chrono::milliseconds(250)) {
                            last_vol_mute_tp = ev_now;
                            LOGI("InputMonitor", "Remote Mute key detected (%d on %s)",
                                 ev.code, fds_[i].name.c_str());
                            if (cb_) cb_(HwEventType::RemoteVolumeMute);
                        }
                    } else if (ev.value == 1 && (ev.code == 172 || ev.code == 102 || ev.code == 174 || ev.code == 171 || ev.code == 377)) {
                        auto hnow = clock::now();
                        if (hnow - last_home_press_tp >= std::chrono::milliseconds(350)) {
                            last_home_press_tp = hnow;
                            LOGI("InputMonitor", "Remote Home/Exit key detected (%d on %s) -> HomePress", ev.code, fds_[i].name.c_str());
                            if (cb_) cb_(HwEventType::HomePress);
                        }
                    }
                }
            }
        }
        if (removed_any) {
            fds_.erase(
                std::remove_if(fds_.begin(), fds_.end(),
                               [](const WatchedFd& w) { return w.fd < 0; }),
                fds_.end());
        }
        auto tick_now = clock::now();
        for (auto& w : fds_) {
            if (w.role == DevRole::Keypad && w.assistant_press.tick(tick_now) == RemoteAssistantGesture::Long) {
                LOGI("InputMonitor", "Action button long press");
                if (cb_) cb_(HwEventType::ActionLong);
            }
            if (w.role == DevRole::RemoteControl && w.fd >= 0) {
                if (remote_assistant_double_.load()) {
                    const auto g = w.assistant_gesture.tick(tick_now, 800, 340);
                    if (g == RemoteGesture::Short && cb_) cb_(HwEventType::RemoteAssistant);
                    else if (g == RemoteGesture::Long && cb_) {
                        LOGI("InputMonitor", "Yandex remote assistant long press");
                        cb_(HwEventType::RemoteAssistantLong);
                    }
                } else {
                    // Pending taps must not fire after switching to PTT and back.
                    w.assistant_gesture.reset();
                    if (w.assistant_press.tick(tick_now) == RemoteAssistantGesture::Long && cb_) {
                        LOGI("InputMonitor", "Yandex remote assistant long press");
                        cb_(HwEventType::RemoteAssistantLong);
                    }
                }
                if (w.left_gesture.tick(tick_now, 650) == RemoteGesture::Long && cb_) cb_(HwEventType::RemoteLeftLong);
                if (w.right_gesture.tick(tick_now, 650) == RemoteGesture::Long && cb_) cb_(HwEventType::RemoteRightLong);
                if (w.back_gesture.tick(tick_now, 650) == RemoteGesture::Long && cb_) cb_(HwEventType::RemoteBackLong);
                w.play_gesture.tick(tick_now, 650, 360);
            }
        }
    }
}

} // namespace openstation
