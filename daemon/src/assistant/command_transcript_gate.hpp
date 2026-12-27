#pragma once
#include "assistant/live_event.hpp"
#include <deque>
#include <vector>
#include <string>
namespace openstation {
// Hold speculative output and tools until the current input can be classified.
// Gemini's older models omit finished: require a response boundary and a quiet
// transcription interval. OpenAI always supplies a replacement final transcript.
class CommandTranscriptGate {
public:
    std::string text;
    bool resolved=false, final=false;
    int64_t last_input=0, first_output=0;
    size_t bytes=0;
    std::deque<live::LiveEvent> held;
    void reset(){*this=CommandTranscriptGate();}
    void input(const live::LiveEvent& e,int64_t now){
        if(e.user_text_final)text=e.text;else text+=e.text;
        final=e.user_text_final||e.user_text_finished;
        last_input=now;
    }
    static bool before_create(const std::vector<live::LiveEvent>& events, const std::vector<std::string>& tx) {
        if (events.size() != 1 || tx.size() != 1 ||
            events.front().kind != live::LiveEvent::Kind::UserTextDelta ||
            !events.front().user_text_final || !events.front().user_text_is_late) return false;
        json::Value frame;
        return json::Parser::parse(tx.front(), frame) && frame.get("type") &&
               frame.get("type")->as_str() == "response.create";
    }
    static bool output(live::LiveEvent::Kind k){using K=live::LiveEvent::Kind;
        return k==K::ModelTurnBegin||k==K::ModelAudio||k==K::ModelTextDelta||k==K::ToolCalls||k==K::TurnDone;
    }
    bool stash(const live::LiveEvent& e,int64_t now){
        if(!first_output)first_output=now;
        bytes+=e.audio.size()+e.text.size()+128;
        for(const auto& c:e.calls)bytes+=c.args.dump().size()+c.name.size()+c.id.size();
        if(bytes>8*1024*1024||held.size()>=1024)return false;
        held.push_back(e);return true;
    }
    bool ready(bool openai,int64_t now) const {
        return final||(!openai&&first_output&&!text.empty()&&now-last_input>=500);
    }
    // A speculative response may arrive before the last words of a command.
    // Once we run out of time, forward the provider response without ever
    // executing a still-changing prefix as a separate local command.
    bool release_due(bool openai, bool playback, int64_t now) const {
        if (ready(openai,now)) return true;
        const int budget = (!openai && !playback && text.empty()) ? 450 : 950;
        return first_output && now-first_output >= budget;
    }
    bool expired(int64_t now) const {return first_output&&now-first_output>=4000;}
};
}
