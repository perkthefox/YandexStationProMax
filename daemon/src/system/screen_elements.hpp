#pragma once
#include "system/tv_app_policy.hpp"
#include "utils/json_min.hpp"
#include <chrono>
#include <optional>

namespace openstation::tvapp {

// A reference only names a visible control in one previously inspected layout.
// No model-provided screen coordinates, app paths or shell arguments are used.
inline bool pointable(const Item& i) {
    return i.interactive && i.enabled && !i.blocked() && !i.editor &&
           ((i.x>=0 && i.y>=0) || !i.video_token.empty()) &&
           valid_text(i.display_label()) && i.display_label().size()<=150;
}

inline bool same_item(const Item& a,const Item& b,bool focus=true) {
    return a.role==b.role && a.interactive==b.interactive && a.enabled==b.enabled &&
        a.editor==b.editor && a.blocked()==b.blocked() && a.text==b.text && a.description==b.description &&
        (a.video_token.empty() ? (b.video_token.empty() && a.x==b.x && a.y==b.y && a.bounds==b.bounds)
                               : a.video_token==b.video_token) && (!focus || a.focused==b.focused);
}
inline bool same_screen(const Screen& a,const Screen& b) {
    if (a.secret || b.secret || !a.readable || !b.readable || a.section!=b.section ||
        a.video_row!=b.video_row || a.revision!=b.revision || a.items.size()!=b.items.size()) return false;
    for (size_t i=0;i<a.items.size();++i)
        if (!same_item(a.items[i],b.items[i])) return false;
    return true;
}

inline const Item* locate(const Screen& screen,const Item& wanted) {
    const Item* found=nullptr;
    for (const auto& item:screen.items) {
        if (!pointable(item)) continue;
        if (!wanted.video_token.empty() ? item.video_token!=wanted.video_token :
            (wanted.role!=item.role || item.text!=wanted.text || item.description!=wanted.description ||
             std::abs(item.x-wanted.x)>18 || std::abs(item.y-wanted.y)>18)) continue;
        if (found) return nullptr;
        found=&item;
    }
    return found;
}

inline std::string direction_to(const Item& from,const Item& to) {
    const int dx=to.x-from.x,dy=to.y-from.y;
    if (from.x<0 || from.y<0 || to.x<0 || to.y<0) return {};
    if (std::abs(dy)>36 && (to.role!=from.role || std::abs(dy)>std::abs(dx))) return dy>0?"down":"up";
    if (std::abs(dx)>12) return dx>0?"right":"left";
    if (std::abs(dy)>12) return dy>0?"down":"up";
    return {};
}

// Retain only a small, short lived map. Sensitive or editable text never
// enters the map; private screens invalidate the entire previous view.
class Elements {
    using Clock=std::chrono::steady_clock;
    using Value=json::Value;
    uint64_t generation_=0;
    Clock::time_point expiry_{};
    std::string window_,section_;
    int64_t revision_=0;
    struct Entry {size_t index; Item item;};
    std::vector<Entry> controls_;
    size_t count_ = 0;
    std::string ref(size_t n) const {
        return "e"+std::to_string(generation_)+"-"+std::to_string(n+1);
    }
    static bool eligible(const Screen& s) {return s.readable && !s.secret && !s.visible_widget_id;}
public:
    void clear() {
        window_.clear();
        controls_.clear();
        expiry_={};
    }
    void publish(Value& result,const Screen& screen,const std::string& window,
                 Clock::time_point now=Clock::now()) {
        clear();
        if (!eligible(screen) || window.empty() || sensitive_window(window)) return;
        ++generation_;
        window_=window;
        count_=screen.items.size();
        section_=screen.section;
        revision_=screen.revision;
        expiry_=now+std::chrono::seconds(45);
        if (!screen.section.empty()) result["screen"]=Value::make_str(screen.section);
        auto items=Value::make_arr();
        size_t bytes=0;
        for (size_t i=0;i<screen.items.size();++i) {
            const auto& item=screen.items[i];
            if (!pointable(item)) continue;
            auto el=Value::make_obj();
            el["ref"]=Value::make_str(ref(controls_.size()));
            el["label"]=Value::make_str(item.display_label());
            el["role"]=Value::make_str(item.role.empty()?"button":item.role);
            if (item.focused) el["focused"]=Value::make_bool(true);
            if (item.x>=0 && item.y>=0) {
                el["x"]=Value::make_int(item.x);
                el["y"]=Value::make_int(item.y);
                if (item.bounds[2]>item.bounds[0] && item.bounds[3]>item.bounds[1]) {
                    for (int p : item.bounds) el["bounds"].push(Value::make_int(p));
                }
            } else if (screen.video_row) el["column"]=Value::make_int(i+1);
            bytes+=el.dump(-1).size();
            if (bytes>8000 || items.arr_val.size()>=36) {
                result["moreElements"]=Value::make_bool(true);
                break;
            }
            controls_.push_back({i,item});
            items.push(std::move(el));
        }
        if (!items.arr_val.empty()) {
            result["elements"]=std::move(items);
            const auto* focus=screen.focused();
            if (focus && !focus->editor && (screen.video_row || focus->x>=0))
                result["availableActions"].push(Value::make_str("focus"));
            if (result["selectableLabels"].arr_val.empty())
                result["availableActions"].push(Value::make_str("select"));
        }
    }

    const Item* resolve(const std::string& token,const Screen& current,const std::string& window,
                        Clock::time_point now=Clock::now()) const {
        if (!eligible(current) || now>=expiry_ || window.empty() || window!=window_ ||
            current.section!=section_ || current.revision!=revision_ || current.items.size()!=count_) return nullptr;
        const Item* selected=nullptr;
        size_t n=0;
        for (size_t i=0;i<current.items.size();++i) {
            if (!pointable(current.items[i])) continue;
            if (n>=controls_.size()) break;
            const auto& entry=controls_[n];
            if (entry.index!=i || !same_item(entry.item,current.items[i])) return nullptr;
            if (ref(n)==token) selected=&current.items[i];
            ++n;
        }
        return n==controls_.size()?selected:nullptr;
    }
};
} // namespace openstation::tvapp
