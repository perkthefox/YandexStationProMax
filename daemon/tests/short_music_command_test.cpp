#include "assistant/music_router.hpp"
#include "assistant/command_transcript_gate.hpp"
#include "assistant/conversation_context.hpp"
#include "assistant/gemini_live_parser.hpp"
#include <cassert>
#include <iostream>
using namespace openstation;
using namespace openstation::music;
int main(){
 using C=ShortMusicCommand;using K=live::LiveEvent::Kind;
 {
    live::LiveEvent final;
    final.kind = K::UserTextDelta;
    final.user_text_final = true;
    final.user_text_is_late = true;
    const std::string create = R"({"type":"response.create","event_id":"test"})";
    assert(CommandTranscriptGate::before_create({final}, {create}));
    assert(!CommandTranscriptGate::before_create({final}, {R"({"type":"response.cancel"})"}));
    assert(!CommandTranscriptGate::before_create({final}, {R"({"type":"conversation.item.delete"})", create}));
    assert(!CommandTranscriptGate::before_create({final,final}, {create}));
    final.user_text_final = false;
    assert(!CommandTranscriptGate::before_create({final}, {create}));
 }
 for(const auto& text:{"дальше","Алиса, дальше!","алиса дальше","следующая","Алиса, следующее","Алиса, следующая песня","следующий трек"})assert(short_music_command(text,"алиса")==C::Next);
 for(const auto& text:{"предыдущая","Алиса, предыдущий трек","включи предыдущую песню"})assert(short_music_command(text,"алиса")==C::Prev);
 assert(short_music_command("Джарвис пауза","джарвис")==C::Pause);
 assert(short_music_command("Макс продолжить","макс")==C::Resume);
 for(const auto& text:{"следующая серия","следующее слово","следующий вопрос","продолжи сказку","Алиса продолжи сказку","что значит дальше","не ставь на паузу","Алиса который час","дальше расскажи","включи музыку","Алиса стоп"})assert(short_music_command(text,"алиса")==C::None);
 assert(short_music_command("Алиса пауза","макс")==C::None);
 assert(short_music_command("Алиса, пожалуйста, поставь музыку на паузу!","алиса")==C::Pause);
 assert(short_music_command("Возобнови музыку, пожалуйста.","алиса")==C::Resume);
 assert(short_music_command("Включи следующий трек","алиса")==C::Next);
 assert(short_music_command("Выключи музыку","алиса")==C::Stop);
 for(const auto* s : {"не выключи музыку", "выключи музыку через час", "если выключи музыку",
                      "включи следующий трек и свет", "включи следующую серию", "продолжи музыку из кино"})
    assert(short_music_command(s,"алиса")==C::None);
 assert(short_voice_stop("Алиса, стоп.","алиса"));
 assert(short_voice_stop("Джарвис стоп","джарвис"));
 assert(short_voice_stop("Стоп!","макс"));
 for(const auto* s:{"Алиса пауза 10", "продолжи 3", "следующий трек 2", "«выключи музыку»", "\"пауза\""})
    assert(short_music_command(s,"алиса")==C::None);
 for(const auto* s:{"Алиса стоп 2","Стоп 20%","«стоп»","\"стоп\""})
    assert(!short_voice_stop(s,"алиса"));
 for(const auto& text:{"не стоп","скажи слово стоп","Алиса стоп музыку","Алиса"})assert(!short_voice_stop(text,"алиса"));
 std::vector<std::string> states={"idle","idle"};std::vector<int> calls(2);int stale=-1;
 std::vector<Service> services(2);
 for(int i=0;i<2;++i){auto& s=services[i];s.id=std::to_string(i);s.actions={"next","pause","play","stop"};
  s.status=[&,i](auto){auto v=Value::make_obj();v["ok"]=Value::make_bool(states[i]!="unknown");v["state"]=Value::make_str(states[i]);
    if(stale==i){states[i]="idle";stale=-1;}return v;};
  s.execute=[&,i](const std::string& action,const Value&,auto){++calls[i];states[i]=action=="pause"?"paused":(action=="stop"?"idle":"playing");auto v=Value::make_obj();v["ok"]=Value::make_bool(true);v["confirmed"]=Value::make_bool(true);return v;};
 }
 Router r("/tmp/short-command-nonexistent.json","0",[&]{return services;});
 auto result=r.short_command("next",false,nullptr);assert(!success(result)&&str(result,"shortReply")=="Что продолжить?");
 result=r.short_command("next",true,nullptr);assert(!field(result,"handled").as_bool());
 result=r.short_command("play",false,nullptr);assert(!success(result)&&calls[0]==0&&calls[1]==0);
 states[0]="playing";result=r.short_command("next",true,nullptr);assert(success(result)&&calls[0]==1&&field(result,"silent").as_bool());
 result=r.short_command("pause",false,nullptr);assert(success(result)&&states[0]=="paused");
 result=r.short_command("pause",false,nullptr);assert(!success(result)&&calls[0]==2);
 states[1]="playing";result=r.short_command("play",false,nullptr);assert(success(result)&&states[0]=="playing"&&calls[0]==3&&calls[1]==0);
 result=r.short_command("next",false,nullptr);assert(!success(result)&&calls[0]==3&&calls[1]==0);
 states[1]="unknown";result=r.short_command("pause",false,nullptr);assert(!success(result)&&calls[0]==3);
 states[1]="idle";stale=0;result=r.short_command("pause",false,nullptr);assert(!success(result)&&calls[0]==3&&str(result,"code")=="player_state_changed");
 std::atomic<bool> abort{true};result=r.short_command("play",false,&abort);assert(!success(result)&&calls[0]==3);
 states={"paused","idle"};result=r.short_command("stop",false,nullptr);assert(!success(result)&&calls[0]==3);
 // Multi-player stop/pause silences ALL concurrently playing sources instead of failing with ambiguous_player.
 states={"playing","playing"};result=r.short_command("stop",false,nullptr);assert(success(result)&&calls[0]==4&&calls[1]==1&&states[0]=="idle"&&states[1]=="idle");
 states={"playing","playing"};result=r.short_command("pause",false,nullptr);assert(success(result)&&calls[0]==5&&calls[1]==2&&states[0]=="paused"&&states[1]=="paused");
 states={"playing","idle"};result=r.short_command("stop",false,nullptr);assert(success(result)&&calls[0]==6);
 CommandTranscriptGate g;live::LiveEvent ev;ev.kind=K::ToolCalls;
 assert(g.stash(ev,100));assert(!g.ready(true,200));
 assert(g.release_due(false,false,550)); // no transcript, preserve low latency
 CommandTranscriptGate late;
 late.stash(ev,100);
 live::LiveEvent part;
 part.kind=K::UserTextDelta;part.text="продолжи";
 late.input(part,525);
 assert(!late.release_due(false,false,550));
 part.text=" сказку";late.input(part,960);
 assert(late.release_due(false,false,1050) && !late.ready(false,1050));
 assert(late.release_due(true,false,1050) && !late.ready(true,1050));
 assert(short_music_command(late.text,"алиса")==C::None);
 assert(late.ready(false,1460));
 assert(!late.ready(true,1460)); // manual commits still require final text
 ev.kind=K::UserTextDelta;ev.text="продолжи";g.input(ev,200);assert(!g.ready(true,300)&&!g.ready(false,300));
 ev.text=" сказку";g.input(ev,600);assert(!g.ready(false,900));assert(g.ready(false,1100));assert(short_music_command(g.text,"алиса")==C::None);
 ev.text="Алиса, пауза.";ev.user_text_final=true;g.input(ev,1200);assert(g.ready(true,1200)&&g.text==ev.text);
 g.reset();assert(g.held.empty()&&!g.resolved&&g.text.empty());
 ev={};ev.kind=K::ModelAudio;g.stash(ev,100);assert(g.expired(4100)&&!g.expired(4099));
 g.reset();ev.audio.resize(8*1024*1024);assert(!g.stash(ev,100));
 auto events=parse_gemini_server_json(R"({"serverContent":{"inputTranscription":{"text":"пауза","finished":true}}})");
 assert(events.size()==1&&events[0].user_text_finished&&!events[0].user_text_final);
 events=parse_gemini_server_json(R"({"serverContent":{"inputTranscription":{"text":"","finished":true}}})");assert(events.size()==1&&events[0].user_text_finished);
 ConversationContext history;auto old=history.append("user","переключи музыку");history.begin_reply(7);history.audio(7,48000);history.append("model","старый ответ",7);
 history.clear();assert(history.snapshot().empty()&&history.bytes()==0);
 auto fresh=history.append("user","который час");assert(fresh>old);
 history.record_tool_receipt(old,"old","не должно появиться");assert(history.snapshot().size()==1&&history.snapshot()[0].text=="который час");
 {
    using json::Value;
    auto params = Value::make_obj(), outcome = Value::make_obj();
    params["action"] = Value::make_str("play");
    outcome["ok"] = Value::make_bool(true);
    auto receipt = [&] { return ConversationContext::tool_receipt("manage_apps",params,outcome); };
    assert(receipt().find("выполнение не подтверждено") != std::string::npos);
    outcome["playbackVerified"] = Value::make_bool(false);
    assert(receipt().find("выполнение не подтверждено") != std::string::npos);
    outcome["playbackVerified"] = Value::make_bool(true);
    assert(receipt().find("выполнено") != std::string::npos);
    params["action"] = Value::make_str("inspect");
    outcome["playbackVerified"] = Value::make_bool(false);
    assert(receipt().find("выполнено") != std::string::npos);
    params["action"] = Value::make_str("type");
    outcome["textVerified"] = Value::make_bool(false);
    assert(receipt().find("выполнение не подтверждено") != std::string::npos);
    outcome["textVerified"] = Value::make_bool(true);
    outcome["userActionRequired"] = Value::make_bool(true);
    assert(receipt().find("выполнение не подтверждено") != std::string::npos);
    outcome["ok"] = Value::make_bool(false);
    assert(receipt().find("ошибка") != std::string::npos);
    params["action"] = Value::make_str("play\nsecret=DO_NOT_REPLAY");
    assert(receipt().find("DO_NOT_REPLAY") == std::string::npos);
    params = Value::make_obj();outcome = Value::make_obj();
    params["percent"] = Value::make_int(95);
    outcome["ok"] = Value::make_bool(true);
    outcome["volumePercent"] = Value::make_int(40);
    auto level = ConversationContext::tool_receipt("set_volume",params,outcome);
    assert(level.find("40") != std::string::npos && level.find("95") == std::string::npos);
    outcome["ok"] = Value::make_bool(false);
    assert(ConversationContext::tool_receipt("set_volume",params,outcome).find("40")==std::string::npos);
 }
 std::cout<<"PASS strict player state, exact phrases, transcript ordering, history reset and stale receipts\n";
}
