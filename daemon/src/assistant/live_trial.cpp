#include "assistant/assistant_manager.hpp"
#include "assistant/assistant_catalog.hpp"
#include "assistant/live_catalogue.hpp"
#include "assistant/live_actions.hpp"
#include "assistant/live_helper.hpp"
#include "assistant/live_trial.hpp"
#include "assistant/openai_realtime.hpp"
#include "assistant/quiet_speech.hpp"
#include "utils/base64.hpp"
#include "utils/logger.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <functional>
#include <future>
#include <set>

namespace openstation {
namespace {
using json::Value;
using live_v3::Trial;
constexpr char kTrialModel[] = "gpt-live-1.2";
int64_t trial_now() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
const std::string& field(const Value& v,const char* key) {
    static const std::string empty;
    const auto* p=v.get(key);
    return p && p->is_str() ? p->str_val : empty;
}
Value command(const char* type) {
    auto v=Value::make_obj();
    v["cmd"]=Value::make_str(type);
    return v;
}
Value trial_launch(const AssistantConfig& cfg, bool primary) {
    auto launch=command("start");
    launch["model"]=Value::make_str(kTrialModel);
    launch["prompt"]=Value::make_str(
        "Ты голосовой помощник станции. Это один пробный вопрос. Отвечай кратко по-русски. "
        "Обращение только по имени означает молча ждать вопроса. Не приветствуй и не заполняй паузу. "
        "Читай только предлагаемые сведения станции. Используй агента для получения актуальных данных. "
        "При запросе изменения скажи, что в пробном режиме доступно только чтение. Ничего не меняй. "
        "Не выдавай отсутствие данных о расписании за отсутствие будильников. Заверши ответ без встречного вопроса.");
    const auto declarations=openai_rt::convert_tool_decls(build_tool_decls(cfg,"openai",Value::make_arr()));
    auto offered=live_v3::tools(declarations);
    if (primary) {
        launch["prompt"]=Value::make_str(
            "Ты голосовой помощник домашней станции. Говори по-русски, естественно и коротко. "
            "Когда слышишь только своё имя, молча жди вопрос. Не здоровайся без просьбы. "
            "На обычные вопросы отвечай сразу. Для получения актуальных данных или выполнения "
            "команды обратись к агенту станции. Если нужна долгая проверка, скажи одну уместную "
            "короткую фразу и продолжи. Для громкости, света и музыки обойдись без предисловия. "
            "За действия отвечает только station_local_command. Одна команда без аргументов. "
            "Сама станция проверяет всю фразу. Не выдавай неполное расписание за отсутствие "
            "будильников. Никогда не сообщай об успехе без подтверждения, не повторяй действия. "
            "Уточни, если цель неоднозначна. Не заканчивай каждый ответ вопросом.");
        offered.push(live_v3::control_tool());
    }
    launch["tools"]=std::move(offered);

    return launch;
}
// Called once, only after the SDK supplies the complete voice transcript
// and the client requests the no-argument local action. The service never
// accepts a package name, action target or percentage from a model.
Value execute_action(const live_v3::Action& plan, const AssistantCallbacks& callbacks,
                     const std::shared_ptr<std::atomic<bool>>& cancelled,
                     const std::function<bool()>& current) {
    using namespace live_v3;
    auto active=[&]{return !cancelled->load() && current() &&
        !(callbacks.is_alarm_ringing && callbacks.is_alarm_ringing());};
    if (!active() || !callbacks.execute_tool) return action_status(false,"unavailable");
    auto execute=[&](const std::string& tool,const Value& args) {
        return active() ? callbacks.execute_tool(tool,args,cancelled.get()) : Value{};
    };
    if (const auto* alarm=std::get_if<AlarmCommand>(&plan)) {
        const auto result=execute(alarm->tool,alarm->args);
        return alarm_receipt(alarm->tool,result);
    }
    if (const auto* app=std::get_if<AppCommand>(&plan)) {
        if (!callbacks.live_app) return action_status(false,"no_display");
        return callbacks.live_app(app->tool,app->args,cancelled.get());
    }
    if (const auto* play=std::get_if<PlayMusic>(&plan)) {
        Value args=Value::make_obj();
        args["action"]=Value::make_str(play->wave ? "play_my_wave" : "play");
        if (play->wave) args["service"]=Value::make_str("yandex");
        auto result=execute("music_control",args);
        const auto ok=result.get("ok"), confirmed=result.get("confirmed");
        return action_status(ok && ok->as_bool() && (!confirmed || confirmed->as_bool()));
    }
    const auto& local=std::get<GroundedCommand>(plan);
    if (local.target==GroundedTarget::RoomLight) {
        if (!callbacks.request_room_light) return action_status(false,"unavailable");
        auto promise=std::make_shared<std::promise<bool>>();
        auto reply=promise->get_future();
        auto valid=std::make_shared<std::atomic<bool>>(true);
        const bool queued=callbacks.request_room_light({
            local.light_on,
            [valid,cancelled,current]{return valid->load() && !cancelled->load() && current();},
            [valid,promise](bool confirmed){if (valid->exchange(false)) promise->set_value(confirmed);}
        });
        if (!queued) return action_status(false,"unavailable");
        const auto end=trial_now()+12500;
        while (active() && trial_now()<end) {
            if (reply.wait_for(std::chrono::milliseconds(25))==std::future_status::ready) {
                try {return action_status(reply.get());}
                catch (const std::future_error&) {break;}
            }
        }
        valid->store(false);
        return action_status(false);
    }
    if (local.target==GroundedTarget::Music) {
        if (!callbacks.short_music_command || !active()) return action_status(false,"unavailable");
        const auto result=callbacks.short_music_command(short_music_action(local.music),false,cancelled.get());
        const auto ok=result.get("ok"), handled=result.get("handled"), confirmed=result.get("confirmed");
        return action_status(ok && ok->as_bool() && handled && handled->as_bool() &&
                             (!confirmed || confirmed->as_bool()));
    }
    const bool alarm=local.target==GroundedTarget::AlarmVolume;
    const auto args=volume_command_args(local.volume);
    return level_status(execute(alarm?native_alarm_sound::kVolume:"__voice_volume",args),alarm);
}

}

// The existing standby worker checks the private one-shot marker. No
// capture is made, and no pre-wake audio or tools reach the Live call.
void AssistantManager::prepare_live_trial(const AssistantConfig& cfg, bool enabled) {
    std::unique_ptr<LiveHelper> expired;
    {
        std::lock_guard<std::mutex> guard(live_slot_mu_);
        const auto selected=enabled ? LiveHelper::primary_ticket() : 0;
        live_primary_=selected>0;
        const bool active=enabled && !warm_stop_ && running_ && !mic_muted_;
        const auto trial=active ? LiveHelper::trial_ticket(false) : 0;
        const bool primary=active && !trial && selected;
        const auto token=primary ? selected : trial;
        const auto now=trial_now();
        const auto wall=std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        // One preparation per explicit TV action. No permanent empty calls
        // or renewal loops. Separate keys prevent a privileged handover to
        // a read-only trial if both markers share a timestamp.
        const int64_t key=token>0 && wall>=token && wall-token<live_v3::Standby<LiveHelper>::max_idle_ms
                ? token*2+int(primary) : 0;
        expired=live_slot_.retire(key,now);
        if (!live_slot_.wanted(key) || is_active() || (cb_.is_alarm_ringing && cb_.is_alarm_ringing())) return;
        auto msg=trial_launch(cfg,primary);
        msg["prepareAt"]=Value::make_int(token);
        auto client=std::make_unique<LiveHelper>();
        // start waits only for the local privilege change and exec. The
        // remote connection is asynchronous and never holds this lock.
        if (!client->start() || !client->send(msg.dump(-1),200)) client.reset();
        if (client) ++live_preparations_;
        live_slot_.prepare(key,now,std::move(client));
    }
}

bool AssistantManager::take_live_trial(uint64_t sid, const AssistantConfig& cfg) {
    int64_t ticket;
    bool primary=false;
    std::unique_ptr<LiveHelper> prepared,expired;
    {
        std::lock_guard<std::mutex> guard(live_slot_mu_);
        const auto read_only=live_read_only_sid_.load();
        ticket=live_v3::claim_permission(sid,live_voice_sid_.load(),read_only,
            live_permission_ticket_.load(),LiveHelper::trial_ticket,LiveHelper::primary_ticket);
        if (!ticket) return false;
        primary=read_only!=sid;
        const auto now=trial_now();
        const auto key=ticket*2+int(primary);
        expired=live_slot_.retire(key,now);
        prepared=live_slot_.claim(key,now);
    }
    expired.reset();
    // Read-only permission applies even when the network fails. No retry
    // through the normal provider which can execute device commands.
    return run_live_trial(sid,cfg,ticket,primary,std::move(prepared));
}

// No second capture, parallel action dispatcher or replay.
bool AssistantManager::run_live_trial(uint64_t sid, const AssistantConfig& cfg, int64_t ticket, bool primary,
                                      std::unique_ptr<LiveHelper> prepared) {
    const auto start=trial_now();
    if (primary) ++live_primary_count_;
    else ++live_trial_count_;
    live_trial_first_audio_ms_=-1;
    live_ready_ms_=-1;
    Trial turn(start);
    const live_v3::ActionEpoch issued{sid,quick_epoch_.load(),tx_pcm_epoch_.load(),barge_in_seq_.load(),ticket};
    {
        std::lock_guard<std::mutex> lock(tx_mu_);
        // The queued signal can already include the beginning of a fast
        // request. Drop only the quiet, bounded lead before its onset.
        const auto skip=live_v3::quiet_prefix(tx_pcm_.data(),tx_pcm_.size());
        if (skip) tx_pcm_.erase(tx_pcm_.begin(),tx_pcm_.begin()+static_cast<ptrdiff_t>(skip));
        live_preroll_ms_.store(static_cast<int64_t>(tx_pcm_.size()/16));
        turn.preroll(tx_pcm_.size());
    }
    // A one-shot ticket was consumed when this worker started. Only a
    // primary turn depends on a marker for its entire media lifetime.
    const auto selected_now=primary ? LiveHelper::watch_primary(ticket) : std::function<bool()>{};
    auto cancelled=[&] {
        const bool current_primary=live_read_only_sid_.load()!=sid;
        return !running_ || session_abort_ || mic_muted_ || remote_turn_ ||
               session_seq_.load()!=sid || live_voice_sid_.load()!=sid ||
               live_permission_ticket_.load()!=ticket || current_primary!=primary ||
               (primary && !selected_now()) ||
               (cb_.is_alarm_ringing && cb_.is_alarm_ringing());
    };
    LiveHelper cold;
    LiveHelper& helper=prepared ? *prepared : cold;
    bool played=false, completed=false, ready=false;
    std::string question, answer;
    const auto names=cfg.kws_keywords+"\n"+cfg.name+"\n"+
        (cfg.wake_phrase=="yandex"?"Яндекс":"Алиса\nАлис");
    std::set<std::string> registered;
    const auto launch=trial_launch(cfg,primary);
    for(const auto& item:launch.get("tools")->arr_val) registered.insert(field(item,"name"));

    auto cancel_reads=std::make_shared<std::atomic<bool>>(false);
    auto action_abort=std::make_shared<std::atomic<bool>>(false);
    // The light worker can outlive this stack. Never capture session locals
    // by reference in its permission callback.
    const auto authorized=[this,issued,action_abort,selected_now] {
        if (action_abort->load() || !selected_now || !selected_now()) return false;
        const auto selected=LiveHelper::primary_ticket();
        if (!running_ || session_abort_ || mic_muted_ || remote_turn_ ||
            name_interrupt_pending_ || action_abort->load()) return false;
        const live_v3::ActionEpoch current{session_seq_.load(),quick_epoch_.load(),
            tx_pcm_epoch_.load(),barge_in_seq_.load(),selected};
        return issued.current(current,live_voice_sid_.load(),live_read_only_sid_.load(),live_permission_ticket_.load());
    };
    live_v3::ActionGate actions;
    live_v3::ActionBoundary boundary;
    bool action_running=false;
    auto activity=[this] {return std::max(last_voice_ms_.load(),wake_energy_ms_.load());};
    auto veto=[&] {actions.cancel();action_abort->store(true);};
    std::future<Value> query;
    int query_id=0;
    std::set<int> seen;
    auto receipt=[&](int id, const Value& result) {
        auto msg=command("result");
        msg["id"]=Value::make_int(id);
        // The wire flag confirms delivery of a validated receipt. The
        // inner ok/status describes success, including partial alarm sets.
        msg["ok"]=Value::make_bool(result.get("ok") && result.get("ok")->is_bool());
        if (result.is_obj()) msg["text"]=Value::make_str(result.dump(-1));
        return !cancelled() && helper.send(msg.dump(-1));
    };
    QuietSpeech volume;
    std::vector<int16_t> batch;
    size_t cursor=0;
    int64_t last_audible=0;
    bool listening=true, sealed=false;
    int64_t final_voice=0;
    auto seal_capture=[&] {
        if (sealed) return;
        sealed=true;
        final_voice=last_voice_ms_.load();
        if (primary) boundary.watch(activity());
        initial_wake_command_.store(false);
        wake_input_phase_.store(false);
        {
            std::lock_guard<std::mutex> lock(tx_mu_);
            batch.insert(batch.end(),tx_pcm_.begin(),tx_pcm_.end());
            tx_pcm_.clear();
            batch.resize((batch.size()+Trial::frame_samples-1)/Trial::frame_samples*Trial::frame_samples);
        }
        set_state(AssistantState::Thinking);
    };
    auto end_capture=[&] {
        if (!listening) return;
        listening=false;
        seal_capture();
        if (primary) {
            // seal_capture moves the remaining microphone queue behind the
            // current batch. Inspect it before dropping any untransmitted sound.
            const auto unsent=batch.size()-cursor;
            boundary.seal(turn,activity(),factory_speech_.speech_or_onset(),
                          unsent ? batch.data()+cursor : nullptr,unsent);
            if (boundary.blocked()) veto();
        }
        batch.clear();
        cursor=0;
    };
    auto dispatch_action=[&](int64_t now) {
        auto decision=actions.take_due(now,boundary.settled(now),cancelled());
        if (!decision) return true;
        query_id=decision->id;
        if (!decision->command || !authorized() || cancelled())
            return receipt(query_id,live_v3::action_status(false,"not_authorized"));
        const auto current=[this,authorized,through=boundary.activity()] {
            return authorized() && !factory_speech_.speech_or_onset() &&
                std::max(last_voice_ms_.load(),wake_energy_ms_.load())<=through;
        };
        ++live_action_count_;
        action_running=true;
        query=std::async(std::launch::async,[this,current,action_abort,plan=std::move(*decision->command)] {
            return execute_action(plan,cb_,action_abort,current);
        });
        return true;
    };
    auto stream=[&]() {
        if (cancelled()) return;
        if (prepared) {
            auto msg=command("activate");
            msg["prepareAt"]=Value::make_int(ticket);
            if (!helper.send(msg.dump(-1),200)) return;
        } else if (!helper.start() || cancelled() || !helper.send(launch.dump(-1),400)) return;
        while (!cancelled()) {
            auto now=trial_now();
            if (turn.setup_expired(now)) return;
            const auto voice = sealed ? final_voice : last_voice_ms_.load();
            const auto onset = !sealed && factory_speech_.speech_or_onset();
            if (ready && !sealed && turn.seal_capture(now,voice,onset)) seal_capture();
            if (primary) {
                boundary.observe(activity(),factory_speech_.speech_or_onset());
                if (boundary.blocked() || actions.blocked() ||
                    ((actions.pending() || action_running) && !authorized())) veto();
            }
            if (turn.wait_over(now,voice,onset)) {
                completed=!turn.question();
                return;
            }
            if (!query.valid() && !actions.pending() && turn.drained(now,played,cb_.speaker_fifo_active && cb_.speaker_fifo_active())) {
                completed=true;
                return;
            }
            if (query.valid() && query.wait_for(std::chrono::milliseconds(0))==std::future_status::ready) {
                if (!receipt(query_id,query.get())) return;
                action_running=false;
            }
            std::string line;
            if (primary && actions.pending() && !query.valid()) {
                // Drain already queued corrections/errors before a scheduled write.
                const auto queued=helper.read(line,0);
                if (queued!=LiveHelper::Read::Line && queued!=LiveHelper::Read::Timeout) return;
                if (queued==LiveHelper::Read::Timeout && !dispatch_action(now)) return;
            }
            if (listening && turn.due(now)) {
                if (!sealed && batch.size()-cursor < Trial::frame_samples) {
                    if (cursor) batch.erase(batch.begin(),batch.begin()+static_cast<ptrdiff_t>(cursor));
                    cursor=0;
                    std::lock_guard<std::mutex> lock(tx_mu_);
                    if (batch.empty()) batch.swap(tx_pcm_);
                    else {
                        batch.insert(batch.end(),tx_pcm_.begin(),tx_pcm_.end());
                        tx_pcm_.clear();
                    }
                }
                if (batch.size()-cursor >= Trial::frame_samples) {
                    const auto* pcm=batch.data()+cursor;
                    volume.observe(pcm,Trial::frame_samples,last_noise_rms_.load());
                    auto frame=command("pcm");
                    frame["audio"]=Value::make_str(b64::encode(
                        reinterpret_cast<const uint8_t*>(pcm),2*Trial::frame_samples));
                    if (cancelled()) return;
                    turn.before_write(now);
                    if (!helper.send(frame.dump(-1),55)) return;
                    cursor+=Trial::frame_samples;
                }
            }

            auto status=!line.empty() ? LiveHelper::Read::Line :
                helper.read(line,(!listening || (sealed && cursor==batch.size())) ?
                                     15 : turn.poll_wait(trial_now()));
            if (status==LiveHelper::Read::Timeout) continue;
            if (status!=LiveHelper::Read::Line || cancelled()) return;
            Value msg;
            if (!json::Parser::parse(line,msg) || !msg.is_obj()) return;
            const auto& type=field(msg,"type");
            now=trial_now();
            if (type=="error") return;
            if (type=="ready") {
                if (field(msg,"model")!=kTrialModel || !turn.ready_at(now)) return;
                ready=true;
                live_ready_ms_=now-start;
                if (prepared) ++live_warm_hits_;
                set_state(AssistantState::Listening);
                LOGI("Assistant","Live trial ready after %lld ms",static_cast<long long>(now-start));
                continue;
            }
            if (!ready) return;
            const auto& text=field(msg,"text");
            if (type=="input" || type=="user_final") {
                // Delegation can arrive before the final (separate WebRTC
                // channels). Ending capture does not invalidate this receipt.
                if (primary && !turn.has_input()) veto();
                if (primary && type=="input") {
                    actions.input();
                    if (actions.blocked() || question.size()+text.size()>8192) veto();
                }
                if (text.empty() || text.size()>8192) {
                    if (primary) veto();
                    continue;
                }
                if (type=="user_final") {
                    question=text;
                    if (primary) {
                        actions.final(text,names,now,cfg.voice_volume_step);
                        if (actions.has_final()) boundary.watch(activity());
                        if (actions.blocked()) veto();
                    }
                } else if (listening && question.size()+text.size()<=8192) question+=text;
                else continue;
                turn.transcript(question,names);
                if (turn.question()) initial_wake_command_.store(false);
            } else if (type=="delegation.created") {
                turn.delegate(now);
                if (turn.question()) end_capture();
            } else if (type=="delegation.context.appended") {
                turn.tool_complete(now);
            } else if (type=="tool") {
                turn.claim();
                const auto* value=msg.get("id");
                const auto id=value?value->as_int():0;
                if (id<=0 || id>64 || !seen.insert(id).second) return;
                const auto& tool=field(msg,"tool");
                const auto* args=msg.get("args");
                if (primary && tool==live_v3::kLocalTool && registered.count(tool)) {
                    if (!turn.awaiting_tool()) turn.delegate(now);
                    end_capture();
                    if (!args) veto();
                    if (!args || actions.request(id,*args,now)!=live_v3::ActionGate::Offer::Pending) {
                        if (!receipt(id,live_v3::action_status(false,"not_authorized"))) return;
                    }
                    continue;
                }
                if (!turn.question() || !registered.count(tool) || !args || !live_v3::allowed(tool,*args) ||
                    !cb_.live_read || query.valid()) {
                    if (!receipt(id,Value{})) return;
                    continue;
                }
                if (!turn.awaiting_tool()) turn.delegate(now);
                end_capture();
                query_id=id;
                query=std::async(std::launch::async,[this,cancel_reads,tool,params=*args] {
                    if (cancel_reads->load()) return Value{};
                    return cb_.live_read(tool,params,cancel_reads.get());
                });
            } else if (type=="output") {
                if (text.empty() || !turn.answer(now)) continue;
                end_capture();
                if (answer.size()+text.size()>16384) return;
                answer+=text;
                {
                    std::lock_guard<std::mutex> lock(hist_mu_);
                    live_model_text_=answer;
                    last_model_text_=answer;
                }
                emit_event("transcript_delta","model",text);
            } else if (type=="turn_end" && text=="user") {
                if (primary) {
                    actions.user_end();
                    if (actions.blocked()) veto();
                }
            } else if (type=="turn_end" && text=="assistant") {
                turn.turn_end(now);
            } else if (type=="pcm" && turn.question()) {
                const auto& encoded=field(msg,"audio");
                if (encoded.empty() || encoded.size()>8192) return;
                const auto bytes=b64::decode(encoded);
                if (bytes.size()%2 || bytes.empty() || bytes.size()>5760) return;
                std::array<int16_t,2880> samples;
                std::memcpy(samples.data(),bytes.data(),bytes.size());
                const auto frames=bytes.size()/2;
                const bool audible=std::any_of(samples.begin(),samples.begin()+frames,
                    [](int16_t v){return v>120 || v< -120;});
                // WebRTC continues to deliver silent packets before/after speech.
                if (!audible && (!played || now-last_audible>140)) continue;
                if (audible) {
                    last_audible=now;
                    if (!turn.answer(now)) continue;
                }
                end_capture();
                if (!played) {
                    cur_hold_id_.store(++hold_seq_);
                    quiet_reply_active_.store(cfg.quiet_whisper_reply && volume.detected());
                    live_trial_first_audio_ms_=now-start;
                    set_state(AssistantState::Speaking);
                    played=true;
                }
                if (quiet_reply_active_)
                    for (size_t i=0;i<frames;++i) samples[i]=static_cast<int16_t>(samples[i]*.35f);
                std::lock_guard<std::mutex> lock(playback_mu_);
                if (cancelled() || !cb_.play_pcm) return;
                cb_.play_pcm(samples.data(),frames,24000,1,cur_hold_id_.load());
            }
        }
    };
    try { stream(); } catch (...) { LOGW("Assistant","Live trial worker failed"); }
    action_abort->store(true);
    cancel_reads->store(true);
    helper.close();
    if (query.valid()) query.wait();
    if (!cancelled() && turn.untouched() && !completed) {
        ++live_trial_unavailable_;
        if (primary && !actions.blocked() && issued.current(
                {session_seq_.load(),quick_epoch_.load(),tx_pcm_epoch_.load(),barge_in_seq_.load(),LiveHelper::primary_ticket()},
                live_voice_sid_.load(),live_read_only_sid_.load(),live_permission_ticket_.load())) {
            // Only ordinary voice mode has the same permission to handle
            // this untouched queue with the existing Realtime client.
            LOGW("Assistant","Live unavailable before input, using Realtime");
            return false;
        }
        LOGW("Assistant","Read-only trial unavailable before input, no retry");
    }
    if (!cancelled() && turn.question()) {
        // Private trial: no plugin voiceCommand replay or second tool invocation.
        append_history("user",question,false);
        if (!answer.empty()) append_history("model",answer,false);
    }
    if ((!completed || cancelled()) && played && cb_.clear_playback) cb_.clear_playback();
    if (!completed && !cancelled()) {
        std::lock_guard<std::mutex> lock(hist_mu_);
        last_error_="Сеанс Live прервался. Повторной отправки не было.";
    }
    wake_input_phase_=false;
    finish_voice_session(sid);
    return true;
}
} // namespace openstation
