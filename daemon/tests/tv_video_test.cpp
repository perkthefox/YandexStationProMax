#include "system/tv_video.hpp"
#include "system/smarttube_grid.hpp"
#include <cassert>

int main() {
    using namespace openstation;
    using namespace openstation::tv_video;
    Value apps;
    assert(json::Parser::parse(R"([{"package":"com.google.android.youtube.tv"},{"package":"org.smarttube.beta"},{"package":"org.smarttube.stable"}])",apps));
    assert(select(apps,"YouTube")=="org.smarttube.stable");
    assert(select(apps,"ютуб")=="org.smarttube.stable");
    assert(select(apps,"смарт тюб")=="org.smarttube.stable");
    assert(select(apps,"org.smarttube.beta")=="org.smarttube.beta");
    assert(select(apps,"com.google.android.youtube.tv")=="com.google.android.youtube.tv");
    assert(select(apps,"YouTube Music").empty() && !target("Musical YouTube"));
    apps.arr_val.resize(1);
    assert(select(apps,"SmartTube").empty());
    assert(select(apps,"YouTube")=="com.google.android.youtube.tv");

    std::string sample =
        "Row: 0 _id=42, suggest_text_1=Дом, часть 7, suggest_text_2=Канал • 12 просмотров, suggest_result_card_image=https://i.ytimg.com/vi/Hijk02aE_q-/hqdefault.jpg, suggest_content_type=NULL, suggest_intent_data_id=42\n"
        "Row: 1 _id=43, suggest_text_1=Дом, часть 8, suggest_text_2=Канал • 13 просмотров, suggest_result_card_image=https://i.ytimg.com/vi_webp/Hijk03aE_q-/hqdefault.webp, suggest_content_type=NULL\n"
        "Row: 2 _id=44, suggest_text_1=Другой, suggest_text_2=foo, suggest_result_card_image=https://i.ytimg.com.invalid/vi/Hijk04aE_q-/img, suggest_content_type=NULL\n";
    auto results=suggestions(sample);
    assert(results.size()==2 && results[0].title=="Дом, часть 7" && results[0].author=="Канал");
    assert(results[0].id=="Hijk02aE_q-" && results[1].id=="Hijk03aE_q-");
    assert(youtube::choose("дом часть 8",results).id==results[1].id);
    assert(youtube::choose("дом часть 9",results).id.empty());
    assert(thumbnail_id("https://i.ytimg.com/vi/Abcdefghijk0/x").empty());
    assert(thumbnail_id("https://i.ytimg.com/vi/Abcd!fghijk/x").empty());
    assert(suggestions("No result found.\n").empty());

    ExternalMediaSession active;
    active.package="org.smarttube.stable";
    active.playing=true;
    active.title="Дом";
    active.artist="часть 7";
    assert(verified(active,active.package,results[0]));
    assert(!verified(active,active.package,results[1]));
    assert(!verified(active,"background.pkg",results[0]));
    assert(!verified(active,active.package,{"Hijk02aE_q-","",""}));
    assert(!verified(active,active.package,results[0],results[1].id));
    auto silent=active;
    silent.title.clear();
    assert(verified(silent,silent.package,results[0],results[0].id));
    assert(!verified(silent,silent.package,results[0],results[1].id));
    silent.playing=false;
    assert(!verified(silent,silent.package,results[0],results[0].id));
    auto after=active;
    after.playing=false;
    after.buffering=true;
    assert(!verified(after,after.package,results[0]));
    assert(!reached("pause",active,after));
    after.buffering=false;
    after.paused=true;
    assert(reached("pause",active,after));
    assert(reached("resume",after,active));
    assert(!reached("next",active,active));
    after.position_ms=12000;
    assert(reached("seek",active,after,12000));
    assert(!reached("seek",active,after,5000));
    after.package="unrelated";
    assert(!reached("pause",active,after));
    assert(!reached("stop",active,after));
    assert(!media_action("external"));
    const std::string win="org.smarttube.stable/com.liskovsoft.smartyoutubetv2.tv.ui.search.tags.SearchTagsActivity";
    const auto grid="  ACTIVITY "+win+" 123 pid=300\n"+R"(  View Hierarchy:
        androidx.leanback.widget.HorizontalGridView{d474db7 VFE...... .....A.. 0,0-1920,507 #7f0a0277 app:id/row_content}
          com.liskovsoft.smartyoutubetv2.tv.presenter.VideoCardPresenter$1{b3baf9f VFE...CL. .....A.. 112,32-513,451}
          com.liskovsoft.smartyoutubetv2.tv.presenter.VideoCardPresenter$1{b403708 VFE...CL. .FS..A.. 543,32-944,451}
          com.liskovsoft.smartyoutubetv2.tv.presenter.VideoCardPresenter$1{b403709 VFE...CL. .....A.. 1820,32-2220,451}
    )";
    const auto row=tvapp::smarttube_row(grid,win);
    assert(row.video_row && row.items.size()==2);
    assert(row.focused() && row.focused()==row.unique("Ролик 2"));
    assert(!row.unique("Ролик 3"));
    assert(!tvapp::smarttube_row(grid,"org.smarttube.stable/.Login").readable);
    assert(!tvapp::smarttube_row(grid+grid,win).readable);
    assert(!tvapp::smarttube_row(grid.substr(0,grid.find("b403708")),win).readable);
}
