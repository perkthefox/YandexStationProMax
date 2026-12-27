#include "system/tv_video.hpp"
#include "system/tv_app_control.hpp"
#include "system/station_helpers.hpp"
#include "net/http_client.hpp"
#include "net/web_tools.hpp"
#include "utils/logger.hpp"
#include <chrono>
#include <thread>

namespace openstation::tv_video {
using namespace std::chrono_literals;
namespace {
bool cancelled(const std::atomic<bool>* abort) {
    return g_stop.load() || (abort && abort->load());
}
std::string value(const Value& obj,const char* key) {
    const auto* v=obj.get(key);
    return v ? v->as_str() : "";
}
Value failure(const char* reason) {
    auto out=Value::make_obj();
    out["ok"]=Value::make_bool(false);
    out["error"]=Value::make_str(reason);
    return out;
}
std::string escaped(const std::string& text) {
    std::string encoded;
    for (char c : url_encode(text)) {
        if (c=='+') encoded+="%20";
        else encoded+=c;
    }
    return encoded;
}
std::string foreground() {
    const auto window=get_tv_foreground_summary();
    if (tvapp::sensitive_window(window)) return {};
    return window.substr(0,window.find('/'));
}
ExternalMediaSession media(const std::string& pkg) {
    const auto r=run_argv_with_timeout({"/system/bin/dumpsys","media_session"},2,192*1024);
    if (r.exit_code || r.timed_out) return {};
    ExternalMediaSession selected;
    for (const auto& m : parse_all_external_media_sessions(r.output)) {
        if (m.package!=pkg || !m.active) continue;
        if (!selected.package.empty()) return {}; // ambiguous controllers
        selected=m;
    }
    return selected;
}
// Some SmartTube builds omit the title in Android's playback state.
// Correlate only a new stream in this exact process with the current
// launch. The fixed pipe returns a single public video ID, never the full
// player log. No app-provided string or user input enters the shell.
std::string smarttube_stream(const std::string& pkg,int64_t started_ms) {
    if (!known(pkg) || !smart(pkg) || started_ms<=0) return {};
    const auto proc=run_argv_with_timeout({"/system/bin/pidof",pkg},1,32);
    const auto pid=trim_ws_copy(proc.output);
    if (proc.timed_out || proc.exit_code || pid.empty() || pid.size()>9 ||
        pid.find_first_not_of("0123456789")!=std::string::npos) return {};
    char start[40]{};
    std::snprintf(start,sizeof(start),"%lld.%03lld",(long long)started_ms/1000,(long long)started_ms%1000);
    const auto r=run_shell_with_timeout(
        "/system/bin/logcat -b main -d -v raw --pid="+pid+" -T "+start+
        " -e video_id: -s SabrStream:D | /system/bin/grep -E '^video_id: \"[A-Za-z0-9_-]{11}\"$' | /system/bin/tail -1",
        1,80);
    const auto line=trim_ws_copy(r.output);
    if (r.exit_code || r.timed_out || line.size()!=23 || line.rfind("video_id: \"",0)!=0 ||
        line.back()!='"' || !youtube::valid_video_id(line.substr(11,11))) return {};
    return line.substr(11,11);
}
int64_t playhead(const ExternalMediaSession& m) {
    struct timespec time{};
    const auto now=clock_gettime(CLOCK_BOOTTIME,&time)==0 ?
        static_cast<int64_t>(time.tv_sec)*1000LL + time.tv_nsec/1000000LL : 0;
    return extrapolate_external_media_position_ms(m,now);
}
void describe(Value& out,const ExternalMediaSession& m) {
    out["playing"]=Value::make_bool(m.playing);
    out["paused"]=Value::make_bool(m.paused);
    out["buffering"]=Value::make_bool(m.buffering);
    out["positionSeconds"]=Value::make_int(playhead(m)/1000);
    if (tvapp::valid_text(m.title)) out["currentTitle"]=Value::make_str(m.title);
}
} // namespace

Value launch(const std::string& raw, bool play, const std::string& app, const Value& apps,
             const std::atomic<bool>* abort, const std::function<void(bool)>& prepare_tv) {
    std::unique_lock<std::mutex> lock(tvapp::control_mu,std::try_to_lock);
    if (!lock) return failure("Управление телевизором уже занято.");
    if (cancelled(abort)) return failure("Запуск отменён.");
    const auto q=trim_ws_copy(raw);
    if (!q.empty() && (!tvapp::valid_text(q) || !utf8_is_valid(q)))
        return failure("Уточни короткое название видео.");
    const auto pkg=select(apps,app);
    if (pkg.empty()) return failure("На телевизоре не найден подходящий плеер YouTube.");
    auto out=Value::make_obj();
    out["package"]=Value::make_str(pkg);
    out["appLabel"]=Value::make_str(smart(pkg)?"SmartTube":"YouTube");
    out["action"]=Value::make_str(q.empty()?"open":play?"play":"search");
    Candidate match;
    const auto encoded=escaped(q);
    const char* source="none";
    const auto started_at=std::chrono::steady_clock::now();
    if (play && !q.empty()) {
        match.id=youtube::direct_video_id(q);
        if (!match.id.empty()) source="link";
        else if (youtube::looks_like_url(q)) return failure("Нужна однозначная ссылка на видео YouTube.");
        else {
            // SmartTube exports a metadata-only TV suggestion provider.
            // Query the installed client before attempting a web lookup.
            std::vector<Candidate> rows;
            if (pkg=="org.smarttube.stable" || pkg=="org.smarttube.beta") {
                const auto r=run_argv_with_timeout({"/system/bin/env","-u","LD_LIBRARY_PATH",
                    "ANDROID_DATA=/data","ANDROID_ROOT=/system","/system/bin/content","query","--uri",
                    "content://"+pkg+"/search/search_suggest_query/"+encoded},5,128*1024);
                if (!r.timed_out && r.exit_code==0) rows=suggestions(r.output);
            }
            if (cancelled(abort)) return failure("Поиск отменён.");
            if (!rows.empty()) {
                match=youtube::choose(q,rows);
                source="smarttube";
            } else {
                const auto web=resolve_youtube_video(q,abort);
                if (web.ok && youtube::valid_video_id(web.video_id)) match={web.video_id,web.title,{}};
                source="web";
            }
        }
    }
    const bool direct=play && !match.id.empty();
    std::vector<std::string> argv{"/system/bin/am","start","-a"};
    if (q.empty()) argv.insert(argv.end(),{"android.intent.action.MAIN","-c","android.intent.category.LEANBACK_LAUNCHER"});
    else if (direct) argv.insert(argv.end(),{"android.intent.action.VIEW","-d",
                                             "https://www.youtube.com/watch?v="+match.id});
    else if (smart(pkg)) argv.insert(argv.end(),{"android.intent.action.VIEW","-d","youtube://search?query="+encoded});
    else argv.insert(argv.end(),{"android.intent.action.SEARCH","--es","query",q});
    argv.insert(argv.end(),{"-p",pkg});
    if (cancelled(abort)) return failure("Запуск отменён.");
    if (prepare_tv) prepare_tv(direct);
    if (cancelled(abort)) return failure("Запуск отменён.");
    const auto start_epoch=std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const auto r=run_argv_with_timeout(argv,3,4096);
    if (r.timed_out || !tvapp::started(r.exit_code,r.output))
        return failure("Плеер не принял запрос. Проверь приложение на телевизоре.");
    // Never open a second activity on timeout. A prior clip playing in
    // the background is not a successful launch of the requested title.
    // Cold start on Max can spend 8–12 s just preparing the stream.
    // Keep an overall budget for the transcript gate including discovery.
    const auto until=std::min(started_at+20500ms,std::chrono::steady_clock::now()+(direct?15000ms:3300ms));
    bool opened=false,playing=false;
    int missing_identity=0;
    do {
        if (cancelled(abort)) return failure("Запуск прерван.");
        if (foreground()==pkg) {
            opened=true;
            if (!direct) break;
            const auto m=media(pkg);
            const auto stream=m.playing && smart(pkg) ? smarttube_stream(pkg,start_epoch) : std::string();
            playing=verified(m,pkg,match,stream);
            if (playing) {
                out["verification"]=Value::make_str(stream.empty()?"title":"video_id");
            }
            if (playing || (m.playing && (match.title.empty() || m.title.empty()) && ++missing_identity>=3)) {
                if (foreground()!=pkg) return failure("Плеер больше не на переднем плане.");
                describe(out,m);
                break;
            }
            if (m.package==pkg) describe(out,m);
        } else if (opened) return failure("Окно приложения сменилось.");
        std::this_thread::sleep_for(opened?365ms:180ms);
    } while (std::chrono::steady_clock::now()<until);
    if (!opened) return failure("Не удалось подтвердить, что плеер открылся.");
    const char* stage=q.empty()?"app_opened":!direct?"search_opened":playing?"playing":"play_requested";
    out["stage"]=Value::make_str(stage);
    out["ok"]=Value::make_bool(true);
    out["opened"]=Value::make_bool(true);
    out["playbackVerified"]=Value::make_bool(playing);
    out["directPlayback"]=Value::make_bool(playing);
    out["source"]=Value::make_str(source);
    if (direct) {
        out["videoId"]=Value::make_str(match.id);
        if (!match.title.empty()) out["title"]=Value::make_str(match.title);
    }
    if (play && !q.empty() && !playing) {
        out["pending"]=Value::make_bool(true);
        out["message"]=Value::make_str(direct ? "Плеер открыт, запуск конкретного ролика не подтверждён." :
            "Не нашёл однозначного совпадения. Открыл результаты поиска на телевизоре.");
    } else {
        out["silent"]=Value::make_bool(true);
        out["stopSession"]=Value::make_bool(true);
    }
    const auto duration=std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now()-started_at).count();
    LOGI("TvVideo","package=%s source=%s stage=%s elapsedMs=%lld",pkg.c_str(),source,stage,(long long)duration);
    return out;
}

Value control(const Value& args, const Value& apps, const std::atomic<bool>* abort, const Transport& dispatch) {
    std::unique_lock<std::mutex> lock(tvapp::control_mu,std::try_to_lock);
    if (!lock || cancelled(abort)) return failure("Плеер занят.");
    const auto action=value(args,"action"),app=value(args,"app");
    if (!media_action(action) || (args.get("app") && !args.get("app")->is_str())) return failure("Неверная команда плеера.");
    const auto pkg=foreground();
    if (pkg.empty()) return failure("Окно приложения недоступно.");
    bool matched=tvapp::current_target(app) || accepts(pkg,app);
    for (const auto& row:apps.arr_val) {
        if (!app.empty() && value(row,"package")==pkg && tvapp::rank(app,pkg,value(row,"label"))>=2)
            matched=true;
    }
    if (!matched) return failure("Выбранное приложение сейчас не на экране.");
    auto current=media(pkg);
    if (current.package.empty() || foreground()!=pkg) return failure("Нет однозначной активной медиасессии этого приложения.");
    auto out=Value::make_obj();
    out["package"]=Value::make_str(pkg);
    out["appLabel"]=Value::make_str(current.source_label);
    if (action=="media_status") {
        describe(out,current);
        out["ok"]=Value::make_bool(true);
        return out;
    }
    int64_t seek_ms=-1;
    if (action=="seek") {
        const auto* s=args.get("seconds");
        const auto* mode=args.get("relative");
        if (!s || !s->is_num() || !std::isfinite(s->num_val) || s->num_val!=s->as_int() ||
            std::abs(s->num_val)>86400 || (mode && !mode->is_bool())) return failure("Уточни позицию в секундах.");
        const bool relative=mode && mode->as_bool();
        if (!relative && s->as_int()<0) return failure("Позиция не может быть отрицательной.");
        seek_ms=std::max<int64_t>(0,(relative?playhead(current):0)+1000LL*s->as_int());
    }
    const auto key=action=="previous"?"prev":action=="resume"?"play":action;
    const bool already=(action=="resume" && current.playing) || (action=="pause" && current.paused);
    if (!already && (cancelled(abort) || foreground()!=pkg ||
        !dispatch(pkg,key,seek_ms>=0?std::to_string(seek_ms):"")))
        return failure("Плеер не принял команду.");
    bool confirmed=already;
    auto after=current;
    for (int i=0; i<6 && !confirmed && !cancelled(abort); ++i) {
        std::this_thread::sleep_for(180ms);
        after=media(pkg);
        confirmed=reached(action,current,after,seek_ms);
        if (foreground()!=pkg) { confirmed=false; break; }
    }
    if (after.package==pkg) describe(out,after);
    out["ok"]=Value::make_bool(confirmed);
    out["confirmed"]=Value::make_bool(confirmed);
    if (!confirmed) out["error"]=Value::make_str("Плеер принял команду, результат не подтверждён. Не повторяй автоматически.");
    else out["silent"]=Value::make_bool(true);
    return out;
}
} // namespace openstation::tv_video
