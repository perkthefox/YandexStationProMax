#pragma once
#include "system/station_helpers.hpp"
#include <mutex>

namespace openstation::tv_home {
inline constexpr char classic[] = "com.openstation.launcher/.MainActivity";
inline constexpr char modern[] = "com.perkthefox.station.home/com.openstation.launcher.StationHomeActivity";
inline constexpr char package[] = "com.perkthefox.station.home";
inline constexpr char marker[] = "/data/local/openstation/.station_home";
inline std::mutex switch_mu;

inline bool is_new() { return file_exists_plain(marker); }

inline bool resolves(bool use_new, bool installed = false) {
    std::vector<std::string> args = {"/system/bin/cmd", "package", "resolve-activity", "--brief",
        "-a", "android.intent.action.MAIN", "-c", "android.intent.category.HOME"};
    if (installed) {
        args.push_back("-p");
        args.push_back(use_new ? package : "com.openstation.launcher");
    }
    const auto r = run_argv_with_timeout(args, 3, 2048);
    const auto target = use_new ? modern : classic;
    const auto text = trim_ws_copy(r.output);
    return r.exit_code == 0 && !r.timed_out && text.substr(text.rfind('\n') + 1) == target;
}

inline bool set_default(bool use_new) {
    const auto target = use_new ? modern : classic;
    auto r = run_argv_with_timeout({"/system/bin/cmd", "package", "set-home-activity", target}, 5);
    if (r.exit_code != 0)
        r = run_argv_with_timeout({"/system/bin/pm", "set-home-activity", target}, 5);
    return r.exit_code == 0 && resolves(use_new);
}

inline bool open_section(const std::string& section) {
    if (!is_new() || (section != "market" && section != "radio" && section != "music" &&
                      section != "remote" && section != "widgets" && section != "home" && section != "settings")) return false;
    const auto r = run_argv_with_timeout({"/system/bin/am","start","-n",
        section == "widgets" ? modern : "com.perkthefox.station.home/com.openstation.launcher.StationLibraryActivity",
        "--es","section",section},5,1024);
    return !r.timed_out && r.exit_code == 0 && r.output.find("Error")==std::string::npos &&
        r.output.find("Exception")==std::string::npos;
}

inline bool display(bool use_new) {
    auto r = run_argv_with_timeout({"/system/bin/am", "start", "-a", "android.intent.action.MAIN",
        "-c", "android.intent.category.HOME", "-n", use_new ? modern : classic}, 5);
    return r.exit_code == 0 && r.output.find("Error") == std::string::npos;
}

inline bool select(bool use_new) {
    std::lock_guard<std::mutex> guard(switch_mu);
    if (!resolves(use_new, true)) return false;
    const bool previous = is_new() && resolves(true, true);
    if (set_default(use_new) && display(use_new) &&
        (use_new ? write_text_file_atomic(marker, "new\n") : (!is_new() || std::remove(marker) == 0)))
        return true;
    set_default(previous);
    display(previous);
    return false;
}
} // namespace openstation::tv_home
