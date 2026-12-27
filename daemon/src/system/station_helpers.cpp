#include "platform/device_profile.hpp"
#include "system/station_helpers.hpp"
#include "system/tv_home.hpp"

#include "assistant/proxy_selector.hpp"
#include "assistant/tls_ws_client.hpp"
#include "net/http_client.hpp"
#include "ota/apk_path.hpp"
#include "system/app_permission_policy.hpp"
#include "utils/base64.hpp"
#include "utils/logger.hpp"
#include "utils/tiny_jpeg.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <csignal>
#include <dirent.h>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace openstation {

std::atomic<bool> g_stop{false};

void on_signal(int) {
    g_stop.store(true);
}

bool is_udp_port_bound(int port) {
    char needle[16];
    snprintf(needle, sizeof(needle), ":%04X", static_cast<unsigned int>(port) & 0xFFFF);
    const size_t nlen = std::strlen(needle);
    const char* files[] = {"/proc/net/udp", "/proc/net/udp6"};
    for (const char* path : files) {
        FILE* f = fopen(path, "re");
        if (!f) continue;
        char line[512];
        if (fgets(line, sizeof(line), f)) {
            while (fgets(line, sizeof(line), f)) {
                // Columns: sl  local_address rem_address ...  Match ONLY local_address port!
                char sl[32]{}, local_addr[96]{};
                if (std::sscanf(line, "%31s %95s", sl, local_addr) == 2) {
                    const size_t l = std::strlen(local_addr);
                    if (l >= nlen && std::strcmp(local_addr + (l - nlen), needle) == 0) {
                        fclose(f);
                        return true;
                    }
                }
            }
        }
        fclose(f);
    }
    return false;
}

bool send_udp_json(int port, const std::string& payload) {
    // UDP 8086 is the Android OpenStationLauncher player bus. Station Midi has no
    // Android runtime, so drop those datagrams instead of talking to a dead port.
    if (port == 8086 && !platform::current_profile().has_android) return false;
    static std::mutex s_mu;
    static int s_fd = -1;
    std::lock_guard<std::mutex> lk(s_mu);
    if (s_fd < 0) {
        s_fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (s_fd < 0) return false;
    }
    struct sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ssize_t n = sendto(s_fd, payload.data(), payload.size(), 0,
                       reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr));
    return n == static_cast<ssize_t>(payload.size());
}

bool ensure_launcher_service_udp(int port) {
    if (!platform::current_profile().has_android) return false;
    if (is_udp_port_bound(port)) return true;
    LOGI("Main", "StationAudioService UDP %d not bound yet; starting foreground service...", port);
    spawn_detached({
        "/system/bin/am", "start-foreground-service",
        "-n", "com.openstation.launcher/.StationAudioService"
    });
    for (int i = 0; i < 30 && !g_stop.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        if (is_udp_port_bound(port)) {
            LOGI("Main", "StationAudioService UDP %d ready after %d ms", port, (i + 1) * 80);
            return true;
        }
    }
    LOGW("Main", "Timed out waiting for StationAudioService UDP %d", port);
    return is_udp_port_bound(port);
}

json::Value MusicPlaybackState::to_json() const {
    using json::Value;
    Value o = Value::make_obj();
    o["playing"] = Value::make_bool(playing);
    o["paused"] = Value::make_bool(paused);
    o["buffering"] = Value::make_bool(buffering);
    o["ducked"] = Value::make_bool(ducked);
    o["sourceType"] = Value::make_str(source);
    o["sourceLabel"] = Value::make_str(source_label);
    o["waveMood"] = Value::make_str(wave_mood);
    o["quality"] = Value::make_str(quality);
    o["codecLabel"] = Value::make_str(codec_label);
    o["trackId"] = Value::make_str(track_id);
    o["title"] = Value::make_str(title);
    o["artist"] = Value::make_str(artist);
    o["album"] = Value::make_str(album);
    o["coverUrl"] = Value::make_str(cover_url);
    o["durationMs"] = Value::make_int(duration_ms);
    o["positionMs"] = Value::make_int(position_ms);
    o["liked"] = Value::make_bool(liked);
    o["shuffle"] = Value::make_bool(shuffle);
    o["hasAuth"] = Value::make_bool(has_auth);
    o["userLogin"] = Value::make_str(user_login);
    o["hasPlus"] = Value::make_bool(has_plus);
    o["permalinkUrl"] = Value::make_str(permalink_url);
    o["streamUrl"] = Value::make_str(stream_url);
    o["error"] = Value::make_str(error);
    o["seq"] = Value::make_int(static_cast<int64_t>(seq));
    o["updatedMs"] = Value::make_int(updated_ms);
    return o;
}

void MusicPlaybackState::update_from_json(const json::Value& v, int64_t now_ms) {
    const std::string in_src = (v.get("sourceType") && v.get("sourceType")->is_str())
                                   ? v.get("sourceType")->as_str()
                                   : source;
    const uint64_t in_seq = (v.get("seq") && v.get("seq")->is_num())
                                ? static_cast<uint64_t>(std::max<int64_t>(0, v.get("seq")->as_i64(0)))
                                : 0ULL;
    // Ignore stale out-of-order asynchronous HTTP snapshots from the same Android player,
    // UNLESS the Launcher service restarted (in_seq reset to <= 3) or >30s elapsed.
    const bool launcher_restarted = (in_seq > 0 && in_seq <= 3 && remote_seq > 5) ||
                                    (updated_ms > 0 && now_ms - updated_ms > 30000);
    if (!launcher_restarted && in_seq > 0 && remote_seq > 0 && in_src == remote_source && in_seq < remote_seq) {
        return;
    }
    if (in_seq > 0) {
        remote_seq = in_seq;
        remote_source = in_src;
    } else if (in_src != remote_source) {
        remote_seq = 0;
        remote_source = in_src;
    }
    if (const auto* p = v.get("playing")) playing = p->as_bool(playing);
    if (const auto* p = v.get("paused")) paused = p->as_bool(paused);
    if (const auto* p = v.get("buffering")) buffering = p->as_bool(buffering);
    if (const auto* p = v.get("ducked")) ducked = p->as_bool(ducked);
    if (const auto* p = v.get("sourceType"); p && p->is_str()) source = p->as_str();
    if (const auto* p = v.get("sourceLabel"); p && p->is_str()) source_label = p->as_str();
    if (const auto* p = v.get("waveMood"); p && p->is_str()) wave_mood = p->as_str();
    if (const auto* p = v.get("quality"); p && p->is_str()) quality = p->as_str();
    if (const auto* p = v.get("codecLabel"); p && p->is_str()) codec_label = p->as_str();
    if (const auto* p = v.get("trackId"); p && p->is_str()) track_id = p->as_str();
    if (const auto* p = v.get("title"); p && p->is_str()) title = p->as_str();
    if (const auto* p = v.get("artist"); p && p->is_str()) artist = p->as_str();
    if (const auto* p = v.get("album"); p && p->is_str()) album = p->as_str();
    if (const auto* p = v.get("coverUrl"); p && p->is_str()) cover_url = p->as_str();
    if (const auto* p = v.get("permalinkUrl"); p && p->is_str()) permalink_url = p->as_str();
    else if (const auto* ct = v.get("currentTrack"); ct && ct->is_obj()) {
        if (const auto* pu = ct->get("permalinkUrl"); pu && pu->is_str()) permalink_url = pu->as_str();
    } else if (v.get("trackId")) {
        permalink_url.clear();
    }
    if (const auto* p = v.get("streamUrl"); p && p->is_str()) stream_url = p->as_str();
    else if (const auto* ct = v.get("currentTrack"); ct && ct->is_obj()) {
        if (const auto* su = ct->get("streamUrl"); su && su->is_str()) stream_url = su->as_str();
    } else if (v.get("trackId")) {
        stream_url.clear();
    }
    if (const auto* p = v.get("durationMs"); p && p->is_num()) duration_ms = p->as_i64(duration_ms);
    if (const auto* p = v.get("positionMs"); p && p->is_num()) position_ms = p->as_i64(position_ms);
    if (const auto* p = v.get("liked")) liked = p->as_bool(liked);
    if (const auto* p = v.get("shuffle")) shuffle = p->as_bool(shuffle);
    if (const auto* p = v.get("hasAuth")) has_auth = p->as_bool(has_auth);
    if (const auto* p = v.get("userLogin"); p && p->is_str()) user_login = p->as_str();
    if (const auto* p = v.get("hasPlus")) has_plus = p->as_bool(has_plus);
    if (const auto* p = v.get("error"); p && p->is_str()) error = p->as_str();
    ++seq;
    updated_ms = now_ms;
}

bool write_cec_hex(const std::string& bytes_hex) {
    FILE* f = fopen("/sys/class/cec/cmd", "w");
    if (!f) return false;
    bool ok = (fprintf(f, "%s", bytes_hex.c_str()) >= 0);
    if (fflush(f) != 0) ok = false;
    if (fclose(f) != 0) ok = false;
    return ok;
}

bool is_valid_output_route(const std::string& r) {
    return r == "auto" || r == "speakers" || r == "headphones" || r == "both" || r == "hdmi";
}

bool is_valid_ring_mode(const std::string& m) {
    return m == "off" || m == "solid" || m == "breathe" || m == "spinner" ||
           m == "rainbow" || m == "music" || m == "voice" || m == "spectrum";
}

bool is_valid_screen_mode(const std::string& m) {
    return m == "off" || m == "clock" || m == "face" || m == "text" || m == "spectrum" || m == "snake";
}

bool contains_case_insensitive(const std::string& hay, const std::string& needle) {
    if (needle.empty()) return false;
    auto it = std::search(hay.begin(), hay.end(), needle.begin(), needle.end(),
                          [](char a, char b) {
                              return std::tolower(static_cast<unsigned char>(a)) ==
                                     std::tolower(static_cast<unsigned char>(b));
                          });
    return it != hay.end();
}

bool is_valid_package_name(const std::string& pkg) {
    if (pkg.empty() || pkg.size() > 128) return false;
    if (pkg.front() == '.' || pkg.back() == '.' || pkg.find('.') == std::string::npos ||
        pkg.find("..") != std::string::npos) {
        return false;
    }
    for (unsigned char c : pkg) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '.' || c == '_')) {
            return false;
        }
    }
    return true;
}

bool spawn_detached(const std::vector<std::string>& args) {
    if (args.empty()) return false;
    std::vector<char*> c_args;
    c_args.reserve(args.size() + 1);
    for (const auto& s : args) c_args.push_back(const_cast<char*>(s.c_str()));
    c_args.push_back(nullptr);
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        pid_t pid2 = fork();
        if (pid2 < 0) _exit(1);
        if (pid2 == 0) {
            setsid();
            int nullfd = open("/dev/null", O_RDWR);
            if (nullfd >= 0) {
                dup2(nullfd, STDIN_FILENO);
                dup2(nullfd, STDOUT_FILENO);
                dup2(nullfd, STDERR_FILENO);
                if (nullfd > 2) ::close(nullfd);
            }
            for (int fd = 3; fd < 1024; ++fd) ::close(fd);
            execvp(c_args[0], c_args.data());
            _exit(127);
        }
        _exit(0);
    }
    int st = 0;
    pid_t waited;
    do { waited = waitpid(pid, &st, 0); } while (waited < 0 && errno == EINTR);
    return waited == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

bool file_exists_plain(const char* path) {
    struct stat st {};
    return ::stat(path, &st) == 0;
}

bool write_text_file_atomic(const char* path, const std::string& content) {
    static std::atomic<uint64_t> tmp_seq{0};
    std::string tmp = std::string(path) + ".tmp." + std::to_string(static_cast<long>(getpid())) +
                      "." + std::to_string(tmp_seq.fetch_add(1, std::memory_order_relaxed) + 1);
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    size_t off = 0;
    bool ok = true;
    while (off < content.size()) {
        ssize_t n = ::write(fd, content.data() + off, content.size() - off);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            ok = false;
            break;
        }
        off += static_cast<size_t>(n);
    }
    if (ok && ::fsync(fd) != 0) ok = false;
    if (::close(fd) != 0) ok = false;
    if (!ok || ::rename(tmp.c_str(), path) != 0) {
        ::unlink(tmp.c_str());
        return false;
    }
    ::chmod(path, 0644);
    return true;
}

namespace {
// Bump the version when the script changes: an older watchdog is replaced on the next start.
constexpr char kWatchdogTag[] = "openstation-daemon-watchdog";
constexpr char kWatchdogVersion[] = "openstation-daemon-watchdog v1";
constexpr char kWatchdogScript[] = R"SH(
D=/data/local/openstation
miss=0
alive=0
pause=60
while true; do
  sleep 20
  # Running, an OTA is being applied, or OpenStation was removed: nothing to do.
  if pidof openstationd >/dev/null 2>&1 || [ -e $D/ota_apply.sh ] || [ ! -x $D/openstationd ]; then
    miss=0
    alive=$((alive+1))
    # Healthy for 10 minutes again: forget earlier crashes.
    [ $alive -ge 30 ] && pause=60
    continue
  fi
  alive=0
  miss=$((miss+1))
  # Restarts (OTA, panel, assistant) leave a gap of seconds; only a minute of absence is a crash.
  [ $miss -lt 3 ] && continue
  miss=0
  if [ -f $D/watchdog.log ] && [ "$(wc -c < $D/watchdog.log)" -gt 65536 ]; then
    tail -n 200 $D/watchdog.log > $D/watchdog.log.tmp && mv -f $D/watchdog.log.tmp $D/watchdog.log
  fi
  echo "$(date '+%F %T') openstationd was not running for a minute; restarting" >> $D/watchdog.log
  LD_LIBRARY_PATH=$D/lib:/vendor/lib64:/system/lib64 $D/openstationd --daemon </dev/null >>$D/boot.log 2>&1
  # A crash loop backs off: 1, 2, 4 ... 10 min between restarts.
  sleep $pause
  [ $pause -lt 600 ] && pause=$((pause*2))
done
)SH";
}  // namespace

bool ensure_daemon_watchdog() {
    // One watchdog at a time; replace one left by an older firmware version.
    bool current_running = false;
    if (DIR* dir = opendir("/proc")) {
        while (dirent* ent = readdir(dir)) {
            const char* name = ent->d_name;
            if (!name[0] || !std::isdigit(static_cast<unsigned char>(name[0]))) continue;
            const pid_t pid = static_cast<pid_t>(std::atol(name));
            if (pid <= 1 || pid == getpid()) continue;
            std::string path = std::string("/proc/") + name + "/cmdline";
            FILE* f = std::fopen(path.c_str(), "rb");
            if (!f) continue;
            char buf[512];
            const size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
            std::fclose(f);
            std::string cmd(buf, n);
            if (cmd.find(kWatchdogTag) == std::string::npos) continue;
            if (cmd.find(kWatchdogVersion) != std::string::npos && !current_running) {
                current_running = true;
            } else {
                ::kill(pid, SIGTERM);  // outdated or duplicate
            }
        }
        closedir(dir);
    }
    // Patch legacy installer rc_block.sh once per process so its Phase-B loop respects active OTA scripts.
    static bool rc_guard_checked = false;
    if (!rc_guard_checked) {
        rc_guard_checked = true;
        const char* rc_path = "/data/local/openstation/rc_block.sh";
        if (FILE* f = std::fopen(rc_path, "rb")) {
            std::string body;
            char buf[4096];
            size_t n = 0;
            while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) body.append(buf, n);
            std::fclose(f);
            const std::string needle = "ensure_openstationd() {\n    [ -f /data/local/openstation/pause_usb_guard ] && return 0";
            const size_t pos = body.find(needle);
            if (pos != std::string::npos && body.find("ota_apply.sh") == std::string::npos) {
                std::string updated = body.substr(0, pos + needle.size()) +
                    "\n    [ -e /data/local/openstation/ota_apply.sh ] && return 0" +
                    body.substr(pos + needle.size());
                const std::string tmp = std::string(rc_path) + ".tmp";
                if (FILE* out = std::fopen(tmp.c_str(), "wbe")) {
                    bool ok = (std::fwrite(updated.data(), 1, updated.size(), out) == updated.size());
                    if (ok && std::fflush(out) != 0) ok = false;
                    if (ok && ::fsync(fileno(out)) != 0) ok = false;
                    if (std::fclose(out) != 0) ok = false;
                    if (ok && ::chmod(tmp.c_str(), 0755) == 0 && ::rename(tmp.c_str(), rc_path) == 0) {
                        LOGI("Main", "Patched rc_block.sh ensure_openstationd to pause during OTA");
                    } else {
                        ::unlink(tmp.c_str());
                    }
                }
            }
        }
    }
    if (current_running) return true;
    const std::string script = std::string("# ") + kWatchdogVersion + "\n" + kWatchdogScript;
    const char* shell = platform::current_profile().has_android ? "/system/bin/sh" : "/bin/sh";
    const bool ok = spawn_detached({shell, "-c", script});
    LOGI("Main", "Daemon watchdog %s", ok ? "started" : "could not be started");
    return ok;
}

bool schedule_daemon_restart(int delay_ms) {
    int clamped_ms = std::clamp(delay_ms, 200, 15000);
    double delay_sec = static_cast<double>(clamped_ms) / 1000.0;
    long pid_l = static_cast<long>(getpid());
    if (!platform::current_profile().has_android) {
        // Station Midi: S99openstation's supervisor restarts the daemon as soon as it exits.
        char sh_cmd[160];
        snprintf(sh_cmd, sizeof(sh_cmd), "sleep %.2f; kill -TERM %ld 2>/dev/null", delay_sec, pid_l);
        return spawn_detached({"/bin/sh", "-c", sh_cmd});
    }
    char sh_cmd[640];
    snprintf(sh_cmd, sizeof(sh_cmd),
             "sleep %.2f; kill -TERM %ld 2>/dev/null; "
             "i=0; while kill -0 %ld 2>/dev/null && [ $i -lt 15 ]; do sleep 0.2; i=$((i+1)); done; "
             "kill -KILL %ld 2>/dev/null; killall -9 openstationd 2>/dev/null || true; sleep 0.3; "
             "LD_LIBRARY_PATH=/data/local/openstation/lib:/vendor/lib64:/system/lib64 "
             "/data/local/openstation/openstationd --daemon </dev/null >>/data/local/openstation/boot.log 2>&1",
             delay_sec, pid_l, pid_l, pid_l);
    const char* shell = platform::current_profile().has_android ? "/system/bin/sh" : "/bin/sh";
    return spawn_detached({shell, "-c", sh_cmd});
}

std::string normalize_cec_action(const std::string& raw) {
    if (raw == "wakeup") return "wake";
    if (raw == "volume_up") return "vol_up";
    if (raw == "volume_down") return "vol_down";
    return raw;
}

void exec_hdmi_cec_action(const std::string& raw_act) {
    std::string act = normalize_cec_action(raw_act);
    unsigned int la = 4;
    if (FILE* f = fopen("/sys/class/cec/log_addr", "r")) {
        unsigned int v = 4;
        if (fscanf(f, "%x", &v) == 1 && v >= 1 && v < 15) la = v;
        fclose(f);
    }
    unsigned int p0 = 0x10, p1 = 0x00;
    if (FILE* f = fopen("/sys/class/cec/physical_addr", "r")) {
        unsigned int pa = 0x1000;
        if (fscanf(f, "%x", &pa) == 1) {
            p0 = (pa >> 8) & 0xFF;
            p1 = pa & 0xFF;
        }
        fclose(f);
    }
    char cmd[48];
    int failed = 0;
    auto send_frame = [&] {
        if (!write_cec_hex(cmd)) ++failed;
    };
    if (act == "query_power") {
        // Give Device Power Status is a query only. Send TV (0) cleanly without
        // writing a second CEC frame 35 ms later on top of the TV's reply frame.
        snprintf(cmd, sizeof(cmd), "%X0 8F", la);
        send_frame();
    } else if (act == "query_power_avr") {
        // Separate Audio System / AV Receiver (logical address 5) poll invoked by
        // tv_power_worker only after the TV query window has finished.
        snprintf(cmd, sizeof(cmd), "%X5 8F", la);
        (void)write_cec_hex(cmd);
    } else if (act == "wake") {
        // One Touch Play: send both Image View On (0x04) and Text View On (0x0D)
        // followed by Active Source (0x82) using the live physical address so TVs
        // that re-negotiate HPD during wakeup stay powered on and lock onto our input.
        snprintf(cmd, sizeof(cmd), "%X0 04", la);
        send_frame();
        usleep(80000);
        snprintf(cmd, sizeof(cmd), "%X0 0D", la);
        send_frame();
        usleep(80000);
        if (FILE* f = fopen("/sys/class/cec/physical_addr", "r")) {
            unsigned int pa = 0x1000;
            if (fscanf(f, "%x", &pa) == 1 && pa != 0xFFFF && pa != 0x0000) {
                p0 = (pa >> 8) & 0xFF;
                p1 = pa & 0xFF;
            }
            fclose(f);
        }
        snprintf(cmd, sizeof(cmd), "%XF 82 %02X %02X", la, p0, p1);
        send_frame();
    } else if (act == "active_source") {
        snprintf(cmd, sizeof(cmd), "%XF 82 %02X %02X", la, p0, p1);
        send_frame();
    } else if (act == "standby") {
        // Send Standby both to TV (0x0) and Broadcast (0xF), plus discrete
        // User Control "Power Off Function" (0x6C, never power-toggle 0x40),
        // because many Samsung Anynet+ TVs ignore unicast Standby alone when
        // the Playback logical address is not Active Source.
        snprintf(cmd, sizeof(cmd), "%X0 36", la);
        send_frame();
        usleep(50000);
        snprintf(cmd, sizeof(cmd), "%XF 36", la);
        send_frame();
        usleep(50000);
        snprintf(cmd, sizeof(cmd), "%X0 44 6C", la);
        send_frame();
        usleep(40000);
        snprintf(cmd, sizeof(cmd), "%X0 45", la);
        send_frame();
        usleep(20000);
    } else if (act == "vol_up" || act == "vol_down" || act == "mute") {
        unsigned int key = (act == "vol_up") ? 0x41 : ((act == "vol_down") ? 0x42 : 0x43);
        snprintf(cmd, sizeof(cmd), "%X0 44 %02X", la, key);
        send_frame();
        usleep(35000);
        snprintf(cmd, sizeof(cmd), "%X0 45", la);
        send_frame();
        // Best-effort forward to CEC Audio System / AV Receiver (logical address 5) as well.
        usleep(25000);
        snprintf(cmd, sizeof(cmd), "%X5 44 %02X", la, key);
        if (write_cec_hex(cmd)) {
            usleep(35000);
            snprintf(cmd, sizeof(cmd), "%X5 45", la);
            (void)write_cec_hex(cmd);
        }
    }
    if (failed) {
        LOGW("HDMI-CEC", "%s failed to write %d frame(s) to /sys/class/cec/cmd", act.c_str(), failed);
    }
}

std::string get_query_param(const std::string& query, const std::string& key) {
    size_t pos = 0;
    while (pos < query.size()) {
        size_t amp = query.find('&', pos);
        if (amp == std::string::npos) amp = query.size();
        size_t eq = query.find('=', pos);
        if (eq != std::string::npos && eq < amp && query.substr(pos, eq - pos) == key) {
            return query.substr(eq + 1, amp - eq - 1);
        }
        pos = amp + 1;
    }
    return "";
}

bool is_valid_eq_preset(const std::string& p) {
    return p == "balanced" || p == "flat" || p == "bass_boost" || p == "vocal" ||
           p == "night" || p == "rock" || p == "electronic" || p == "custom";
}

bool is_valid_clock_style(const std::string& s) {
    return s == "classic" || s == "minimal" || s == "bold" || s == "seconds" ||
           s == "binary" || s == "neon" || s == "retro" || s == "matrix" ||
           s == "yandex1" || s == "yandex2" || s == "yandex3";
}

bool is_valid_visualizer_style(const std::string& s) {
    return s == "pulse_bars" || s == "beat_wave" || s == "bass_nova" ||
           s == "mirror_meter" || s == "spark_burst" || s == "vu_plasma" ||
           s == "track_title" || s == "stock_wave" || s == "stock_pads" ||
           s == "stock_bricks" || s == "stock_fluid";
}

std::string url_decode_str(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    auto hex_val = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '+') {
            out.push_back(' ');
        } else if (s[i] == '%' && i + 2 < s.size()) {
            int hi = hex_val(s[i + 1]);
            int lo = hex_val(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
            out.push_back(s[i]);
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

std::string normalize_voice_name(const std::string& raw, const std::string& current_voice) {
    static const char* kAllVoices[] = {
        // Female (14)
        "Leda", "Aoede", "Sulafat", "Kore", "Zephyr", "Autonoe", "Callirrhoe", "Despina", "Achernar",
        "Erinome", "Gacrux", "Laomedeia", "Pulcherrima", "Vindemiatrix",
        // Male (16)
        "Charon", "Puck", "Algenib", "Zubenelgenubi", "Sadachbia", "Fenrir", "Orus", "Achird", "Algieba",
        "Alnilam", "Enceladus", "Iapetus", "Rasalgethi", "Sadaltager", "Schedar", "Umbriel"};
    static const char* kFemaleVoices[] = {"Leda", "Aoede", "Sulafat", "Kore", "Zephyr", "Autonoe", "Callirrhoe",
                                          "Despina", "Achernar", "Erinome", "Gacrux", "Laomedeia", "Pulcherrima",
                                          "Vindemiatrix"};
    static const char* kMaleVoices[] = {"Charon", "Puck", "Algenib", "Zubenelgenubi", "Sadachbia", "Fenrir", "Orus",
                                        "Achird", "Algieba", "Alnilam", "Enceladus", "Iapetus", "Rasalgethi",
                                        "Sadaltager", "Schedar", "Umbriel"};

    std::string low;
    low.reserve(raw.size());
    for (unsigned char ch : raw) {
        if (ch < 128) low.push_back(static_cast<char>(std::tolower(ch)));
        else low.push_back(static_cast<char>(ch));
    }
    for (const char* v : kAllVoices) {
        std::string lv;
        for (const char* p = v; *p; ++p) lv.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(*p))));
        if (low.find(lv) != std::string::npos) return v;
    }
    if (low.find("нежный") != std::string::npos || low.find("мягк") != std::string::npos ||
        low.find("kore") != std::string::npos) return "Kore";
    if (low.find("тепл") != std::string::npos || low.find("тёпл") != std::string::npos) return "Aoede";
    if (low.find("выраз") != std::string::npos) return "Leda";
    if (low.find("ярк") != std::string::npos || low.find("бодр") != std::string::npos) return "Zephyr";
    if (low.find("глубок") != std::string::npos || low.find("спокой") != std::string::npos ||
        low.find("низк") != std::string::npos) return "Charon";
    if (low.find("энерг") != std::string::npos) return "Fenrir";
    if (low.find("дружел") != std::string::npos) return "Puck";
    if (low.find("уверен") != std::string::npos) return "Orus";

    if (low.find("муж") != std::string::npos || low.find("male") != std::string::npos ||
        low.find("парен") != std::string::npos || low.find("парн") != std::string::npos) {
        for (const char* v : kMaleVoices) {
            if (current_voice != v) return v;
        }
        return "Charon";
    }
    if (low.find("жен") != std::string::npos || low.find("female") != std::string::npos ||
        low.find("девуш") != std::string::npos) {
        for (const char* v : kFemaleVoices) {
            if (current_voice != v) return v;
        }
        return "Aoede";
    }
    for (size_t i = 0; i < sizeof(kAllVoices) / sizeof(kAllVoices[0]); ++i) {
        if (current_voice == kAllVoices[i]) {
            return kAllVoices[(i + 1) % (sizeof(kAllVoices) / sizeof(kAllVoices[0]))];
        }
    }
    return "Aoede";
}

size_t find_nearest_eq_band(int freq_hz) {
    static constexpr int kCenters[10] = {31, 62, 125, 250, 500, 1000, 2000, 4000, 8000, 16000};
    size_t best_idx = 0;
    double best_dist = 1e9;
    double lf = std::log2(static_cast<double>(std::max(10, freq_hz)));
    for (size_t i = 0; i < 10; ++i) {
        double d = std::abs(lf - std::log2(static_cast<double>(kCenters[i])));
        if (d < best_dist) {
            best_dist = d;
            best_idx = i;
        }
    }
    return best_idx;
}

void parse_hex_rgb(const std::string& hex, uint8_t& r, uint8_t& g, uint8_t& b) {
    r = 0; g = 220; b = 255;
    std::string s = hex;
    if (!s.empty() && s[0] == '#') s.erase(s.begin());
    if (s.size() == 6) {
        char* end = nullptr;
        unsigned long v = std::strtoul(s.c_str(), &end, 16);
        if (end && *end == '\0') {
            r = static_cast<uint8_t>((v >> 16) & 0xFF);
            g = static_cast<uint8_t>((v >> 8) & 0xFF);
            b = static_cast<uint8_t>(v & 0xFF);
        }
    }
}

void dispatch_remote_text(const std::string& txt) {
    static std::atomic<uint64_t> text_seq{1};
    std::string seq = std::to_string(static_cast<long>(getpid())) + "_" + std::to_string(text_seq.fetch_add(1));
    json::Value payload = json::Value::make_obj();
    payload["cmd"] = json::Value::make_str("text");
    payload["seq"] = json::Value::make_str(seq);
    payload["text"] = json::Value::make_str(txt);
    send_udp_json(8085, payload.dump(-1));
}

std::string read_first_line(const char* path) {
    FILE* f = fopen(path, "r");
    if (!f) return "";
    char buf[256] = {};
    std::string out;
    if (fgets(buf, sizeof(buf), f)) {
        out = buf;
        while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ')) {
            out.pop_back();
        }
    }
    fclose(f);
    return out;
}

ShellResult run_argv_with_timeout(const std::vector<std::string>& args, int timeout_sec, size_t max_bytes, int stdin_fd) {
    ShellResult sr;
    if (args.empty()) {
        sr.output = "empty argv";
        return sr;
    }
    int pipefd[2] = {-1, -1};
    if (pipe2(pipefd, O_CLOEXEC) != 0) {
        sr.output = std::string("pipe() failed: ") + strerror(errno);
        return sr;
    }

    // Build argv pointer array BEFORE fork() so the child never allocates on heap (async-signal-safe).
    std::vector<char*> c_args;
    c_args.reserve(args.size() + 1);
    for (const auto& s : args) c_args.push_back(const_cast<char*>(s.c_str()));
    c_args.push_back(nullptr);

    pid_t pid = fork();
    if (pid < 0) {
        sr.output = std::string("fork() failed: ") + strerror(errno);
        ::close(pipefd[0]);
        ::close(pipefd[1]);
        return sr;
    }

    if (pid == 0) {
        setpgid(0, 0);
        if (stdin_fd >= 0) {
            if (stdin_fd != STDIN_FILENO) {
                dup2(stdin_fd, STDIN_FILENO);
                ::close(stdin_fd);
            } else {
                int sfl = fcntl(STDIN_FILENO, F_GETFD, 0);
                if (sfl >= 0 && (sfl & FD_CLOEXEC)) fcntl(STDIN_FILENO, F_SETFD, sfl & ~FD_CLOEXEC);
            }
        } else {
            int devnull = open("/dev/null", O_RDONLY);
            if (devnull >= 0) {
                dup2(devnull, STDIN_FILENO);
                if (devnull > 2) ::close(devnull);
            }
        }
        dup2(pipefd[1], STDOUT_FILENO);
        dup2(pipefd[1], STDERR_FILENO);
        ::close(pipefd[0]);
        ::close(pipefd[1]);
        long max_fd = ::sysconf(_SC_OPEN_MAX);
        if (max_fd < 1024 || max_fd > 4096) max_fd = 1024;
        for (int fd = 3; fd < static_cast<int>(max_fd); ++fd) ::close(fd);
        execvp(c_args[0], c_args.data());
        _exit(127);
    }

    ::close(pipefd[1]);
    int fl = fcntl(pipefd[0], F_GETFL, 0);
    if (fl >= 0) fcntl(pipefd[0], F_SETFL, fl | O_NONBLOCK);

    int tsec = std::clamp(timeout_sec, 1, 300);
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(tsec);
    std::string raw;
    raw.reserve(4096);
    bool truncated = false;
    const size_t capture_cap = max_bytes * 2;
    char buf[2048];
    while (!g_stop.load()) {
        auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                        deadline - std::chrono::steady_clock::now())
                        .count();
        if (left <= 0) {
            sr.timed_out = true;
            break;
        }
        struct pollfd pfd {};
        pfd.fd = pipefd[0];
        pfd.events = POLLIN;
        int pr = poll(&pfd, 1, static_cast<int>(std::min<int64_t>(left, 150)));
        if (pr > 0) {
            ssize_t n = read(pipefd[0], buf, sizeof(buf));
            if (n > 0) {
                if (raw.size() < capture_cap) {
                    size_t take = std::min(static_cast<size_t>(n), capture_cap - raw.size());
                    raw.append(buf, take);
                    if (take < static_cast<size_t>(n)) truncated = true;
                } else {
                    truncated = true;
                }
                continue;
            }
            if (n == 0) break;
            if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) break;
        } else if (pr < 0 && errno != EINTR) {
            break;
        }
    }

    ::close(pipefd[0]);

    int st = 0;
    pid_t wp = 0;
    if (!sr.timed_out && !g_stop.load()) {
        // Bounded wait after pipe EOF so a child that closed stdout but hung never stalls forever.
        const auto wait_end = std::min(deadline, std::chrono::steady_clock::now() + std::chrono::seconds(2));
        while (true) {
            wp = waitpid(pid, &st, WNOHANG);
            if (wp != 0) {
                if (wp < 0 && errno == EINTR) continue;
                break;
            }
            if (g_stop.load() || std::chrono::steady_clock::now() >= wait_end) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    } else {
        do {
            wp = waitpid(pid, &st, WNOHANG);
        } while (wp < 0 && errno == EINTR);
    }
    if (wp == 0) {
        kill(-pid, SIGTERM);
        kill(pid, SIGTERM);
        for (int i = 0; i < 15; ++i) {
            wp = waitpid(pid, &st, WNOHANG);
            if (wp > 0 || (wp < 0 && errno != EINTR)) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (wp == 0) {
            kill(-pid, SIGKILL);
            kill(pid, SIGKILL);
            while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        }
        sr.timed_out = true;
    } else if (wp > 0) {
        if (WIFEXITED(st)) sr.exit_code = WEXITSTATUS(st);
        else if (WIFSIGNALED(st)) sr.exit_code = 128 + WTERMSIG(st);
    }

    sr.output = ensure_utf8_and_truncate(raw, max_bytes);
    if (truncated) sr.output += "\n...[truncated]";
    return sr;
}

ShellResult run_shell_with_timeout(const std::string& command, int timeout_sec, size_t max_bytes) {
    const char* shell = platform::current_profile().has_android ? "/system/bin/sh" : "/bin/sh";
    return run_argv_with_timeout({shell, "-c", command}, std::clamp(timeout_sec, 1, 300), max_bytes);
}

std::string run_cmd_capture(const char* cmd) {
    if (!cmd || !*cmd) return {};
    return run_shell_with_timeout(cmd, 8, 65536).output;
}

std::string trim_ws_copy(const std::string& s) {
    size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    size_t e = s.size();
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
    return s.substr(b, e - b);
}

bool is_valid_dns_host(const std::string& host) {
    if (host.empty() || host.size() > 128) return false;
    for (unsigned char c : host) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '.' || c == '-')) {
            return false;
        }
    }
    return true;
}

json::Value probe_gemini_live_json(const std::string& api_key_in,
                                   const std::string& model_in,
                                   const std::string& proxy_host_in) {
    using json::Value;

    std::string key = trim_ws_copy(api_key_in);
    std::string model = trim_ws_copy(model_in);
    if (model.empty()) model = "gemini-4-live";
    if (model.rfind("models/", 0) != 0) model = "models/" + model;
    std::string proxy_host = trim_ws_copy(proxy_host_in);

    Value res = Value::make_obj();
    auto has_ctl = [](const std::string& s) {
        for (unsigned char c : s) {
            if (c < 0x20 || c == 0x7F || std::isspace(c)) return true;
        }
        return false;
    };
    if (key.empty() || has_ctl(key)) {
        res["ok"] = Value::make_bool(false);
        res["via"] = Value::make_str("");
        res["latencyMs"] = Value::make_int(0);
        res["code"] = Value::make_int(0);
        res["error"] = Value::make_str(key.empty() ? "Укажите Gemini API Key" : "Некорректные символы в Gemini API Key");
        return res;
    }

    ensure_sntp_time(1500);

    std::string path = "/ws/google.ai.generativelanguage.v1beta.GenerativeService.BidiGenerateContent?key=" + url_encode(key);
    Value gen_cfg = Value::make_obj();
    Value mods = Value::make_arr();
    mods.push(Value::make_str("AUDIO"));
    gen_cfg["responseModalities"] = std::move(mods);
    Value setup_inner = Value::make_obj();
    setup_inner["model"] = Value::make_str(model);
    setup_inner["generationConfig"] = std::move(gen_cfg);
    Value setup_msg = Value::make_obj();
    setup_msg["setup"] = std::move(setup_inner);
    std::string setup_payload = setup_msg.dump(-1);

    std::vector<std::string> targets;
    targets.push_back("");
    if (!proxy_host.empty()) targets.push_back(proxy_host);

    std::string last_err;
    std::string last_via = "direct";
    int last_code = 0;
    int64_t last_ms = 0;

    for (size_t idx = 0; idx < targets.size(); ++idx) {
        const std::string& host_override = targets[idx];
        last_via = host_override.empty() ? "direct" : host_override;
        auto t0 = std::chrono::steady_clock::now();

        TlsWsClient ws;
        std::string err;
        bool connected = host_override.empty()
            ? ws.connect("generativelanguage.googleapis.com", 443, path,
                         "/data/local/openstation/cacert.pem", err, 5500)
            : connect_best_proxy(ws, host_override, path, "/data/local/openstation/cacert.pem", err, 5500);
        if (!connected) {
            last_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - t0).count();
            last_err = err.empty() ? "TLS connect failed" : err;
            last_code = 0;
            continue;
        }
        if (!ws.send_text(setup_payload)) {
            ws.close();
            last_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - t0).count();
            last_err = "Failed to send Gemini setup";
            last_code = 0;
            continue;
        }
        WsFrame fr;
        std::string rerr;
        WsRecvStatus st = ws.recv_frame(fr, 5000, rerr);
        ws.close();
        last_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - t0).count();

        if (st == WsRecvStatus::Frame) {
            Value j;
            if (json::Parser::parse(fr.payload, j) && j.is_obj()) {
                if (const auto* eo = j.get("error"); eo && eo->is_obj()) {
                    const auto* msgp = eo->get("message");
                    last_err = (msgp && msgp->is_str()) ? msgp->as_str() : "Gemini API error";
                    last_code = 400;
                    std::string low = last_err;
                    for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                    if (low.find("location") != std::string::npos ||
                        low.find("region") != std::string::npos ||
                        low.find("country") != std::string::npos) {
                        continue;
                    }
                    break;
                }
            }
            res["ok"] = Value::make_bool(true);
            res["via"] = Value::make_str(last_via);
            res["latencyMs"] = Value::make_int(last_ms);
            res["code"] = Value::make_int(0);
            res["error"] = Value::make_str("");
            return res;
        } else if (st == WsRecvStatus::Closed) {
            last_code = static_cast<int>(fr.close_code);
            std::string reason = fr.payload.size() > 2 ? fr.payload.substr(2) : rerr;
            last_err = reason.empty() ? ("WebSocket closed (" + std::to_string(last_code) + ")") : reason;
            std::string low = last_err;
            for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            bool geo = (last_code == 1007) ||
                       (low.find("location") != std::string::npos) ||
                       (low.find("country") != std::string::npos) ||
                       (low.find("region") != std::string::npos);
            if (!geo) {
                break;
            }
        } else {
            last_code = 0;
            last_err = rerr.empty() ? "Timeout waiting for Gemini setupComplete" : rerr;
        }
    }

    res["ok"] = Value::make_bool(false);
    res["via"] = Value::make_str(last_via);
    res["latencyMs"] = Value::make_int(last_ms);
    res["code"] = Value::make_int(last_code);
    res["error"] = Value::make_str(last_err);
    return res;
}

ApkInstallOutcome install_apk_file(const std::string& apk_path, const std::string& expected_pkg, int timeout_sec) {
    struct stat st {};
    if (stat(apk_path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 256) {
        return {false, false, "APK file not found or invalid"};
    }
    const int eff_timeout = std::clamp(timeout_sec, 30, 300);
    const std::string size_str = std::to_string(static_cast<long long>(st.st_size));

    auto run_stream_attempt = [&](const std::vector<std::string>& args) -> ShellResult {
        const int fd = open(apk_path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            return {-1, false, std::string("open() failed: ") + strerror(errno)};
        }
        ShellResult res = run_argv_with_timeout(args, eff_timeout, 8192, fd);
        ::close(fd);
        return res;
    };

    auto is_permanent_error = [](const std::string& out) -> bool {
        return out.find("INSTALL_FAILED_UPDATE_INCOMPATIBLE") != std::string::npos ||
               out.find("INSTALL_PARSE_FAILED_INCONSISTENT_CERTIFICATES") != std::string::npos ||
               out.find("signatures do not match") != std::string::npos ||
               out.find("INSTALL_FAILED_VERSION_DOWNGRADE") != std::string::npos ||
               out.find("INSTALL_FAILED_INSUFFICIENT_STORAGE") != std::string::npos ||
               out.find("INSTALL_FAILED_OLDER_SDK") != std::string::npos ||
               out.find("INSTALL_FAILED_INVALID_APK") != std::string::npos ||
               out.find("INSTALL_FAILED_NO_MATCHING_ABIS") != std::string::npos;
    };

    // 1. Stream APK over stdin with explicit -S <bytes> and --user 0 so system_server never
    //    needs direct SELinux/sdcardfs access to /storage/emulated/0/Download or app private files.
    ShellResult sr = run_stream_attempt(
        {"/system/bin/pm", "install", "--user", "0", "-r", "-g", "-d", "-S", size_str});

    auto has_success = [](const ShellResult& r) -> bool {
        return r.output.find("Success") != std::string::npos;
    };

    if (!sr.timed_out && !has_success(sr) && !is_permanent_error(sr.output)) {
        if (sr.output.find("Unknown option -S") == std::string::npos &&
            sr.output.find("Invalid size") == std::string::npos) {
            // Some APKs fail permission auto-grant (-g); retry without -g
            ShellResult r2 = run_stream_attempt(
                {"/system/bin/pm", "install", "--user", "0", "-r", "-d", "-S", size_str});
            if (has_success(r2) || r2.timed_out || is_permanent_error(r2.output)) {
                sr = std::move(r2);
            }
        }
        if (!sr.timed_out && !has_success(sr) && !is_permanent_error(sr.output)) {
            // Fallback to direct path mode if -S streaming is unsupported on an older ROM
            ShellResult r3 = run_argv_with_timeout(
                {"/system/bin/pm", "install", "--user", "0", "-r", "-g", "-d", apk_path}, eff_timeout);
            if (!r3.timed_out && !has_success(r3) && !is_permanent_error(r3.output)) {
                ShellResult r4 = run_argv_with_timeout(
                    {"/system/bin/pm", "install", "--user", "0", "-r", "-d", apk_path}, eff_timeout);
                if (has_success(r4) || r4.timed_out || !r4.output.empty()) {
                    r3 = std::move(r4);
                }
            }
            if (has_success(r3) || r3.timed_out || !r3.output.empty()) {
                sr = std::move(r3);
            }
        }
    }

    if (sr.timed_out || !has_success(sr)) {
        return {false, sr.timed_out, sr.output};
    }

    // 2. Verify the package is actually registered for user 0 (recovering via install-existing if needed)
    if (!expected_pkg.empty()) {
        ShellResult pcheck = run_argv_with_timeout(
            {"/system/bin/pm", "path", "--user", "0", expected_pkg}, 8);
        if (pcheck.exit_code != 0 || pcheck.output.find("package:") == std::string::npos) {
            ShellResult existing = run_argv_with_timeout(
                {"/system/bin/cmd", "package", "install-existing", "--user", "0", expected_pkg}, 12);
            pcheck = run_argv_with_timeout(
                {"/system/bin/pm", "path", "--user", "0", expected_pkg}, 8);
            if (pcheck.exit_code != 0 || pcheck.output.find("package:") == std::string::npos) {
                std::string diag = "pm install returned Success, but package is missing for user 0";
                if (!existing.output.empty()) diag += "\n" + trim_ws_copy(existing.output);
                if (!sr.output.empty()) diag += "\n" + trim_ws_copy(sr.output);
                return {false, false, diag};
            }
        }
        grant_post_install_app_permissions(expected_pkg, false);
    }

    return {true, false, sr.output};
}

bool ensure_openstation_ime_active(bool force_select, int wait_reg_sec) {
    ShellResult pcheck = run_argv_with_timeout(
        {"/system/bin/pm", "path", "--user", "0", kOpenStationImePkg}, 5);
    if (pcheck.exit_code != 0 || pcheck.output.find("package:") == std::string::npos) {
        if (file_exists_plain("/system/app/OpenStationIME/OpenStationIME.apk")) {
            run_argv_with_timeout(
                {"/system/bin/cmd", "package", "install-existing", "--user", "0", kOpenStationImePkg}, 10);
            pcheck = run_argv_with_timeout(
                {"/system/bin/pm", "path", "--user", "0", kOpenStationImePkg}, 5);
            if (pcheck.exit_code != 0 || pcheck.output.find("package:") == std::string::npos) {
                run_argv_with_timeout(
                    {"/system/bin/pm", "install", "--user", "0", "-r", "-g", "-d",
                     "/system/app/OpenStationIME/OpenStationIME.apk"}, 60);
            }
        }
    }

    const int max_polls = std::max(1, wait_reg_sec * 2);
    std::string all_imes;
    for (int i = 0; i < max_polls && !g_stop.load(); ++i) {
        ShellResult all_res = run_argv_with_timeout({"/system/bin/ime", "list", "-a", "-s"}, 5);
        all_imes = all_res.output;
        if (ime_list_contains(all_imes, kOpenStationImeId)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }

    if (!ime_list_contains(all_imes, kOpenStationImeId)) {
        LOGW("IME", "OpenStationIME (%s) is not registered in Android InputMethodManager", kOpenStationImeId);
        return false;
    }

    run_argv_with_timeout({"/system/bin/ime", "enable", kOpenStationImeId}, 5);

    ShellResult cur_res = run_argv_with_timeout(
        {"/system/bin/settings", "get", "secure", "default_input_method"}, 5);
    const std::string cur_ime = trim_ws_copy(cur_res.output);
    if (force_select || should_select_openstation_ime(cur_ime, all_imes)) {
        ShellResult set_res = run_argv_with_timeout({"/system/bin/ime", "set", kOpenStationImeId}, 5);
        LOGI("IME", "Selected OpenStationIME (%s -> %s)", kOpenStationImeId, trim_ws_copy(set_res.output).c_str());
    }

    ShellResult hard_res = run_argv_with_timeout(
        {"/system/bin/settings", "get", "secure", "show_ime_with_hard_keyboard"}, 4);
    if (trim_ws_copy(hard_res.output) != "1") {
        run_argv_with_timeout(
            {"/system/bin/settings", "put", "secure", "show_ime_with_hard_keyboard", "1"}, 4);
        LOGI("IME", "Enabled show_ime_with_hard_keyboard=1 so virtual keyboard stays visible with remotes");
    }
    return true;
}

void reconcile_yaos_keyboard() {
    const auto selected = run_argv_with_timeout(
        {"/system/bin/settings", "get", "secure", "default_input_method"}, 4);
    if (selected.exit_code != 0 || !is_yaos_keyboard(trim_ws_copy(selected.output))) return;
    const auto enabled = run_argv_with_timeout(
        {"/system/bin/settings", "get", "secure", "enabled_input_methods"}, 4);
    if (enabled.exit_code != 0 || !restore_ime_after_cloud_sync(selected.output, enabled.output)) return;
    const auto result = run_argv_with_timeout({"/system/bin/ime", "set", kOpenStationImeId}, 5);
    LOGI("IME", "Reselect after YaOS sync (rc=%d)", result.exit_code);
}

bool ensure_openstation_voice_recognizer_active() {
    static constexpr const char kOpenStationRecognizer[] =
        "com.openstation.launcher/.OpenStationRecognitionService";
    ShellResult cur_res = run_argv_with_timeout(
        {"/system/bin/settings", "get", "secure", "voice_recognition_service"}, 4);
    if (cur_res.exit_code != 0) return false;
    const std::string cur = trim_ws_copy(cur_res.output);
    // PlatformServices immediately restores its recognizer on YaOS. Keep
    // existing providers, including explicit third-party selections, intact.
    if (!cur.empty() && cur != "null") return true;
    ShellResult put_res = run_argv_with_timeout(
        {"/system/bin/settings", "put", "secure", "voice_recognition_service", kOpenStationRecognizer}, 4);
    const bool ok = (put_res.exit_code == 0);
    if (ok) {
        LOGI("Speech", "Set default voice_recognition_service -> %s", kOpenStationRecognizer);
    }
    return ok;
}

json::Value get_openstation_ime_status_json() {
    using json::Value;
    Value out = Value::make_obj();
    ShellResult pcheck = run_argv_with_timeout(
        {"/system/bin/pm", "path", "--user", "0", kOpenStationImePkg}, 5);
    const bool installed = (pcheck.exit_code == 0 && pcheck.output.find("package:") != std::string::npos);
    ShellResult all_res = run_argv_with_timeout({"/system/bin/ime", "list", "-a", "-s"}, 5);
    ShellResult en_res = run_argv_with_timeout({"/system/bin/ime", "list", "-s"}, 5);
    ShellResult def_res = run_argv_with_timeout(
        {"/system/bin/settings", "get", "secure", "default_input_method"}, 4);
    ShellResult hard_res = run_argv_with_timeout(
        {"/system/bin/settings", "get", "secure", "show_ime_with_hard_keyboard"}, 4);
    const std::string def_ime = trim_ws_copy(def_res.output);
    const bool registered = ime_list_contains(all_res.output, kOpenStationImeId);
    const bool enabled = ime_list_contains(en_res.output, kOpenStationImeId);
    const bool selected = (def_ime == kOpenStationImeId);
    out["imeId"] = Value::make_str(kOpenStationImeId);
    out["installed"] = Value::make_bool(installed && registered);
    out["enabled"] = Value::make_bool(enabled);
    out["selected"] = Value::make_bool(selected);
    out["defaultIme"] = Value::make_str(def_ime);
    out["showWithHardKeyboard"] = Value::make_bool(trim_ws_copy(hard_res.output) == "1");
    return out;
}

void grant_all_requested_app_permissions(const std::string& pkg_name) {
    if (!is_safe_shell_token(pkg_name)) return;
    const ShellResult dump = run_argv_with_timeout({"/system/bin/dumpsys", "package", pkg_name}, 15, 512 * 1024);
    if (dump.output.find("requested permissions:") == std::string::npos) {
        LOGW("Apps", "Permission auto-grant skipped for %s: package not found in dumpsys", pkg_name.c_str());
        return;
    }
    const std::string script = build_grant_all_permissions_script(pkg_name, dump.output);
    if (script.empty()) return;
    const ShellResult r = run_shell_with_timeout(script, 90, 1024);
    const size_t n_perms = parse_requested_permissions(dump.output).size();
    LOGI("Apps", "Auto-granted permissions for %s (%zu requested, rc=%d%s)", pkg_name.c_str(), n_perms,
         r.exit_code, r.output.find("GRANT_DONE") != std::string::npos ? "" : ", incomplete");
}

void grant_post_install_app_permissions(const std::string& pkg_name, bool launch_home_if_launcher) {
    if (pkg_name.empty()) return;
    if (pkg_name == kOpenStationImePkg) {
        ensure_openstation_ime_active(true, 10);
        return;
    }
    if (pkg_name == "com.openstation.launcher") {
        static constexpr const char* kLauncherPerms[] = {
            "android.permission.RECORD_AUDIO",
            "android.permission.ACCESS_FINE_LOCATION",
            "android.permission.ACCESS_COARSE_LOCATION",
            "android.permission.READ_EXTERNAL_STORAGE",
            "android.permission.WRITE_EXTERNAL_STORAGE"
        };
        static constexpr const char* kLauncherOps[] = {
            "RECORD_AUDIO",
            "FINE_LOCATION",
            "COARSE_LOCATION",
            "READ_EXTERNAL_STORAGE",
            "WRITE_EXTERNAL_STORAGE",
            "REQUEST_INSTALL_PACKAGES",
            "SYSTEM_ALERT_WINDOW"
        };
        for (const char* perm : kLauncherPerms) {
            run_argv_with_timeout({"/system/bin/pm", "grant", "--user", "0", pkg_name, perm}, 5);
        }
        for (const char* op : kLauncherOps) {
            if (std::strcmp(op,"SYSTEM_ALERT_WINDOW") == 0 &&
                file_exists_plain("/data/local/openstation/.restore_classic_overlay")) continue;
            run_argv_with_timeout({"/system/bin/appops", "set", pkg_name, op, "allow"}, 5);
        }
        ShellResult inm = run_argv_with_timeout({"/system/bin/settings", "get", "secure", "install_non_market_apps"}, 4);
        if (trim_ws_copy(inm.output) != "1") {
            run_argv_with_timeout({"/system/bin/settings", "put", "secure", "install_non_market_apps", "1"}, 4);
            run_argv_with_timeout({"/system/bin/settings", "put", "global", "install_non_market_apps", "1"}, 4);
        }
        ShellResult loc = run_argv_with_timeout({"/system/bin/settings", "get", "secure", "location_mode"}, 4);
        const std::string cur_loc = trim_ws_copy(loc.output);
        if (cur_loc.empty() || cur_loc == "0" || cur_loc == "null") {
            run_argv_with_timeout({"/system/bin/settings", "put", "secure", "location_mode", "3"}, 4);
            LOGI("BLE", "Enabled secure location_mode=3 for Android BLE remote scanning");
        }
        const bool use_new = tv_home::is_new() && tv_home::resolves(true, true);
        tv_home::set_default(use_new);
        if (launch_home_if_launcher) tv_home::display(use_new);
        return;
    }
    if (pkg_name == "cf.playhi.freezeyou") {
        static constexpr const char* kFreezePerms[] = {
            "android.permission.READ_EXTERNAL_STORAGE",
            "android.permission.WRITE_EXTERNAL_STORAGE"
        };
        static constexpr const char* kFreezeOps[] = {
            "READ_EXTERNAL_STORAGE",
            "WRITE_EXTERNAL_STORAGE",
            "REQUEST_INSTALL_PACKAGES",
            "SYSTEM_ALERT_WINDOW",
            "GET_USAGE_STATS",
            "RUN_IN_BACKGROUND"
        };
        for (const char* perm : kFreezePerms) {
            run_argv_with_timeout({"/system/bin/pm", "grant", "--user", "0", pkg_name, perm}, 5);
        }
        for (const char* op : kFreezeOps) {
            run_argv_with_timeout({"/system/bin/appops", "set", pkg_name, op, "allow"}, 5);
        }
        run_argv_with_timeout({"/system/bin/dumpsys", "deviceidle", "whitelist", "+cf.playhi.freezeyou"}, 6);
        run_argv_with_timeout(
            {"/system/bin/cmd", "notification", "allow_listener",
             "cf.playhi.freezeyou/cf.playhi.freezeyou.MyNotificationListenerService"}, 6);
        ShellResult dp = run_argv_with_timeout({"/system/bin/dumpsys", "device_policy"}, 6);
        const bool already_owner = dp.exit_code == 0 &&
                                   dp.output.find("cf.playhi.freezeyou") != std::string::npos &&
                                   dp.output.find("Device Owner:") != std::string::npos;
        if (already_owner) {
            LOGI("Apps", "Granted FreezeYou permissions (Device Owner already active)");
        } else {
            run_argv_with_timeout(
                {"/system/bin/dpm", "set-active-admin", "--user", "0", "cf.playhi.freezeyou/.DeviceAdminReceiver"}, 8);
            ShellResult dpm_res = run_argv_with_timeout(
                {"/system/bin/dpm", "set-device-owner", "--user", "0", "cf.playhi.freezeyou/.DeviceAdminReceiver"}, 10);
            LOGI("Apps", "Granted FreezeYou permissions + admin/device-owner: %s", trim_ws_copy(dpm_res.output).c_str());
        }
    }
}

namespace {

bool run_binary_capture(const std::vector<std::string>& args, int timeout_sec, size_t max_bytes,
                        std::vector<uint8_t>& out_bytes, std::string& out_err) {
    out_bytes.clear();
    out_err.clear();
    if (args.empty()) {
        out_err = "empty argv";
        return false;
    }
    int pipefd[2] = {-1, -1};
    if (pipe2(pipefd, O_CLOEXEC) != 0) {
        out_err = std::string("pipe2 failed: ") + strerror(errno);
        return false;
    }
    std::vector<char*> c_args;
    c_args.reserve(args.size() + 1);
    for (const auto& s : args) c_args.push_back(const_cast<char*>(s.c_str()));
    c_args.push_back(nullptr);
    pid_t pid = fork();
    if (pid < 0) {
        out_err = std::string("fork failed: ") + strerror(errno);
        ::close(pipefd[0]);
        ::close(pipefd[1]);
        return false;
    }
    if (pid == 0) {
        setpgid(0, 0);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) ::close(devnull);
        }
        dup2(pipefd[1], STDOUT_FILENO);
        ::close(pipefd[0]);
        ::close(pipefd[1]);
        for (int fd = 3; fd < 1024; ++fd) ::close(fd);
        execvp(c_args[0], c_args.data());
        _exit(127);
    }
    ::close(pipefd[1]);
    int fl = fcntl(pipefd[0], F_GETFL, 0);
    if (fl >= 0) fcntl(pipefd[0], F_SETFL, fl | O_NONBLOCK);

    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(std::clamp(timeout_sec, 1, 15));
    uint8_t buf[16384];
    bool timed_out = false;
    bool hit_limit = false;
    while (!g_stop.load()) {
        auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now()).count();
        if (left <= 0) {
            timed_out = true;
            break;
        }
        struct pollfd pfd { pipefd[0], POLLIN, 0 };
        int pr = poll(&pfd, 1, static_cast<int>(std::min<int64_t>(left, 150)));
        if (pr > 0) {
            ssize_t n = read(pipefd[0], buf, sizeof(buf));
            if (n > 0) {
                size_t room = max_bytes > out_bytes.size() ? max_bytes - out_bytes.size() : 0;
                size_t take = std::min(static_cast<size_t>(n), room);
                if (take > 0) out_bytes.insert(out_bytes.end(), buf, buf + take);
                if (out_bytes.size() >= max_bytes) {
                    hit_limit = true;
                    break;
                }
                continue;
            }
            if (n == 0) break;
            if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) break;
        } else if (pr < 0 && errno != EINTR) {
            break;
        }
    }
    ::close(pipefd[0]);
    int st = 0;
    const int wait_flags = (timed_out || hit_limit || g_stop.load()) ? WNOHANG : 0;
    pid_t wp = -1;
    do {
        wp = waitpid(pid, &st, wait_flags);
    } while (wp < 0 && errno == EINTR);
    if (wp == 0) {
        kill(-pid, SIGKILL);
        kill(pid, SIGKILL);
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        if (!hit_limit) timed_out = true;
    }
    if (timed_out) {
        out_err = "screencap timed out";
        return false;
    }
    if (wp > 0 && WIFEXITED(st) && WEXITSTATUS(st) != 0) {
        out_err = "screencap failed (exit " + std::to_string(WEXITSTATUS(st)) + ")";
        return false;
    }
    return !out_bytes.empty();
}

std::string extract_focused_window_token(const std::string& win_dump) {
    size_t pos = win_dump.find("mCurrentFocus=");
    if (pos == std::string::npos) pos = win_dump.find("mFocusedApp=");
    if (pos == std::string::npos) return "";
    size_t lb = win_dump.find('{', pos);
    size_t rb = (lb != std::string::npos) ? win_dump.find('}', lb) : std::string::npos;
    if (lb == std::string::npos || rb == std::string::npos) return "";
    std::string inside = trim_ws_copy(win_dump.substr(lb + 1, rb - lb - 1));
    size_t sp = inside.rfind(' ');
    if (sp != std::string::npos) inside = trim_ws_copy(inside.substr(sp + 1));
    return inside;
}

std::string extract_media_session_summary(const std::string& ms_dump) {
    struct Sess {
        std::string pkg;
        std::string state;
        std::string desc;
        int score = 0;
    };
    std::vector<Sess> active;
    std::istringstream iss(ms_dump);
    std::string line;
    std::string cur_pkg;
    std::string cur_state;
    std::string cur_desc;
    bool in_active = false;
    auto flush = [&]() {
        if (!in_active || cur_pkg.empty()) return;
        int sc = 1;
        if (cur_state == "3" || cur_state == "6") sc = 100; // PLAYING / BUFFERING
        else if (cur_state == "2") sc = 40;                 // PAUSED
        else if (!cur_state.empty() && cur_state != "0" && cur_state != "1") sc = 20;
        if (cur_pkg == "com.android.bluetooth" && cur_state.empty()) sc = 0;
        if (!cur_desc.empty() && cur_desc != "null" && cur_desc != "null, null, null") sc += 5;
        active.push_back(Sess{cur_pkg, cur_state, cur_desc, sc});
    };
    while (std::getline(iss, line)) {
        std::string tr = trim_ws_copy(line);
        if (tr.find("Sessions Stack") != std::string::npos) continue;
        if (tr.find("package=") != std::string::npos && tr.find("state=") == std::string::npos) {
            flush();
            cur_pkg.clear(); cur_state.clear(); cur_desc.clear();
            in_active = false;
            size_t p = tr.find("package=");
            size_t e = tr.find(' ', p);
            cur_pkg = (e == std::string::npos) ? tr.substr(p + 8) : tr.substr(p + 8, e - p - 8);
        } else if (tr.find("active=true") != std::string::npos) {
            in_active = true;
        } else if (in_active && tr.find("state=PlaybackState") != std::string::npos) {
            size_t sp = tr.find("state=");
            size_t lb = tr.find("state=", sp + 6);
            if (lb != std::string::npos) {
                size_t comma = tr.find(',', lb);
                cur_state = tr.substr(lb + 6, comma == std::string::npos ? std::string::npos : comma - lb - 6);
            }
        } else if (in_active && tr.find("description=") != std::string::npos) {
            size_t dp = tr.find("description=");
            cur_desc = trim_ws_copy(tr.substr(dp + 12));
        }
    }
    flush();
    if (active.empty()) return "";
    const auto best = std::max_element(active.begin(), active.end(),
                                       [](const Sess& a, const Sess& b) { return a.score < b.score; });
    if (best->score == 0 && active.size() > 1) return "";
    std::string active_line = best->pkg;
    if (!best->state.empty()) active_line += " [" + best->state + "]";
    if (!best->desc.empty() && best->desc != "null" && best->desc != "null, null, null") {
        active_line += ": " + best->desc;
    }
    return active_line;
}

} // namespace

std::string get_tv_media_summary() {
    ShellResult ms = run_argv_with_timeout({"/system/bin/dumpsys", "media_session"}, 2, 16384);
    return ms.exit_code == 0 ? extract_media_session_summary(ms.output) : "";
}

std::string get_tv_foreground_summary() {
    ShellResult sr = run_shell_with_timeout(
        "dumpsys window windows 2>/dev/null | grep -E 'mCurrentFocus|mFocusedApp' | head -n 2", 2, 2048);
    std::string tok = extract_focused_window_token(sr.output);
    return tok;
}

TvScreenCapture capture_tv_screen_for_assistant(int max_width) {
    TvScreenCapture cap;
    max_width = std::clamp(max_width, 320, 960);

    ShellResult pwr = run_shell_with_timeout(
        "dumpsys power 2>/dev/null | grep -E 'mWakefulness=|Display Power:' | head -n 2; "
        "echo '---WIN---'; "
        "dumpsys window windows 2>/dev/null | grep -E 'mCurrentFocus|mFocusedApp' | head -n 2",
        3, 4096);
    cap.awake = (pwr.output.find("Asleep") == std::string::npos &&
                 pwr.output.find("state=OFF") == std::string::npos);
    cap.focused_window = extract_focused_window_token(pwr.output);
    if (!cap.focused_window.empty()) {
        size_t slash = cap.focused_window.find('/');
        cap.foreground_app = (slash == std::string::npos)
                                 ? cap.focused_window
                                 : cap.focused_window.substr(0, slash);
    }

    cap.media_summary = get_tv_media_summary();

    std::vector<uint8_t> raw;
    std::string bin_err;
    // 4K RGBA8888 screencap is ~31.6 MiB (4096x4096x4 = 64 MiB); allow 68 MiB so 4K TVs never truncate.
    if (!run_binary_capture({"/system/bin/screencap"}, 5, 68u * 1024u * 1024u, raw, bin_err)) {
        cap.error = bin_err.empty() ? "Не удалось снять скриншот экрана" : bin_err;
        return cap;
    }
    if (raw.size() < 16) {
        cap.error = "Скриншот вернул пустой буфер";
        return cap;
    }
    auto rd32 = [&](size_t off) -> uint32_t {
        return static_cast<uint32_t>(raw[off]) |
               (static_cast<uint32_t>(raw[off + 1]) << 8) |
               (static_cast<uint32_t>(raw[off + 2]) << 16) |
               (static_cast<uint32_t>(raw[off + 3]) << 24);
    };
    const uint32_t sw = rd32(0);
    const uint32_t sh = rd32(4);
    const uint32_t fmt = rd32(8);
    if (sw == 0 || sw > 4096 || sh == 0 || sh > 4096 || fmt != 1) {
        cap.error = "Неподдерживаемый формат screencap (" + std::to_string(sw) + "x" + std::to_string(sh) +
                    ", fmt=" + std::to_string(fmt) + ")";
        return cap;
    }
    const size_t px_bytes = static_cast<size_t>(sw) * static_cast<size_t>(sh) * 4u;
    size_t px_off = 0;
    if (raw.size() >= 16u + px_bytes) px_off = 16u;
    else if (raw.size() >= 12u + px_bytes) px_off = 12u;
    else {
        cap.error = "Неполный буфер пикселей screencap";
        return cap;
    }

    int dw = static_cast<int>(sw);
    int dh = static_cast<int>(sh);
    if (dw > max_width) {
        dh = std::max(16, (dh * max_width) / dw);
        dw = max_width;
    }
    dw = std::max(16, (dw / 8) * 8);
    dh = std::max(16, (dh / 8) * 8);

    std::vector<uint8_t> rgb;
    if (!downsample_rgba_to_rgb(raw.data() + px_off, static_cast<int>(sw), static_cast<int>(sh), dw, dh, rgb)) {
        cap.error = "Ошибка масштабирования скриншота";
        return cap;
    }
    std::vector<uint8_t> jpeg;
    if (!encode_rgb_jpeg(rgb.data(), dw, dh, 76, jpeg)) {
        cap.error = "Ошибка кодирования JPEG";
        return cap;
    }
    cap.width = dw;
    cap.height = dh;
    cap.jpeg_bytes = jpeg.size();
    cap.jpeg_base64 = b64::encode(jpeg.data(), jpeg.size());
    cap.ok = !cap.jpeg_base64.empty();
    return cap;
}

bool gemini_transcribe_16k_pcm(const std::vector<int16_t>& pcm,
                               const std::string& api_key,
                               const std::string& proxy_host,
                               std::string& out_text,
                               std::string& out_err) {
    out_text.clear();
    out_err.clear();
    std::string key = trim_ws_copy(api_key);
    if (key.empty()) {
        out_err = "Укажите Gemini API Key для голосовой диктовки";
        return false;
    }
    if (pcm.empty()) {
        return true;
    }

    // Limit to 20s and encode 16kHz mono PCM as standard 44-byte WAV container.
    const size_t n = std::min(pcm.size(), static_cast<size_t>(16000u * 20u));
    const uint32_t data_bytes = static_cast<uint32_t>(n * 2u);
    const uint32_t riff_size = 36u + data_bytes;
    std::vector<uint8_t> wav(44u + data_bytes);
    auto wr32 = [&](size_t off, uint32_t v) {
        wav[off] = static_cast<uint8_t>(v & 0xFF);
        wav[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
        wav[off + 2] = static_cast<uint8_t>((v >> 16) & 0xFF);
        wav[off + 3] = static_cast<uint8_t>((v >> 24) & 0xFF);
    };
    auto wr16 = [&](size_t off, uint16_t v) {
        wav[off] = static_cast<uint8_t>(v & 0xFF);
        wav[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    };
    std::memcpy(wav.data(), "RIFF", 4);
    wr32(4, riff_size);
    std::memcpy(wav.data() + 8, "WAVEfmt ", 8);
    wr32(16, 16);
    wr16(20, 1);      // PCM
    wr16(22, 1);      // Mono
    wr32(24, 16000);  // SampleRate
    wr32(28, 32000);  // ByteRate
    wr16(32, 2);      // BlockAlign
    wr16(34, 16);     // BitsPerSample
    std::memcpy(wav.data() + 36, "data", 4);
    wr32(40, data_bytes);
    std::memcpy(wav.data() + 44, pcm.data(), data_bytes);

    using json::Value;
    Value body = Value::make_obj();
    Value contents = Value::make_arr();
    Value content = Value::make_obj();
    Value parts = Value::make_arr();
    {
        Value p1 = Value::make_obj();
        p1["text"] = Value::make_str(
            "Расшифруй аудио максимально точно дословно (на русском или английском, как произнесено). "
            "Верни ТОЛЬКО распознанный текст без кавычек, предисловий и пояснений. Если речи нет — пустую строку.");
        parts.push(std::move(p1));

        Value inl = Value::make_obj();
        inl["mimeType"] = Value::make_str("audio/wav");
        inl["data"] = Value::make_str(b64::encode(wav.data(), wav.size()));
        Value p2 = Value::make_obj();
        p2["inlineData"] = std::move(inl);
        parts.push(std::move(p2));
    }
    content["parts"] = std::move(parts);
    contents.push(std::move(content));
    body["contents"] = std::move(contents);
    Value gc = Value::make_obj();
    gc["temperature"] = Value::make_num(0.0);
    gc["maxOutputTokens"] = Value::make_int(256);
    body["generationConfig"] = std::move(gc);

    const std::string body_str = body.dump(-1);
    static const char* const kSttModels[] = {
        "gemini-3.6-flash",
        "gemini-2.5-flash",
        "gemini-2.0-flash",
        "gemini-3.5-flash-lite",
    };

    auto try_post = [&](const std::string& url, const std::string& conn_ip) -> HttpClientResponse {
        HttpClientRequest req;
        req.method = "POST";
        req.url = url;
        req.connect_host = conn_ip;
        req.headers["Content-Type"] = "application/json";
        req.body = body_str;
        req.timeout_ms = 9000;
        req.max_redirects = 0;
        req.max_body_bytes = 64 * 1024;
        return http_perform(req);
    };

    std::string chosen_ip;
    if (!proxy_host.empty() && is_proxy_route_preferred()) {
        chosen_ip = select_fast_proxy(proxy_host, "/data/local/openstation/cacert.pem", false);
    }
    HttpClientResponse resp;
    for (const char* model : kSttModels) {
        const std::string url = std::string("https://generativelanguage.googleapis.com/v1beta/models/") +
                                model + ":generateContent?key=" + key;
        resp = try_post(url, chosen_ip);
        if ((!resp.ok || resp.status_code == 400 || resp.status_code == 403) && !proxy_host.empty() && chosen_ip.empty()) {
            chosen_ip = select_fast_proxy(proxy_host, "/data/local/openstation/cacert.pem", true);
            if (!chosen_ip.empty()) resp = try_post(url, chosen_ip);
        }
        if (resp.ok && resp.status_code == 200) break;
        if (resp.status_code != 404 && resp.status_code != 429 && resp.status_code != 503) break;
    }

    if (!resp.ok || resp.status_code != 200) {
        out_err = resp.error.empty()
                      ? ("Ошибка Gemini STT (HTTP " + std::to_string(resp.status_code) + ")")
                      : resp.error;
        return false;
    }

    Value j;
    if (!json::Parser::parse(resp.body, j)) {
        out_err = "Некорректный ответ Gemini STT";
        return false;
    }
    if (const auto* cands = j.get("candidates"); cands && cands->is_arr() && !cands->arr_val.empty()) {
        const auto* content_v = cands->arr_val[0].get("content");
        const auto* parts_v = content_v ? content_v->get("parts") : nullptr;
        if (parts_v && parts_v->is_arr()) {
            for (const auto& pt : parts_v->arr_val) {
                if (const auto* t = pt.get("text"); t && t->is_str()) {
                    out_text += t->as_str();
                }
            }
        }
    }
    out_text = trim_ws_copy(out_text);
    return true;
}

} // namespace openstation
