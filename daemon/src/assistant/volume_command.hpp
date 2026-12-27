#pragma once
#include "assistant/wake_recovery_policy.hpp"
#include "utils/json_min.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <sstream>
#include <string>
#include <vector>

namespace openstation {
// Reject ambiguous or out-of-range tool arguments before rounding or
// touching Android volume. Only the local transcript path may send a delta.
inline bool valid_volume_request(const json::Value& args, bool local) {
    const auto* pct = args.get("percent");
    const auto* delta = args.get("deltaPercent");
    const auto* direction = args.get("direction");
    const auto* steps = args.get("steps");
    const auto* target = args.get("target");
    const auto integer = [](const json::Value* value, int lo, int hi) {
        if (!value || !value->is_num()) return false;
        const double n = value->as_double(lo - 1);
        return n >= lo && n <= hi && n == std::trunc(n);
    };
    if (local) {
        if (target || steps || direction || (pct && delta)) return false;
        return pct ? integer(pct, 0, 100) : integer(delta, -100, 100);
    }
    if (delta || (pct && direction)) return false;
    const auto stage = target ? target->as_str() : "all";
    if (pct) {
        return !steps && integer(pct, 0, 100) &&
               (stage == "all" || stage == "woofer" || stage == "tweeters" || stage == "headphones");
    }
    if (!direction || stage != "all") return false;
    const auto action = direction->as_str();
    if (action == "mute") return !steps;
    return (action == "up" || action == "down") && (!steps || integer(steps, 1, 10));
}

enum class VolumeOperation { None, Absolute, Relative, Clarify };
struct VolumeCommand {
    VolumeOperation operation = VolumeOperation::None;
    int amount = 0;
};
inline constexpr int kVoiceVolumeStep = 4;

// KWS normalization discards digits. Preserve complete numeric tokens here,
// including unsupported signs/fractions so they cannot become a different integer.
inline std::string normalize_volume_phrase(const std::string& raw) {
    SentencePieceTokenizer tokenizer;
    std::string out, words;
    auto add = [&](const std::string& s) { if (!s.empty()) { if (!out.empty()) out += ' '; out += s; } };
    auto flush = [&] { add(tokenizer.normalize_spoken_phrase(words)); words.clear(); };
    auto digit = [](char c) { return c >= '0' && c <= '9'; };
    for (size_t i = 0; i < raw.size();) {
        if (digit(raw[i]) || ((raw[i]=='-' || raw[i]=='+') && i+1<raw.size() && digit(raw[i+1]))) {
            flush(); const size_t start=i++;
            while (i<raw.size() && (digit(raw[i]) ||
                   ((raw[i]=='.' || raw[i]==',') && i+1<raw.size() && digit(raw[i+1])))) ++i;
            add(raw.substr(start,i-start));
        } else if(raw[i]=='-' || raw.compare(i,3,"−")==0 || raw.compare(i,3,"–")==0) {
            words += " минус "; i += raw[i]=='-'?1:3;
        } else if (raw[i]=='+') {
            words += " плюс "; ++i;
        } else if (raw[i]=='/' || ((raw[i]=='.' || raw[i]==',') &&
                  i+1<raw.size() && digit(raw[i+1]) &&
                  (!i || raw[i]=='.' || std::isspace(static_cast<unsigned char>(raw[i-1]))))) {
            // Preserve leading decimals and division before the speech tokenizer
            // discards punctuation (".5" must not become "5").
            words += " дробь "; ++i;
        } else if (raw.compare(i,2,"½")==0 || raw.compare(i,2,"¼")==0 || raw.compare(i,2,"¾")==0) {
            words += " дробь "; i+=2;
        } else if (raw[i]=='%') { words += " процентов "; ++i; }
        else words += raw[i++];
    }
    flush(); return out;
}
inline int volume_number_word(const std::string& word) {
    static const std::pair<const char*,int> numbers[] = {
        {"ноль",0},{"нуль",0},{"нуля",0},
        {"один",1},{"одна",1},{"одну",1},{"одного",1},{"одной",1},
        {"два",2},{"две",2},{"двух",2},{"три",3},{"трех",3},
        {"четыре",4},{"четырех",4},{"пять",5},{"пяти",5},
        {"шесть",6},{"шести",6},{"семь",7},{"семи",7},{"восемь",8},{"восьми",8},
        {"девять",9},{"девяти",9},{"десять",10},{"десяти",10},
        {"одиннадцать",11},{"одиннадцати",11},{"двенадцать",12},{"двенадцати",12},
        {"тринадцать",13},{"тринадцати",13},{"четырнадцать",14},{"четырнадцати",14},
        {"пятнадцать",15},{"пятнадцати",15},{"шестнадцать",16},{"шестнадцати",16},
        {"семнадцать",17},{"семнадцати",17},{"восемнадцать",18},{"восемнадцати",18},
        {"девятнадцать",19},{"девятнадцати",19},{"двадцать",20},{"двадцати",20},
        {"тридцать",30},{"тридцати",30},{"сорок",40},{"сорока",40},
        {"пятьдесят",50},{"пятидесяти",50},{"шестьдесят",60},{"шестидесяти",60},
        {"семьдесят",70},{"семидесяти",70},{"восемьдесят",80},{"восьмидесяти",80},
        {"девяносто",90},{"девяноста",90},{"сто",100},{"ста",100},
        {"двести",200},{"триста",300},{"четыреста",400},{"пятьсот",500},
        {"шестьсот",600},{"семьсот",700},{"восемьсот",800},{"девятьсот",900}
    };
    for (const auto& item:numbers) if(word==item.first) return item.second;
    return -1;
}
inline bool parse_volume_number(const std::vector<std::string>& words, int& number) {
    if(words.empty() || words.size()>2 || words.front().empty()) return false;
    const auto& first = words.front();
    if (first[0] >= '0' && first[0] <= '9') {
        if (words.size()!=1) return false;
        int value = 0;
        for (char c : first) {
            if (c<'0' || c>'9') return false;
            value = value*10 + (c-'0');
            if (value>100) return false; // reject before a long transcript can overflow
        }
        number = value;
        return true;
    }
    int value = volume_number_word(first);
    if (value<0 || value>100) return false;
    if (words.size()==2) {
        const int unit = volume_number_word(words[1]);
        if (value<20 || value>=100 || value%10!=0 || unit<1 || unit>9) return false;
        value += unit;
    }
    number = value;
    return true;
}
inline VolumeCommand parse_volume_command(const std::string& raw,const std::string& names,int default_step=kVoiceVolumeStep) {
    if (raw.find('"')!=std::string::npos || raw.find("«")!=std::string::npos ||
        raw.find("“")!=std::string::npos) return {};
    auto text=normalize_volume_phrase(raw);
    const auto name=recovery_wake_prefix(text,names);
    if(!name.empty()) text=text.size()==name.size()?"":text.substr(name.size()+1);
    std::vector<std::string> w;std::istringstream input(text);std::string word;
    while(input>>word)w.push_back(word);
    if(w.empty())return {};
    // Keep compound requests, stage-specific adjustments, questions and quoted
    // speech on the existing general tool path. Never execute only half a request.
    for(const auto& t:w) if(t=="не"||t=="потом"||t=="затем"||t=="и"||t=="скажи"||t=="расскажи"||
        t=="голоса"||t=="голос"||t=="бас"||t=="баса"||t=="сабвуфера"||t=="наушников"||
        t=="динамика"||t=="динамиков"||t=="телевизора"||t=="эквалайзер"||t=="какая"||t=="почему")return {};
    if(w.size()>1&&w[0]=="громкость"&&(w[1]=="сколько"||w[1]=="сейчас"))return {};
    auto pop=[&]{w.erase(w.begin());};
    if(w.front()=="пожалуйста")pop();
    if(!w.empty()&&w.back()=="пожалуйста")w.pop_back();
    if(!w.empty()&&w.front()=="а")pop();
    if(!w.empty()&&w.front()=="если")pop();
    if(w.empty())return {};
    // "Сделай, пожалуйста, потише" is commonly split at both commas.
    if (w.size() >= 3 && w[1] == "пожалуйста") w.erase(w.begin()+1);
    auto is_vol_noun = [](const std::string& t) {
        return t=="громкость"||t=="звук"||t=="громкости"||t=="звука";
    };
    auto is_vol_dir = [](const std::string& t) -> int {
        if (t=="громче"||t=="погромче"||t=="повыше") return 1;
        if (t=="тише"||t=="потише"||t=="пониже") return -1;
        return 0;
    };
    auto is_degree_mod = [](const std::string& t) {
        return t=="чуть"||t=="чуточку"||t=="немного"||t=="немножко"||t=="слегка"||t=="маленько";
    };
    // Strip optional mild qualifiers ("чуть погромче", "сделай звук немного тише")
    // without letting them change the relative step contract or mask trailing clauses.
    w.erase(std::remove_if(w.begin(), w.end(), is_degree_mod), w.end());
    if(w.empty())return {};
    int direction=0;bool verb=false,set=false,noun=false,music=false;
    if(w.front()=="сделай"||w.front()=="сделать"||w.front()=="поставь"||w.front()=="установи"||w.front()=="выстави") {verb=true;set=true;pop();}
    else if(w.front()=="увеличь"||w.front()=="прибавь"||w.front()=="добавь"||w.front()=="подними") {verb=true;direction=1;pop();}
    else if(w.front()=="уменьши"||w.front()=="убавь"||w.front()=="сбавь"||w.front()=="снизь"||w.front()=="понизь") {verb=true;direction=-1;pop();}
    if(!w.empty()&&is_vol_noun(w.front())){noun=true;pop();}
    if(!w.empty()&&(set||direction)&&(w.front()=="музыку"||w.front()=="колонку")){music=true;pop();}
    if(!w.empty()){
        int d = is_vol_dir(w.front());
        if (!d && (noun || music) && (w.front()=="побольше"||w.front()=="выше")) d = 1;
        else if (!d && (noun || music) && (w.front()=="поменьше"||w.front()=="ниже")) d = -1;
        if (d) {
            if(direction&&direction!=d)return {VolumeOperation::Clarify};
            direction=d;pop();
        } else if(music && !direction) return {};
    }
    // Accept natural inverted Russian orders such as "погромче сделай звук",
    // "тише сделай", "погромче сделай громкость", "звук сделай потише".
    if(!verb && (direction || noun || music) && !w.empty() && (w.front()=="сделай"||w.front()=="сделать"||w.front()=="поставь")) {
        verb=true;set=true;pop();
    }
    if(!noun&&!w.empty()&&is_vol_noun(w.front())){noun=true;pop();}
    if(!direction&&!w.empty()){
        int d = is_vol_dir(w.front());
        if (!d && (noun || music) && (w.front()=="побольше"||w.front()=="выше")) d = 1;
        else if (!d && (noun || music) && (w.front()=="поменьше"||w.front()=="ниже")) d = -1;
        if (d) {
            direction=d;pop();
        }
    }
    if(!verb && direction && !w.empty() && (w.front()=="сделай"||w.front()=="сделать"||w.front()=="поставь")) {
        verb=true;set=true;pop();
    }
    if(!noun&&!w.empty()&&is_vol_noun(w.front())){noun=true;pop();}
    if (!noun && direction && !w.empty() && (w.front()=="музыку"||w.front()=="колонку")) { music=true; pop(); }
    // Handle "побольше звука" / "поменьше громкости"
    if(!direction && !noun && w.size()>=2 && (w[0]=="побольше"||w[0]=="поменьше") && is_vol_noun(w[1])) {
        direction = (w[0]=="побольше") ? 1 : -1;
        noun = true;
        w.erase(w.begin(), w.begin()+2);
    }
    // Reject bare "повыше"/"пониже" when no volume noun or verb gives audio context.
    if(!noun && !music && !verb && direction &&
       (text.find("громче")==std::string::npos && text.find("тише")==std::string::npos)) return {};
    if(!noun&&!direction)return {};
    // A bare "добавь/убавь" without volume context is not a volume command.
    if(verb&&!noun&&!music&&text.find("громче")==std::string::npos&&text.find("тише")==std::string::npos&&
       text.find("повыше")==std::string::npos&&text.find("пониже")==std::string::npos)return {};
    const int clamped_step = std::clamp(default_step, 1, 30);
    if(w.empty())return direction?VolumeCommand{VolumeOperation::Relative,direction*clamped_step}:VolumeCommand{VolumeOperation::Clarify};
    // Multipliers and other non-percentage controls retain the general tool path.
    if(w.front()=="в" || w.front()=="наполовину" || w.front()=="максимум" || w.front()=="минимум")return {};
    bool to=false,by=false;
    if(w.front()=="до"){to=true;pop();}
    else if(w.front()=="на"){by=true;pop();}
    const bool percent = !w.empty() && (w.back()=="процент" || w.back()=="процента" || w.back()=="процентов");
    const bool points = !w.empty() && (w.back()=="пунктов" || w.back()=="пункта" || w.back()=="пункт");
    if (percent || points) w.pop_back();
    if (points) {
        if(!w.empty()&&(w.back()=="процентных"||w.back()=="процентный"))w.pop_back();
    }
    int amount=0;
    if(!parse_volume_number(w,amount)) {
        // Only quantity ambiguities belong here. Unmatched descriptive clauses
        // (e.g. another output device) must retain the general assistant path.
        for(const auto& t:w) {
            const bool numeric=!t.empty() && (std::isdigit(static_cast<unsigned char>(t[0]))||t[0]=='-'||t[0]=='+');
            if(!numeric && volume_number_word(t)<0 && t!="или" && t!="либо" && t!="минус" && t!="плюс" &&
               t!="процентных" && t!="процентный" && t!="процентов" && t!="процента" && t!="процент" &&
               t!="дробь" && t!="запятая" && t!="точка" && t!="целая" && t!="десятая" && t!="сотая" &&
               t!="тысяча" && t!="тысячу" && t!="тысяч" && t!="тысячи" &&
               t!="полтора" && t!="половина" && t!="с" && t!="половиной" && t!="целых" && t!="десятых" &&
               t!="сотых" && t!="сколько" && t!="то" && t!="примерно" && t!="около" && t!="от" && t!="до")return {};
        }
        return {VolumeOperation::Clarify};
    }
    if(direction&&!to&&!by)return {VolumeOperation::Clarify};
    if (direction && !to) return {VolumeOperation::Relative, direction * amount};
    // An unqualified absolute level uses the ten-position scale. Explicit units,
    // relative movements and already converted percentages retain their values.
    if (!percent && !points && amount >= 1 && amount <= 10) amount *= 10;
    return {VolumeOperation::Absolute, amount};
}
inline bool mentions_alarm_volume(const std::string& text) {
    const auto normalized = normalize_volume_phrase(text);
    return normalized.find("будильник") != std::string::npos &&
        (normalized.find("громк") != std::string::npos || normalized.find("тиш") != std::string::npos ||
         normalized.find("громче") != std::string::npos || normalized.find("звук") != std::string::npos);
}

// Reuse the normal command parser only for an unambiguous absolute alarm volume.
// Never let a relative command change the speaker's main volume by accident.
inline VolumeCommand parse_alarm_volume_command(const std::string& raw, const std::string& names) {
    if (raw.find('"')!=std::string::npos || raw.find("«")!=std::string::npos ||
        raw.find("“")!=std::string::npos) return {};
    auto text = normalize_volume_phrase(raw);
    for (const std::string& phrase : {std::string("громкость будильника"), std::string("громкость будильников"),
                                      std::string("громкость на будильнике"), std::string("громкость для будильника")}) {
        auto pos = text.find(phrase);
        if (pos == std::string::npos) continue;
        text.replace(pos, phrase.size(), "громкость");
        const auto cmd = parse_volume_command(text, names);
        if (cmd.operation == VolumeOperation::Absolute && cmd.amount > 0) return cmd;
        return {};
    }
    return {};
}

inline json::Value volume_command_args(const VolumeCommand& command) {
    auto args=json::Value::make_obj();
    if(command.operation==VolumeOperation::Absolute) args["percent"]=json::Value::make_int(command.amount);
    if(command.operation==VolumeOperation::Relative) args["deltaPercent"]=json::Value::make_int(command.amount);
    return args;
}
} // namespace openstation
