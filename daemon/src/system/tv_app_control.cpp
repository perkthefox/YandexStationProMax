#include "system/tv_app_control.hpp"
#include "system/smarttube_grid.hpp"
#include "system/screen_elements.hpp"
#include "system/station_helpers.hpp"
#include "hw/uinput_keys.hpp"
#include <chrono>
#include <mutex>
#include <thread>

namespace openstation::tvapp {
using json::Value;
using namespace std::chrono_literals;

namespace {
std::string field(const Value& obj, const char* name) {
    auto* v = obj.get(name);
    return v ? v->as_str() : "";
}

constexpr char home[] = "com.perkthefox.station.home/com.openstation.launcher.StationHomeActivity";

constexpr char library[] = "com.perkthefox.station.home/com.openstation.launcher.StationLibraryActivity";

Screen home_screen(const std::string& dump) {
    constexpr char prefix[] = "STATION_HOME_JSON:";
    const auto tag = dump.find(prefix);
    if (tag == std::string::npos) return {};
    const auto start = tag + sizeof(prefix) - 1;
    const auto end = dump.find('\n',start);
    Value snapshot;
    Screen screen;
    screen.secret = true;
    if (dump.find(prefix,start) != std::string::npos ||
        !json::Parser::parse(dump.substr(start,end-start),snapshot)) return screen;
    screen.image_allowed = false;
    const auto* hidden = snapshot.get("private");
    const auto* rows = snapshot.get("items");
    const auto* widget = snapshot.get("widgetId");
    if (hidden && hidden->is_bool() && hidden->as_bool() && !rows && widget && widget->is_num() &&
        widget->as_i64() > 0 && widget->as_i64() == widget->as_double())
        screen.visible_widget_id = widget->as_i64();
    if (!hidden || !hidden->is_bool() || hidden->as_bool() ||
        !rows || !rows->is_arr() || rows->arr_val.size() > 30) return screen;
    const auto section=field(snapshot,"screen");
    if (section.size()<=40 && section.find_first_not_of("abcdefghijklmnopqrstuvwxyz_0123456789-")==section.npos)
        screen.section=section;
    if (const auto* rev=snapshot.get("revision");rev && rev->is_num()) screen.revision=rev->as_i64();
    if (const auto* allowed=snapshot.get("imageAllowed")) screen.image_allowed=allowed->is_bool() && allowed->as_bool();
    auto coordinate = [](const Value* n) {
        return n && n->is_num() && n->as_double() == n->as_int() && n->as_int() >= 0 &&
               n->as_int() < 8192 ? n->as_int() : -1;
    };
    std::vector<Item> items;
    for (const auto& row : rows->arr_val) {
        Item i;
        const auto* focused = row.get("focused");
        const auto* enabled = row.get("enabled");
        i.text = field(row,"label");
        i.x = coordinate(row.get("x"));
        i.y = coordinate(row.get("y"));
        if (i.x < 0 || i.y < 0 || !valid_text(i.text) || i.text.size() > 150 ||
            !focused || !focused->is_bool() || !enabled || !enabled->is_bool()) return screen;
        i.focused = focused->as_bool();
        i.enabled = enabled->as_bool();
        i.interactive = true;
        const auto role=field(row,"role");
        i.role=role=="app" || role=="widget" || role=="tab" || role=="menu" || role=="button" ? role : "button";
        if (auto* box=row.get("bounds")) {
            if (!box->is_arr() || box->arr_val.size()!=4) return screen;
            for (int k=0;k<4;k++) i.bounds[k]=coordinate(&box->arr_val[k]);
            const auto& b=i.bounds;
            if (b[0]<0 || b[1]<0 || i.x<b[0] || i.x>=b[2] || i.y<b[1] || i.y>=b[3]) return screen;
        }
        items.push_back(std::move(i));
    }
    screen.secret = false;
    screen.readable = true;
    screen.items = std::move(items);
    return screen;
}

struct Step {
    UinputKeys& remote;
    const std::atomic<bool>* abort;
    const std::string pkg;
    std::function<bool()> display_active;
    // Leave room for returning the tool response before the 20 s session deadline.
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + 17s;
    std::string inspected_window{};
    std::string target_window{};
    bool launch_timeout = false;
    bool cancelled() const {
        return g_stop.load() || (abort && abort->load()) || (display_active && !display_active()) ||
               std::chrono::steady_clock::now() >= deadline;
    }
    std::string window() const {
        if (cancelled()) return {};
        const auto token = get_tv_foreground_summary();
        if (cancelled() || token.rfind(pkg + "/",0) != 0 || sensitive_window(token) ||
            (!target_window.empty() && token != target_window)) return {};
        return token;
    }
    bool foreground() const { return !window().empty(); }
    bool unchanged() const { return !inspected_window.empty() && window() == inspected_window; }
    bool wait_focus() const {
        for (int i=0; i<10 && !cancelled(); ++i) {
            if (foreground()) return true;
            std::this_thread::sleep_for(180ms);
        }
        return false;
    }
    bool start(const std::string& action, const std::string& query = {}, const std::string& category = {}) {
        if (cancelled() || launch_timeout) return false;
        std::vector<std::string> argv{"/system/bin/am","start","-a",action,"-p",pkg};
        if (!category.empty()) argv.insert(argv.end(),{"-c",category});
        if (!query.empty()) argv.insert(argv.end(),{"--es","query",query});
        const auto r = run_argv_with_timeout(argv,2,2048);
        // A timed-out activity start can still complete on the Android side.
        // Do not race it with a second launch or a tap in the previous activity.
        launch_timeout = r.timed_out;
        return !launch_timeout && started(r.exit_code,r.output);
    }
    bool open() {
        return !launch_timeout && (foreground() ||
                start("android.intent.action.MAIN",{},"android.intent.category.LEANBACK_LAUNCHER") ||
                start("android.intent.action.MAIN",{},"android.intent.category.LAUNCHER")) && wait_focus();
    }
    Screen inspect() {
        inspected_window = window();
        if (inspected_window.empty()) return {};
        // The native TV home exposes only its visible shelf. Its custom views can
        // have a null Accessibility root even while the screen is active.
        if (inspected_window == home || inspected_window == library) {
            const auto r = run_argv_with_timeout({"/system/bin/dumpsys","activity",inspected_window,"--station-home-json"},
                                                 2,64*1024);
            if (!unchanged()) return {};
            if (!r.exit_code && !r.timed_out) {
                auto result = home_screen(r.output);
                if (result.secret || result.readable) return result;
            }
            // A missing projection must not fall through to a private view tree.
            Screen blocked;
            blocked.secret=true;
            return blocked;
        }
        if (smarttube_search(inspected_window)) {
            const auto r=run_argv_with_timeout({"/system/bin/dumpsys","activity",inspected_window},2,384*1024);
            if (!unchanged() || r.exit_code || r.timed_out) return {};
            return smarttube_row(r.output,inspected_window);
        }
        // Pipe the XML directly. Do not leave app data in a file on shared storage.
        for (bool compressed : {true,false}) {
            const auto remaining = std::chrono::duration_cast<std::chrono::seconds>(
                deadline - std::chrono::steady_clock::now()).count();
            if (remaining < 2 || cancelled()) return {};
            std::vector<std::string> argv{"/system/bin/uiautomator","dump"};
            if (compressed) argv.push_back("--compressed");
            argv.push_back("/proc/self/fd/1");
            const auto r = run_argv_with_timeout(argv,std::min(5,int(remaining)),384*1024);
            if (r.timed_out || !unchanged()) return {};
            if (compressed && r.output.find("null root node") != std::string::npos &&
                r.output.find("<hierarchy") == std::string::npos) continue;
            return r.exit_code ? Screen{} : read_screen(r.output,pkg);
        }
        return {};
    }
    bool confirm_native_target(const Screen& initial) {
        // Several pages, dialogs and asynchronous results share a single Activity.
        // Confirm the app-owned revision and controls immediately before dispatch.
        if (inspected_window!=home && inspected_window!=library) return true;
        const auto live = inspect();
        return same_screen(initial,live);
    }
    bool tap(const Item& item) const {
        if (!unchanged()) return false;
        const auto r = run_argv_with_timeout({"/system/bin/input","tap",
                        std::to_string(item.x),std::to_string(item.y)},2,512);
        return r.exit_code == 0 && !r.timed_out;
    }
    bool press(const std::string& key) const {
        return valid_key(key) && unchanged() && remote.send_android_action(key);
    }
    bool focus_item(const Screen& initial, const Item& target) {
        if (!pointable(target)) return false;
        Screen now = initial;
        std::vector<Item> visited;
        // Never activate a control to give it focus. Only move while the goal
        // is still in view and Android reports unambiguous progress.
        for (int n=0; n<=10 && !cancelled(); ++n) {
            if (now.section!=initial.section || now.secret || !now.readable) return false;
            const auto* focus=now.focused();
            const auto* goal=locate(now,target);
            if (!focus || !goal || focus->editor) return false;
            if (focus==goal) return true;
            if (n==10 || std::any_of(visited.begin(),visited.end(),[&](const auto& seen){
                return same_item(seen,*focus);
            })) return false;
            visited.push_back(*focus);
            auto key=direction_to(*focus,*goal);
            if (now.video_row) key=goal<focus?"left":"right";
            // HOME's tools are at the end of the widget strip in D-pad order.
            if (now.section=="home" && focus->role=="button" && goal->role=="widget") key="left";
            if (now.section=="home" && focus->role=="widget" && goal->role=="button") key="up";
            if (key.empty() || !press(key)) return false;
            std::this_thread::sleep_for(210ms);
            now=inspect();
        }
        return false;
    }
    bool select_video(const Screen& initial, const Item& target) {
        const auto* focus=initial.focused();
        if (!initial.video_row || !focus || target.video_token.empty()) return false;
        int offset=static_cast<int>(&target-focus);
        const auto& id=target.video_token;
        for (int i=0; i<std::abs(offset); ++i) {
            if (!press(offset<0?"left":"right")) return false;
            std::this_thread::sleep_for(160ms);
        }
        const auto now=inspect();
        const auto* current=now.focused();
        return now.video_row && current && current->video_token==id && press("center");
    }
    bool enter_query(const Item& editor, const std::string& query) const {
        if (!editor.accepts_query() || !editor.empty_query() || !is_udp_port_bound(8085) || !unchanged()) return false;
        dispatch_remote_text(query);
        return true;
    }
};

void describe(Value& result, const Screen& screen) {
    Value labels = Value::make_arr();
    Value selectable = Value::make_arr();
    Value actions = Value::make_arr();
    actions.push(Value::make_str("inspect"));
    actions.push(Value::make_str("key"));
    result["screenReadable"] = Value::make_bool(screen.readable);
    if (screen.video_row) result["relativeToVisibleRow"] = Value::make_bool(true);
    const auto* focus = screen.focused();
    for (const auto& i : screen.items) {
        const auto& text = i.display_label();
        if (&i == focus) {
            result["editable"] = Value::make_bool(i.accepts_query());
            result["protectedFocus"] = Value::make_bool(i.blocked());
            if (!i.editor && !i.blocked() && valid_text(text)) result["focused"] = Value::make_str(text);
            if (i.accepts_query() && i.empty_query()) actions.push(Value::make_str("type"));
        }
        if (!i.editor && !i.blocked() && i.enabled && labels.arr_val.size() < 36 && valid_text(text) && text.size() <= 150) {
            labels.push(Value::make_str(text));
            if ((i.x >= 0 || screen.video_row) && screen.unique(text) == &i) selectable.push(Value::make_str(text));
        }
    }
    if (!selectable.arr_val.empty()) actions.push(Value::make_str("select"));
    result["availableActions"] = std::move(actions);
    result["selectableLabels"] = std::move(selectable);
    result["visibleLabels"] = std::move(labels);
    if (!screen.readable) result["navigationOnly"] = Value::make_bool(true);
}
} // namespace

Value execute(const Value& args, const Value& apps, UinputKeys& remote, const std::atomic<bool>* abort,
              std::function<bool()> display_active) {
    // Don't interleave a second app call with a pending UI read or selection.
    std::unique_lock<std::mutex> lock(control_mu,std::try_to_lock);
    Value out = Value::make_obj();
    auto fail = [&](const char* reason) {
        out["ok"] = Value::make_bool(false);
        out["error"] = Value::make_str(reason);
        return out;
    };
    static Elements elements; // control_mu guards the last public layout
    auto private_screen = [&]() {
        elements.clear();
        out["userActionRequired"] = Value::make_bool(true);
        return fail("private screen, user action required");
    };
    if (!lock.owns_lock()) return fail("app control busy");
    const auto action = field(args,"action"), name = field(args,"app"), query = field(args,"query");
    const bool choose = action=="select" || action=="focus";
    const auto ref=field(args,"element");
    if (args.get("element") && (!choose || ref.empty() || ref.size()>40 || ref.find_first_not_of("e0123456789-")!=ref.npos))
        return fail("expected a visible element reference");
    const bool in_place = action == "inspect" || action == "key" || choose || action == "type";
    const bool current = current_target(name);
    if (!is_step(action) || (args.get("app") && !args.get("app")->is_str()) ||
        (current ? !in_place : !valid_text(name))) return fail("specify an installed app");
    if ((action == "type" || action == "search" || action == "play" || (choose && ref.empty())) &&
        !valid_text(query)) return fail("specify a short query or exact visible label");
    int best = 0;
    std::vector<std::string> matches;
    std::string pinned;
    std::string foreground;
    if (in_place) {
        if (g_stop || (abort && abort->load())) return fail("cancelled");
        pinned = get_tv_foreground_summary();
        const auto slash = pinned.find('/');
        if (slash == std::string::npos || !is_valid_package_name(pinned.substr(0,slash)))
            return fail("no current app");
        if (sensitive_window(pinned)) return private_screen();
        foreground = pinned.substr(0,slash);
    }
    if (current) {
        matches.push_back(foreground);
    } else {
        for (const auto& app : apps.arr_val) {
            const auto package = field(app,"package");
            if (!is_valid_package_name(package)) continue;
            const int score = rank(name,package,field(app,"label"));
            if (!score || score < best) continue;
            if (score > best) { matches.clear(); best = score; }
            if (std::find(matches.begin(),matches.end(),package) == matches.end()) matches.push_back(package);
        }
        // HOME activities need not be listed among their own launchable apps.
        if (matches.empty() && (foreground == "com.openstation.launcher" || foreground == "com.perkthefox.station.home") &&
            rank(name,foreground,{}) >= 2) matches.push_back(foreground);
    }
    if (matches.empty()) return fail("app not found, use list");
    if (matches.size() != 1) {
        Value candidates = Value::make_arr();
        for (const auto& p : matches) candidates.push(Value::make_str(p));
        out["candidates"] = std::move(candidates);
        return fail("ambiguous app, ask user to choose");
    }
    Step step{remote,abort,matches.front(),std::move(display_active)};
    step.target_window = pinned;
    const auto& pkg = step.pkg;
    out["package"] = Value::make_str(pkg);
    std::string label;
    for (const auto& app : apps.arr_val)
        if (field(app,"package") == pkg) { label = field(app,"label"); break; }
    out["appLabel"] = Value::make_str(display_name(pkg,label));
    if (step.cancelled()) return fail("cancelled");
    const auto title = action == "play" ? query : field(args,"title");
    Screen before;
    std::optional<Item> focus_target;
    std::string stage = "inspected";
    if (ref.empty()) elements.clear();
    bool check_playback = action == "inspect";
    if (action == "open") {
        if (!step.open()) return fail("app cannot be opened in foreground");
        stage = "app_opened";
    } else if (action == "play" || action == "search") {
        if (action == "play" && step.start("android.media.action.MEDIA_PLAY_FROM_SEARCH",query)) {
            stage = "play_requested";
            check_playback = true;
        } else if (step.start("android.intent.action.SEARCH",query) ||
                   step.start("android.intent.action.MEDIA_SEARCH",query)) {
            stage = "search_requested";
        } else {
            // Some Android TV apps expose only a Leanback launcher. Open the
            // app's own search control, never a global browser/search result.
            if (step.launch_timeout) return fail("launch timed out, inspect before retrying");
            if (!step.open()) return fail("app cannot be opened in foreground");
            const auto view = step.inspect();
            if (view.secret) return private_screen();
            const Item* button = view.unique("Поиск");
            if (!button) button = view.unique("Search");
            const auto* field = view.focused();
            if (view.has_query(query)) stage = "already_entered";
            else if (field && step.enter_query(*field, query)) stage = "text_sent";
            else if (button && step.tap(*button)) stage = "search_opened";
            else if (field && field->editor) stage = "field_focused";
            else stage = "app_opened";
        }
        if (!step.wait_focus()) return fail("target not in foreground");
    } else {
        if (!step.foreground()) return fail("target not in foreground");
        if (action == "key") {
            const auto key = field(args,"key");
            if (!valid_key(key)) return fail("invalid navigation key");
            before = step.inspect();
            const auto& view = before;
            if (view.secret) return private_screen();
            if (key != "back") {
                if (!view.readable && (key == "center" || key == "search"))
                    return fail("cannot verify current app screen");
                const auto* i = view.focused();
                if (key == "center" && i && i->blocked()) return private_screen();
                if (key == "center" && (!i || !i->enabled ||
                    (i->editor && !(i->accepts_query() && !i->empty_query() &&
                                    valid_text(query) && normalize(query) == normalize(i->text))) ||
                    (!i->editor && (!valid_text(query) || view.unique(query) != i)) ||
                    (i->text.empty() && i->description.empty())))
                    return fail("unsafe or unidentified selection");
                check_playback = key == "center" && i && !i->editor && i->playback_target(title);
            }
            if (key=="center" && !step.confirm_native_target(view)) {
                out["staleElement"]=Value::make_bool(true);
                return fail("screen changed before activation, inspect again");
            }
            if (!step.press(key)) return fail("key not sent");
            stage = "key_sent";
        } else if (action == "type" || choose) {
            before = step.inspect();
            const auto& view = before;
            if (view.secret) return private_screen();
            if (choose) {
                const auto* i = ref.empty() ? view.unique(query) : elements.resolve(ref,view,step.inspected_window);
                elements.clear();
                if (!i || (!ref.empty() && !query.empty() && query!=i->display_label())) {
                    if (!query.empty() && view.protected_label(query)) return private_screen();
                    if (!step.unchanged()) return fail("target changed or cancelled");
                    describe(out,view);
                    elements.publish(out,view,step.inspected_window);
                    if (!ref.empty()) {
                        out["staleElement"]=Value::make_bool(true);
                        return fail("element changed or expired, resolve again on the current screen");
                    }
                    return fail("label missing or ambiguous, inspect or ask for clarification");
                }
                if (i->focused && view.focused() != i) return fail("ambiguous app focus");
                if (action=="focus") {
                    focus_target=*i;
                    if (!step.focus_item(view,*i)) return fail("focus not verified, inspect current screen");
                    stage="focused";
                } else {
                    if (!step.confirm_native_target(view)) {
                        out["staleElement"]=Value::make_bool(true);
                        return fail("screen changed before activation, inspect again");
                    }
                    const bool sent = view.video_row ? step.select_video(view,*i) :
                        i->focused && !i->editor ? step.press("center") : step.tap(*i);
                    if (!sent) return fail("selection not sent");
                    stage = "selection_sent";
                    check_playback = !i->editor && i->playback_target(title);
                }
            } else {
                const auto* i = view.focused();
                if (!i || !i->accepts_query()) return fail("no focused search field");
                if (!i->empty_query() && normalize(i->text) == normalize(query)) stage = "already_entered";
                else if (!i->empty_query()) return fail("field already contains different text");
                else if (step.enter_query(*i,query)) stage = "text_sent";
                else return fail("cannot send text to station keyboard");
            }
        }
    }
    if (action != "inspect") {
        // A successful action may navigate within the same package. A fresh
        // snapshot still verifies its own exact foreground window.
        if (action!="focus") {
            step.target_window.clear();
            std::this_thread::sleep_for(450ms);
        }
        if (in_place && action!="focus") out["actionSent"]=Value::make_bool(true);
    }
    out["stage"] = Value::make_str(stage);
    // A media session can continue playing behind a search or navigation
    // screen. Only a direct playback intent can skip reading the screen.
    std::string media;
    bool verified = false;
    if (stage == "play_requested") {
        const auto window = step.window();
        if (window.empty()) return fail("target changed or cancelled");
        media = get_tv_media_summary();
        if (step.window() != window) return fail("target changed or cancelled");
        verified = playing(media,pkg,title);
    }
    if (!verified) {
        if ((action=="select" || action=="key") && !step.cancelled()) {
            const auto current_window=get_tv_foreground_summary();
            const auto slash=current_window.find('/');
            if (sensitive_window(current_window)) return private_screen();
            if (slash!=std::string::npos && current_window.substr(0,slash)!=pkg &&
                !step.cancelled() && std::any_of(apps.arr_val.begin(),apps.arr_val.end(),[&](const auto& app){
                    return field(app,"package")==current_window.substr(0,slash);
                })) {
                out["stage"]=Value::make_str("window_changed");
                out["foregroundApp"]=Value::make_str(current_window.substr(0,slash));
                out["observedChange"]=Value::make_bool(true);
                out["playbackVerified"]=Value::make_bool(false);
                out["ok"]=Value::make_bool(true);
                return out;
            }
        }
        auto screen = step.inspect();
        if (action == "inspect" && screen.visible_widget_id && step.unchanged())
            out["widgetId"] = Value::make_int(screen.visible_widget_id);
        if (screen.secret) return private_screen();
        // Only fill a verified search box in the requested app. Never type
        // twice if an intent populated the field or the IME is slow.
        if (stage == "search_opened" && std::chrono::steady_clock::now()+5s < step.deadline) {
            const auto* editor = screen.focused();
            if (editor && step.enter_query(*editor, query)) {
                stage = "text_sent";
                out["stage"] = Value::make_str(stage);
                std::this_thread::sleep_for(300ms);
                screen = step.inspect();
                if (screen.secret) return private_screen();
            }
        }
        media = get_tv_media_summary();
        if (!step.unchanged()) return fail("target changed or cancelled");
        out["focusedWindow"] = Value::make_str(step.inspected_window);
        verified = check_playback && playing(media,pkg,title);
        if (before.readable && screen.readable)
            out["observedChange"]=Value::make_bool(pinned!=step.inspected_window || !same_screen(before,screen));
        if (focus_target) {
            const auto* focused=screen.focused();
            const bool confirmed=focused && screen.section==before.section && focused==locate(screen,*focus_target);
            out["focusVerified"]=Value::make_bool(confirmed);
            if (!confirmed) return fail("focus changed, inspect again");
        }
        if (action == "play" || action == "search" || action == "type")
            out["textVerified"] = Value::make_bool(screen.has_query(query));
        if (action == "inspect" && args.get("image") && args.get("image")->as_bool() &&
            screen.image_allowed && !screen.items.empty() &&
            std::none_of(screen.items.begin(),screen.items.end(),[](const auto& item){return item.editor || item.blocked();})) {
            const auto cap = capture_tv_screen_for_assistant(640);
            if (!step.unchanged()) return fail("target changed or cancelled");
            if (cap.ok && cap.awake && cap.foreground_app == pkg && cap.focused_window == step.inspected_window) {
                const auto after=step.inspect();
                if (after.secret) return private_screen();
                if (!step.unchanged() || !same_screen(screen,after)) return fail("screen changed, inspect again");
                if (after.image_allowed) {
                    out["__liveImageB64"] = Value::make_str(cap.jpeg_base64);
                    out["__liveImageMime"] = Value::make_str("image/jpeg");
                }
            }
        }
        describe(out,screen);
        elements.publish(out,screen,step.inspected_window);
    }
    if (step.cancelled()) return fail("cancelled");
    if (media.rfind(pkg + " [",0) == 0 && media.size() < 400)
        out["media"] = Value::make_str(media);
    out["playbackVerified"] = Value::make_bool(verified);
    if ((action == "search" || action == "play") && (stage == "app_opened" || stage == "field_focused") &&
        !out.get("textVerified")->as_bool())
        return fail("search not submitted, inspect the app or select its search control");
    out["ok"] = Value::make_bool(true);
    return out;
}
} // namespace openstation::tvapp
