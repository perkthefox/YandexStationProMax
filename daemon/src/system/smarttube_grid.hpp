#pragma once
#include "system/tv_app_policy.hpp"
#include <string_view>

namespace openstation::tvapp {

// This SmartTube build exposes no accessibility root on its search page.
// Only the exact Leanback video row is navigable. Never derive a tap from
// child-local coordinates or synthesize an OK on a dialog/other activity.
inline bool smarttube_search(const std::string& window) {
    constexpr auto activity="/com.liskovsoft.smartyoutubetv2.tv.ui.search.tags.SearchTagsActivity";
    return window==std::string("org.smarttube.stable")+activity ||
           window==std::string("org.smarttube.beta")+activity;
}
inline Screen smarttube_row(const std::string& dump, const std::string& window) {
    if (!smarttube_search(window) || dump.find("ACTIVITY "+window+" ")==dump.npos) return {};
    constexpr std::string_view card="com.liskovsoft.smartyoutubetv2.tv.presenter.VideoCardPresenter$1{";
    constexpr std::string_view grid="androidx.leanback.widget.HorizontalGridView{";
    Screen result;
    std::vector<Item> items;
    std::string_view body(dump);
    int width=0, prev=-1;
    auto finish=[&]() {
        auto focus=std::count_if(items.begin(),items.end(),[](const auto& i){return i.focused;});
        if (focus>1 || (focus && result.readable)) return false;
        if (focus) {
            result.items=std::move(items);
            result.readable=true;
            result.video_row=true;
        }
        items.clear();
        return true;
    };
    while (!body.empty()) {
        auto nl=body.find('\n');
        auto line=body.substr(0,nl);
        body.remove_prefix(nl==body.npos ? body.size() : nl+1);
        auto start=line.find_first_not_of(" \t");
        if (start==line.npos) continue;
        line.remove_prefix(start);
        const bool row=line.substr(0,grid.size())==grid;
        if (!row && line.substr(0,card.size())!=card) continue;
        if (line.size()>480) return {};
        const auto token=line.substr(row?grid.size():card.size());
        char id[17]{},flags[16]{},state[16]{};
        int l,t,r,b;
        if (std::sscanf(std::string(token).c_str(),"%16[0-9a-f] %15s %15s %6d,%6d-%6d,%6d",
                id,flags,state,&l,&t,&r,&b)!=7 || l>=r || t>=b || r>16384 || b>16384) return {};
        if (row) {
            if (!finish()) return {};
            prev=-1;
            width=flags[0]=='V' && line.find("app:id/row_content}")!=line.npos ? r-l : 0;
            continue;
        }
        if (!width || r<=0 || l>=width) continue;
        if (l<0 || r>width || l<=prev || items.size()>=12 || std::string_view(flags).substr(0,3)!="VFE" ||
            std::string_view(flags).find('C')==std::string_view::npos) {
            if (state[1]=='F') return {};
            continue;
        }
        prev=l;
        Item item;
        item.enabled=true;
        item.role="video";
        item.interactive=true;
        item.focused=state[1]=='F';
        item.video_token=id;
        item.text="Ролик "+std::to_string(items.size()+1);
        items.push_back(std::move(item));
    }
    if (!finish()) return {};
    return result;
}
} // namespace openstation::tvapp
