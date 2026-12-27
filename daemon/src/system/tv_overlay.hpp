#pragma once
#include "system/tv_home.hpp"
#include "system/reply_caption.hpp"
#include "utils/logger.hpp"
#include <arpa/inet.h>
#include <chrono>
#include <cstdio>
#include <poll.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

namespace openstation {
// Android OSD runs in a separate process. Keep the original media/duck
// service alive; change just the right to draw application overlays.
class TvOverlay {
    static constexpr int port = 8096;
    static constexpr char legacy[] = "com.openstation.launcher";
    static constexpr char package[] = "com.perkthefox.station.overlay";
    static constexpr char service[] = "com.perkthefox.station.overlay/.StationOverlayService";
    static constexpr char previous[] = "/data/local/openstation/.restore_classic_overlay";
    std::atomic<bool> ready_{false}, stop_{false};
    std::thread worker_;
    mutable std::mutex paint_mu_;
    std::atomic<bool> visible_{false};
    using Surface=ReplyCaption::Surface;
    ReplyCaption subtitles_;
    std::atomic<Surface> surface_{Surface::None};
    std::atomic<int64_t> inspect_until_{0}, observed_ms_{0};
    static int64_t uptime_ms() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    // Work off the audio, event and HTTP threads. An unknown app or a private
    // sheet cannot opt in simply by returning arbitrary accessibility text.
    static Surface caption_surface() {
        const auto token=get_tv_foreground_summary();
        const bool home=token==tv_home::modern;
        if (!home && token!="com.perkthefox.station.home/com.openstation.launcher.StationLibraryActivity")
            return Surface::None;
        const auto r=run_argv_with_timeout({"/system/bin/dumpsys","activity",token,"--station-home-json"},1,65536);
        constexpr std::string_view mark="STATION_HOME_JSON:";
        auto p=r.output.find(mark);
        if (p==std::string::npos || r.exit_code || r.timed_out) return Surface::None;
        p+=mark.size();
        json::Value state;
        if (r.output.find(mark,p)!=std::string::npos ||
            !json::Parser::parse(r.output.substr(p,r.output.find('\n',p)-p),state) ||
            !state.get("private") || !state.get("private")->is_bool() || state.get("private")->as_bool() ||
            !state.get("screen")) return Surface::None;
        return home && state.get("screen")->as_str()=="home" ? Surface::Home : Surface::Compact;
    }

    static bool ping() {
        int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (fd < 0) return false;
        sockaddr_in peer{};
        peer.sin_family = AF_INET;
        peer.sin_port = htons(port);
        peer.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        constexpr char request[] = R"({"cmd":"ping"})";
        char reply[64]{};
        pollfd p{fd, POLLIN, 0};
        const bool ok = connect(fd, reinterpret_cast<sockaddr*>(&peer), sizeof(peer)) == 0 &&
            send(fd,request,sizeof(request)-1,0) == sizeof(request)-1 && poll(&p,1,180)>0 &&
            recv(fd,reply,sizeof(reply)-1,0)>0 && std::string(reply) == R"({"ok":true,"overlay":1})";
        close(fd);
        return ok;
    }

    static bool has_mode(const char* pkg, const char* mode) {
        auto check = run_argv_with_timeout({"/system/bin/appops","get",pkg,"SYSTEM_ALERT_WINDOW"},3,512);
        return !check.timed_out && check.exit_code == 0 &&
            check.output.find(std::string("SYSTEM_ALERT_WINDOW: ") + mode) != std::string::npos;
    }
    static bool classic_mode(const char* mode) {
        auto r = run_argv_with_timeout({"/system/bin/appops","set",legacy,"SYSTEM_ALERT_WINDOW",mode},3,512);
        return r.exit_code == 0 && !r.timed_out && has_mode(legacy,mode);
    }
    void fallback() {
        if (ready_.exchange(false)) {
            send_udp_json(port,R"({"cmd":"clear"})");
            LOGI("TvOverlay","Restoring classic display");
        }
        // Never grant a permission the user did not have before switching.
        if (file_exists_plain(previous) && classic_mode("allow")) std::remove(previous);
    }
    void run() {
        using namespace std::chrono_literals;
        bool initial = true;
        unsigned countdown = 0;
        bool last_new = false;
        while (!stop_ && !g_stop) {
            const bool modern = tv_home::is_new();
            if (initial || last_new != modern || countdown == 0) {
                last_new = modern;
                countdown = 20;
                if (!modern) {
                    const bool running = ready_ || file_exists_plain(previous);
                    fallback();
                    if (running) run_argv_with_timeout({"/system/bin/am","stopservice","-n",service},4,512);
                } else {
                    bool ok = ping();
                    if (!ok) {
                        // Opt-in via normal Android permission on the installed APK.
                        // A missing installation must not affect audio or the launcher.
                        if (has_mode(package,"allow")) {
                            run_argv_with_timeout({"/system/bin/am","start-foreground-service","-n",service},5,512);
                            for (int i=0; i<10 && !g_stop && !stop_; ++i) {
                                if ((ok = ping())) break;
                                std::this_thread::sleep_for(120ms);
                            }
                        }
                    }
                    if (ok && !ready_ && tv_home::is_new() && has_mode(package,"allow")) {
                        bool exclusive = has_mode(legacy,"ignore");
                        if (!exclusive && has_mode(legacy,"allow") &&
                            write_text_file_atomic(previous,"allow\n")) exclusive = classic_mode("ignore");
                        if (exclusive) {
                            ready_.store(true);
                            LOGI("TvOverlay","Station display ready");
                        }
                    }
                    if (!ok) {
                        // Do not re-enable the old floating windows when HDMI is off.
                        // appops calls can block. Never hold the sender lock during them.
                        if (visible_) fallback();
                        else ready_.store(false);
                        countdown = 100;
                    }
                }
                initial = false;
            }
            const auto time=uptime_ms();
            if (modern && ready_ && visible_ && inspect_until_>time && time-observed_ms_.load()>=600) {
                const auto surface=caption_surface();
                if (visible_ && inspect_until_>uptime_ms()) {
                    surface_.store(surface);
                    observed_ms_.store(time);
                }
            }
            std::this_thread::sleep_for(100ms);
            if (countdown) --countdown;
        }
    }
public:
    void start() { worker_ = std::thread([this] { run(); }); }
    ~TvOverlay() {
        stop_ = true;
        if (worker_.joinable()) worker_.join();
    }
    bool ready() const { return ready_.load(); }
    void set_visible(bool active) {
        std::lock_guard<std::mutex> lk(paint_mu_);
        if (!active && visible_) send_udp_json(port,R"({"cmd":"clear"})");
        visible_ = active;
        if (!active) {
            subtitles_.clear();
            surface_.store(Surface::None);
            inspect_until_.store(0);
        }
    }
    void weather(int temp,std::string_view code) {
        if (visible_ && ready_) subtitles_.weather(temp,code);
    }
    void observe_reply(const json::Value& evt) {
        if (visible_ && ready_) subtitles_.observe(evt,uptime_ms());
    }
    void voice(json::Value& event, bool active, bool video_or_card) {
        if (!visible_ || !ready_) return;
        const int64_t now=uptime_ms();
        const bool allowed=active && !video_or_card;
        inspect_until_.store(allowed ? now+750 : 0);
        auto surface=allowed && now-observed_ms_.load()<=1500 ? surface_.load() : Surface::None;
        if (!allowed) {
            observed_ms_.store(0);
            surface_.store(Surface::None);
        }
        subtitles_.fill(event,now,surface);
        send_level(event.dump(-1));
    }
    void send_level(const std::string& data) const {
        std::lock_guard<std::mutex> lk(paint_mu_);
        if (visible_ && ready()) send_udp_json(port,data);
    }
    void volume(int pct) const {
        if (!ready()) return;
        auto event = json::Value::make_obj();
        event["cmd"] = json::Value::make_str("volume");
        event["percent"] = json::Value::make_int(pct);
        event["muted"] = json::Value::make_bool(pct == 0);
        send_level(event.dump(-1));
    }
    void notice(const char* kind) const {
        send_level(std::string("{\"cmd\":\"notice\",\"kind\":\"")+kind+"\"}");
    }
};
} // namespace openstation
