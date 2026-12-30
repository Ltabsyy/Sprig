// SPDX-License-Identifier: MIT
#include "app.hpp"
#include "branding.hpp"
#include <algorithm>
#include <cmath>

namespace sprig {

void Sprig::setSettingsPage(bool show){
    if(inSettings==show) return;
    // Keep the underlying album, active tab and any edit session intact.
    inSettings=show;
    hovered.clear();
    treeHot.clear();
    pathMenu={};
    lastClick=0;
}

void Sprig::settingsPage(Ui& u){
    const float space=width-rail;
    frame.controls={rail+12,12,36,36};
    button(u,"settings.back","back","",rail+12,12,36,36,[this]{setSettingsPage(false);});
    hint(u,"settings.back","返回");
    label(u,"settings.title","设置",rail+56,0,120,60,19,theme.ink,600);
    box(u,"settings.rule",rail,59,space,1,theme.line);

    // Adapt the row spacing to fit the whole page down to the minimum window.
    const float scale=std::clamp((height-485)/230,0.f,1.f);
    const float w=std::min(720.f,space-2*albumPadding());
    const float x=std::round(rail+(space-w)/2),end=x+w-20;
    const float gap=10+std::round(17*scale),heading=28+std::round(8*scale);
    const float row=48+std::round(24*scale),top=60+gap+heading;
    const float textX=x+54;
    auto section=[&](const string& id,const string& title,float y,float h){
        label(u,id+".title",title,x,y-heading,w,heading-5,16,theme.ink,600);
        u.rect(id).position(x,y).size(w,h).radius(12).color(theme.surface).border(1,theme.line).build();
    };
    section("preferences","相册浏览",top,5*row);
    auto describe=[&](const string& id,const string& glyph,const string& title,const string& note,float center){
        icon(u,id+".icon",glyph,x+19,center-10,20,theme.green);
        label(u,id+".title",title,textX,center-21,w-144,22,14,theme.ink,550);
        label(u,id+".note",note,textX,center+1,w-144,20,13,theme.gray);
    };
    auto toggle=[&](int i,const string& id,const string& glyph,const string& title,
                    const string& note,bool enabled,Action change){
        const float y=top+i*row,center=y+row/2;
        auto fill=buttonFill(Normal);
        u.rect(id).position(x+4,y+2).size(w-8,row-4).radius(8)
            .states(fill.resting,fill.hover,fill.pressed)
            .accessibleName(title+(enabled?"，已开启":"，已关闭")).onClick(std::move(change)).build();
        describe(id,glyph,title,note,center);
        box(u,id+".track",end-40,center-11,40,22,enabled?theme.primary:theme.track,11);
        box(u,id+".knob",end-(enabled?19:37),center-8,16,16,white,8);
        box(u,id+".line",textX,y+row,end-textX,1,theme.line);
    };
    toggle(0,"sidebar.tree","folder","侧栏文件树","点击相册右侧的箭头，展开或收起子文件夹，保留当前视图",
           prefs.sidebarTree,[this]{toggleSidebarTree();});
    toggle(1,"names","caption","显示文件名","在缩略图下方显示图片的文件名",
           prefs.showNames,[this]{prefs.showNames=!prefs.showNames;saveSettings();});
    toggle(2,"group","date","智能日期分组","按修改时间排序时，根据照片密度调整日期分组",
           prefs.grouped,[this]{prefs.grouped=!prefs.grouped;saveSettings();});
    toggle(3,"timeline","timeline","显示时间轴","按修改时间排序时，在相册右侧显示时间刻度",
           prefs.timeline,[this]{prefs.timeline=!prefs.timeline;saveSettings();});

    const auto sizing=GridSize::fit(space-2*albumPadding()-timelineWidth(),prefs.tile,dpi);
    const float center=top+4.5f*row;
    describe("size.pref","grid","缩略图大小",to_string(prefs.tile)+" px  ·  每行 "+to_string(sizing.columns)+" 张",center);
    const float track=std::min(166.f,w-320);
    if(track>=70){
        slider(u,"settings.size",end-110-track,center,track,(prefs.tile-32)/352.f,
            [this](float v){changeTile(32+int(std::round(352*v)));});
        u.find("settings.size")->onRelease=[this](auto&,auto&){saveSettings();};
    }
    button(u,"default","","恢复默认",end-84,center-17,84,34,[this]{changeTile(198);saveSettings();},Soft);

    const float about=top+5*row+gap+heading,h=96+std::round(24*scale);
    section("about","关于",about,h);
    const float mid=about+h/2,left=x+78;
    artwork(u,"about.logo",logo,x+19,mid-21,42);
    label(u,"about.name",string("枝头 Sprig  ")+version,left,mid-39,w-96,24,16,theme.ink,600);
    label(u,"about.license","MIT License    ·    EUI-NEO",left,mid-14,w-96,22,13,theme.gray);
    label(u,"authors","Janwrice (Jws)    ·    Ltabsyy    ·    ChatGPT",left,mid+9,w-96,22,13,theme.gray);
    static const string repository="github.com/Janwrice/Sprig";
    const float linkW=measure(repository,13)+22;
    const float linkY=mid-40;
    label(u,"link.title",repository,end-linkW,linkY,linkW-18,28,13,theme.green);
    icon(u,"link.icon","external",end-16,linkY+6,16,theme.green);
    u.rect("link").position(end-linkW,linkY).size(linkW,28).color(clear)
        .accessibleName(repository).onClick([]{eui::platform::openUrl("https://"+repository);}).build();
}
} // namespace sprig
