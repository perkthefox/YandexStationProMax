#pragma once

#include "utils/json_min.hpp"
#include <algorithm>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>

namespace openstation {
// Deliberately independent of history. Only forward this answer's transcript;
// a transport reconnect or an interrupt must never redisplay the previous one.
class ReplyCaption {
    using Value=json::Value;
    std::mutex mu_;
    int64_t turn_=0, seq_=0, sent_at_=0;
    bool dirty_=false, visible_=false, new_text_=true;
    std::string answer_, title_;
    size_t introduction_=0;
    static std::string_view field(const Value& v,const char* name) {
        const auto* p=v.get(name);
        return p && p->is_str() ? std::string_view(p->str_val) : std::string_view{};
    }

    void reset() {
        answer_.clear();
        introduction_=0;
        title_.clear();
        new_text_=true;
        dirty_=true;
    }
    void assign(std::string_view s,int64_t now) {
        if (s.empty()) return;
        // Bound both the UTF-8 suffix and worst-case encoded JSON datagram.
        if (s.size()>6500) {
            s.remove_prefix(s.size()-6500);
            while (!s.empty() && (static_cast<unsigned char>(s.front())&0xc0)==0x80) s.remove_prefix(1);
        }
        if (new_text_) {
            turn_=std::max(now,turn_+1);
            new_text_=false;
        }
        if (answer_==s) return;
        answer_=s;
        for (auto& ch:answer_) if (static_cast<unsigned char>(ch)<32 && ch!='\n') ch=' ';
        dirty_=true;
    }
public:
    enum class Surface { None, Compact, Home };
    void observe(const Value& e, int64_t now) {
        const auto state=field(e,"state"), kind=field(e,"kind"), role=field(e,"role");
        std::lock_guard<std::mutex> lk(mu_);
        if (kind=="state" && (state=="idle" || state=="connecting" || state=="listening" || state=="error")) {
            reset();
        } else if (role=="user" && (kind=="message" || kind=="transcript_delta")) {
            reset();
        } else if (kind=="tool_call") {
            // Keep the spoken progress line until the actual answer begins.
            introduction_=field(e,"liveModel").size();
            if (introduction_) new_text_=true;
            auto tool=field(e,"text");
            if (tool=="get_weather") title_="Погода";
            else if (tool=="web_search") title_="Поиск";
            else if (tool=="manage_timer") title_="Таймеры и будильники";
            else if (tool=="yandex_iot_devices" || tool=="yandex_iot_control") title_="Дом";
            dirty_=true;
        } else if (role=="model" && (kind=="transcript_delta" || kind=="message")) {
            auto full=field(e,"liveModel");
            if (kind=="message") full=field(e,"text");
            if (introduction_ && full.size()>introduction_) {
                full.remove_prefix(introduction_);
                while (!full.empty() && (full.front()==' ' || full.front()=='\n')) full.remove_prefix(1);
            }
            assign(full,now);
        }
    }

    void weather(int temp,std::string_view code) {
        if (temp < -95 || temp>65) return;
        std::lock_guard<std::mutex> lk(mu_);
        if (title_!="Погода") return;
        title_="Сейчас   "+std::to_string(temp)+"°";
        if (code=="sunny" || code=="clear") title_+="   ·   Ясно";
        else if (code=="partly_cloudy") title_+="   ·   Переменная облачность";
        else if (code=="cloudy" || code=="overcast") title_+="   ·   Облачно";
        else if (code=="rain") title_+="   ·   Дождь";
        else if (code=="snow") title_+="   ·   Снег";
        else if (code=="fog") title_+="   ·   Туман";
        dirty_=true;
    }
    void clear() {
        std::lock_guard<std::mutex> lk(mu_);
        visible_=false;
        reset();
    }

    void fill(Value& packet, int64_t now, Surface surface) {
        std::lock_guard<std::mutex> lk(mu_);
        if (field(packet,"state")=="thinking" && !answer_.empty() && packet.get("ttsRms") &&
            packet.get("ttsRms")->as_double()>0.0) packet["state"]=Value::make_str("speaking");
        const bool show=surface!=Surface::None && field(packet,"state")=="speaking";
        seq_=std::max(seq_+1,now);
        packet["turn"]=Value::make_int(turn_);
        packet["seq"]=Value::make_int(seq_);
        packet["captions"]=Value::make_bool(show);
        packet["expanded"]=Value::make_bool(show && surface==Surface::Home);
        if (!show) { visible_=false; return; }
        if (!visible_ || dirty_ || now-sent_at_>=750) {
            packet["liveModel"]=Value::make_str(answer_);
            if (packet["liveModel"].dump(-1).size()>10800) packet["liveModel"]=Value::make_str("");
            packet["title"]=Value::make_str(title_);
            dirty_=false;
            sent_at_=now;
        }
        visible_=true;
    }
};
} // namespace openstation
