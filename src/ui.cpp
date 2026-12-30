// SPDX-License-Identifier: MIT
#include "app.hpp"
#include "branding.hpp"
#include "platform.hpp"
#include "components/input.h"
#include <array>
#include <cmath>

namespace sprig {
namespace {
std::unordered_map<string,Texture> iconTextures;
}

Sprig::~Sprig(){
    prefs.save(fs::u8path(options.profile));
    iconTextures.clear();
}
void box(Ui& u,const string& id,float x,float y,float w,float h,Color c,float r){
    if(w>0&&h>0) u.rect(id).position(x,y).size(w,h).color(c).radius(r).build();
}
// FreeType in EUI sizes the full ascender/descender box. Use consistent
// visual sizes for the UI labels and for measuring truncation boundaries.
static const string& typeface(int weight){
    static const string bold=boldFont(),normal;
    return weight>=550?bold:normal;
}
float measure(const string& text,float size,int weight){
    float scale=scaleFactor();
    return core::TextPrimitive::measureTextWidth(text,typeface(weight),size*1.25f*scale,weight)/scale;
}
vector<string> wrapText(const string& s,float width){
    vector<string> lines;
    if(measure(s,13)<=width+2 && s.find('\n')==string::npos) return {s};
    // Prefer directory, word and time-zone boundaries for long values.
    auto metrics=core::TextPrimitive::measureTextMetrics(s,{},13*1.25f*scaleFactor());
    const auto& bytes=metrics.byteIndices;
    const auto& pos=metrics.caretX;
    if(bytes.size()<2 || pos.size()!=bytes.size()) return {s};
    size_t begin=0;
    while(begin+1<bytes.size()){
        size_t next=begin+1,split=0;
        while(next+1<bytes.size() && pos[next+1]-pos[begin]<=width*scaleFactor()){
            char prev=s[bytes[next]-1];
            if(prev=='\\' || prev=='/' || prev==' ') split=next;
            if(prev=='\n') break;
            ++next;
        }
        if(next+1<bytes.size() && split>begin) next=split;
        lines.push_back(s.substr(bytes[begin],bytes[next]-bytes[begin]));
        begin=next;
    }
    return lines;
}
void label(Ui& u,const string& id,const string& text,float x,float y,float w,float h,float size,Color c,int weight,Align a){
    if(w<=0 || text.empty()) return;
    u.text(id).position(x,y).size(w,h).text(text).fontFamily(typeface(weight)).fontSize(size*1.25f).fontWeight(weight)
        .color(c).verticalAlign(eui::VerticalAlign::Center).horizontalAlign(a)
        .maxWidth(w).maxLines(1).overflow(eui::overflow::Ellipsis).build();
}
void artwork(Ui& u,const string& id,const string& svg,float x,float y,float size,Color tint){
    // Match the image and its origin to physical pixels. EUI's generic inline
    // SVG path uses a fixed raster resolution for every destination size.
    const float dpi=scaleFactor();
    const int pixels=std::max(1,int(std::round(size*dpi)));
    auto& texture=iconTextures[to_string(pixels)+svg];
    if(!texture) texture=upload(renderIcon(svg,std::min(pixels,768)));
    if(!texture) return;
    u.image(id).position(std::round(x*dpi)/dpi,std::round(y*dpi)/dpi)
        .size(pixels/dpi,pixels/dpi).texture(texture).fit(eui::ImageFit::Stretch).tint(tint).build();
}
void icon(Ui& u,const string& id,const string& name,float x,float y,float size,Color color){
    static const std::unordered_map<string,string> glyphs={
        {"grid","M3 3h7v7H3z M14 3h7v7h-7z M3 14h7v7H3z M14 14h7v7h-7z"},
        {"heart","M12 21L3.5 12.5C-2.2 6.4 6.5 -1.9 12 5C17.5 -1.9 26.2 6.4 20.5 12.5Z"},
        {"folder","M2 7V5Q2 3 4 3H10L13 6H20Q22 6 22 8V18Q22 20 20 20H4Q2 20 2 18Z M2 9H22"},
        {"folder.add","M2 7V5Q2 3 4 3H10L13 6H20Q22 6 22 8V18Q22 20 20 20H4Q2 20 2 18Z M12 10v7M8.5 13.5h7"},
        {"folder.open","M3 17V5Q3 3 5 3H10L13 6H19Q21 6 21 8 M3 20L6 10H23L20 20Z"},
        {"hide","M3 3l18 18M9 5.5Q17 3 22 12Q21 14 19 16M6 7Q3 9 2 12Q8 22 17 18M9 10A3.6 3.6 0 0 0 14 15"},
        {"stack","M2 7l10-5 10 5-10 5Z M2 12l10 5 10-5M2 17l10 5 10-5"},
        {"remove","M22 12A10 10 0 1 1 2 12A10 10 0 1 1 22 12M7 12h10"},
        {"image","M5 3H19Q21 3 21 5V19Q21 21 19 21H5Q3 21 3 19V5Q3 3 5 3Z M3 16L9 10L19.5 20.5 M17 7.5A1.5 1.5 0 1 0 14 7.5A1.5 1.5 0 1 0 17 7.5Z"},
        {"settings","M3 6h3m4 0h11M3 12h11m4 0h3M3 18h5m4 0h9M10 6a2 2 0 1 0-4 0a2 2 0 1 0 4 0M18 12a2 2 0 1 0-4 0a2 2 0 1 0 4 0M12 18a2 2 0 1 0-4 0a2 2 0 1 0 4 0"},
        {"side","M3 4h18v16H3z M9 4v16"},
        {"timeline","M6 4v16M6 6h5M6 12h5M6 18h5M14 6h6M14 12h3M14 18h6"},
        {"external","M6 18L18 6M7 6h11v11"},
        {"search","M17 10a7 7 0 1 0-14 0a7 7 0 1 0 14 0M15 15l6 6"},
        {"sun","M17 12a5 5 0 1 0-10 0a5 5 0 1 0 10 0M12 1v3M12 20v3M1 12h3M20 12h3M4.2 4.2l2.2 2.2M17.6 17.6l2.2 2.2M4.2 19.8l2.2-2.2M17.6 6.4l2.2-2.2"},
        {"moon","M21 14.2A9.3 9.3 0 0 1 9.8 3A9.3 9.3 0 1 0 21 14.2Z"},
        {"ascending","M7 20V4M2.5 8.5L7 4l4.5 4.5M13 19h9M13 14h6M13 9h3"},
        {"descending","M7 4v16M2.5 15.5L7 20l4.5-4.5M13 5h9M13 10h6M13 15h3"},
        {"name","M4 5h16v4M12 5v15M8 20h8M4 5v4"},
        {"caption","M3 3h18v13H3zM6 21h12M3 13l6-6 5 5 3-3 4 4"},
        {"plus","M4 12h16M12 4v16"},{"minus","M4 12h16"},{"close","M5 5l14 14M5 19L19 5"},
        {"back","M20 12H4M11 5L4 12l7 7"},{"left","M15 5L8 12l7 7"},{"right","M9 5l7 7-7 7"},
        {"down","M5 9l7 7 7-7"},{"rotate","M20 3v6h-6M20 9a8.5 8.5 0 1 0 0 6"},
        {"refresh","M21 3v6h-6M3 21v-6h6M3.8 9A8.6 8.6 0 0 1 20 8M20.2 15A8.6 8.6 0 0 1 4 16"},
        {"fit","M3 9V4H8M16 4H21V9M3 15V20H8M16 20H21V15M8 9h8v6H8Z"},
        {"fullscreen","M14 3h7v7M21 3l-8 8M10 21H3v-7M3 21l8-8"},
        {"info","M21.5 12a9.5 9.5 0 1 0 -19 0a9.5 9.5 0 1 0 19 0M12 11v6M12 7v.5"},
        {"pen","M3 21l1-5L17 3q1-1 2 0l2 2q1 1 0 2L8 20Z M15 5l4 4"},
        {"move","M12 2v20M2 12h20M9 5l3-3 3 3M9 19l3 3 3-3M5 9l-3 3 3 3M19 9l3 3-3 3"},
        {"crop","M6 2v16h16M2 6h16v16"},
        {"undo","M9 5L3 11L9 17M3 11h12q6 0 6 7"},{"redo","M15 5l6 6-6 6M21 11H9q-6 0-6 7"},
        {"check","M4 12l5 5L20 6"},{"pause","M8 5v14M16 5v14"},{"play","M7 4l12 8-12 8z"},
        {"date","M3 5h18v16H3z M3 10h18 M8 3v4 M16 3v4 M8 15h3"}
    };
    auto i=glyphs.find(name=="love"?"heart":name);
    if(i==glyphs.end()) return;
    string svg=R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" width="24" height="24"><path stroke="white" stroke-width=")";
    svg+="2";
    svg+=R"(" stroke-linecap="round" stroke-linejoin="round" fill=")";
    svg+=(name=="love"?"white":"none");
    svg+="\" d=\""+i->second+"\"/></svg>";
    artwork(u,id,svg,x,y,size,color);
}
ButtonFill buttonFill(Style style){
    if(style==Primary || style==Danger){
        const auto bg=style==Primary?theme.primary:theme.danger;
        return {bg,eui::mixColor(bg,rgb(0),.055f),eui::mixColor(bg,rgb(0),.12f)};
    }
    if(style==Selected || style==Soft){
        const auto bg=style==Selected?theme.mint:theme.paper;
        return {bg,eui::mixColor(bg,theme.green,.045f),eui::mixColor(bg,theme.green,.095f)};
    }
    // EUI interpolates straight RGBA. Fade a single tint so a transparent
    // control never passes through gray on its way to the hover color.
    const auto tint=style==QuietDanger?theme.red:theme.green;
    return {alpha(tint,0),alpha(tint,.065f),alpha(tint,.12f)};
}
void button(Ui& u,const string& id,const string& glyph,const string& text,float x,float y,float w,float h,Action click,Style style,Align align){
    const bool solid=style==Primary || style==Danger,disabled=style==Disabled;
    Color fg=solid?white:style==Selected?theme.green:style==QuietDanger?theme.red:
             disabled?eui::mixColor(theme.surface,theme.ink,.32f):theme.ink;
    const auto fill=buttonFill(style);
    auto target=u.rect(id);
    target.position(x,y).size(w,h).radius(std::min(9.f,h*.3f));
    if(disabled) target.color(clear).disabled();
    else target.states(fill.resting,fill.hover,fill.pressed).onClick(std::move(click));
    if(!text.empty()) target.accessibleName(text);
    target.build();

    const int weight=style==Normal?400:550;
    if(glyph.empty()){
        label(u,id+".t",text,x+2,y,w-4,h,14,fg,weight,Align::Center);
    } else if(text.empty()){
        icon(u,id+".i",glyph,x+(w-18)/2,y+(h-18)/2,18,fg);
    } else {
        // Center the icon, gap and measured label together. Navigation rows
        // share a fixed leading inset so that all labels line up.
        const float spacing=w<72?5.f:7.f;
        const float inset=align==Align::Left?11.f:std::max(3.f,(w-18-spacing-measure(text,14,weight))/2);
        icon(u,id+".i",glyph,x+inset,y+(h-18)/2,18,fg);
        label(u,id+".t",text,x+inset+18+spacing,y,w-inset-18-spacing-2,h,14,fg,weight);
    }
}
components::InputStyle inputStyle(){
    components::InputStyle style;
    style.background=theme.paper; style.focused=theme.surface; style.border=theme.line;
    style.focusBorder=style.cursor=theme.green; style.text=theme.ink; style.placeholder=theme.gray;
    style.shadow={}; style.radius=9;
    return style;
}
void Sprig::hover(const string& id,bool over){
    if(over){hovered=id;hoverSince=now();}
    else if(hovered==id) hovered.clear();
}
void Sprig::hint(Ui& u,const string& source,const string& text){
    auto node=u.find(source);
    if(!node || node->disabled) return;
    node->accessibleName=text;
    node->onHoverChanged=[this,source](bool over){hover(source,over);};
    if(hovered==source) showHint(u,text,node->x+node->width.value/2,node->y,node->y+node->height.value);
}
void Sprig::showHint(Ui& u,const string& text,float center,float top,float bottom,bool beside){
    if(modal!=Modal::None || text.empty()) return;
    if(now()-hoverSince<.45){
        u.rect("hint.wait."+hovered).size(1,1).color(clear).onTimer(.45f,[]{app::requestUpdate();}).build();
        return;
    }
    const float h=30, gap=7, left=beside?center+gap:8;
    const float w=std::min(width-left-8,measure(text,13)+22);
    const float x=beside?left:std::clamp(center-w/2,8.f,std::max(8.f,width-w-8));
    float y=beside?(top+bottom-h)/2:bottom+gap;
    if(y+h+6>height) y=top-gap-h;
    if(y<6 || w<24) return;
    u.stack("hint").position(x,y).size(w,h).zIndex(20).content([&]{
        u.rect("hint.bg").size(w,h).radius(7).color(theme.surface).border(1,theme.track).build();
        label(u,"hint.text",text,9,0,w-18,h,13,theme.ink,400,Align::Center);
    }).build();
}
void slider(Ui& u,const string& id,float x,float y,float w,float value,std::function<void(float)> change){
    box(u,id+".rail",x,y-1.5f,w,3,theme.track,1.5f);
    box(u,id+".fill",x,y-1.5f,value*w,3,theme.green,1.5f);
    box(u,id+".thumb",x+value*w-6,y-6,12,12,theme.green,6);
    auto set=[=](double px){change(std::clamp((float(px)/scaleFactor()-x)/w,0.f,1.f));};
    u.rect(id).position(x-6,y-13).size(w+12,26).color(clear)
        .onPress([set](auto& e,auto&){set(e.x);}).onDrag([set](auto& e){set(e.x);}).build();
}
float wheel(const core::ScrollEvent& e,float step){
    return float(e.pixelY!=0?e.pixelY/scaleFactor():e.y*step);
}
void Sprig::compose(Ui& u,const eui::Screen& s){
    if(frame.lostMonitor()) fullscreen(false);
    if(!frame.fullscreen()) windowLimits();
    theme=prefs.dark?darkPalette:lightPalette;
    if(dpi!=scaleFactor()) iconTextures.clear();
    width=s.width; height=s.height; dpi=scaleFactor();
    const auto exclusions=library.exclusionRevision;
    if(library.poll()){
        if(!library.message.empty()) notice(library.message);
        if(library.added && !viewing && !inSettings) browse(library.added,false);
        if(library.exclusionRevision!=exclusions) syncExclusions();
    }
    images.poll();
    if(options.edit && images.current.loaded && active>=0){options.edit=false;edit();}
    frame.sortTools=frame.zoomTools={};
    // Check after EUI has dispatched both leave and enter for this pointer move.
    // Moving between a crumb and the popup must keep the same menu alive.
    // Keep the source list in place while its context menu takes the pointer.
    const bool dismissPath=modal==Modal::None ? pathMenu.hot.empty() : modal!=Modal::FolderMenu;
    if(inSettings || viewing || dismissPath) pathMenu={};
    if(frame.fullscreen()){
        treeHot.clear();
        rail=0;
        canvas(u,width,height,0);
        frame.updateCursor(u);
        images.finishFrame();
        return;
    }
    rail=prefs.collapsed?64:196;
    box(u,"page",0,0,width,height,theme.surface);
    sidebar(u);
    if(inSettings) settingsPage(u);
    else if(viewing) viewer(u);
    else album(u);
    albumList(u);
    // Navigating within the popup only changes the photo filter. All levels
    // of this album are already indexed, even while the new rows are pending.
    if(root && pathMenu.open) folderMenu(u,rail+albumPadding());
    images.finishFrame();
    if(modal!=Modal::None)
        u.stack("modal.scope").size(width,height).zIndex(40).focusScope()
            .onDismiss([this]{modal=Modal::None;after={};})
            .content([&]{dialog(u);}).build();
    frame.modal=modal!=Modal::None;
    frame.paint(u,width);
    if(expires>now()){
        float w=std::min(width-26,std::min(600.f,measure(message,14)+38));
        u.rect("toast").position((width-w)*.5f,height-106).size(w,38).radius(10).color(theme.mint).border(1,theme.track)
            .onTimer(.25f,[]{app::requestUpdate();}).build();
        label(u,"toast.msg",message,(width-w)*.5f+12,height-106,w-24,38,14,theme.ink,400,Align::Center);
    }
}
void Sprig::sidebar(Ui& u){
    bool slim=rail<100;
    box(u,"rail",0,0,rail,height,theme.paper);
    box(u,"rule",rail-1,0,1,height,theme.line);
    if(!slim){
        artwork(u,"brand",logo,18,15,32);
        label(u,"title","枝头",55,0,46,61,20,theme.ink,700);
        label(u,"en","Sprig",103,2,48,60,15,theme.green,550);
    }
    auto& side=frame.side;
    side={slim?14.f:150.f,13,35,35};
    button(u,"collapse","side","",side.x,side.y,side.w,side.h,[this]{toggleSide();});
    auto nav=[&](string id,string glyph,string text,float y,bool selected,Action action){
        button(u,id,glyph,slim?"":text,12,y,rail-24,41,[this,action]{check(action);},selected && !inSettings?Selected:Normal,Align::Left);
    };
    nav("all","grid","所有照片",73,!viewing&&!root&&!favorites,[this]{browse(0,false);});
    nav("favorites","heart","我的收藏",119,!viewing&&favorites,[this]{browse(0,true);});
    box(u,"sep",19,178,rail-38,1,theme.line);
    float shift=slim?46.f:0.f;
    if(library.busy){
        string title=library.paused?"继续扫描":"暂停扫描";
        button(u,"pause",library.paused?"play":"pause",slim?"":title,12,height-164-shift,rail-24,34,[this]{library.pause(!library.paused);},Normal,Align::Left);
        if(!slim) label(u,"count","已检查 "+to_string(library.scanned)+" 张",23,height-133,rail-40,22,12,theme.green);
    }
    button(u,"view","image",slim?"":"查看图片",12,height-100-shift,rail-24,41,[this]{
        if(viewing) setSettingsPage(false);
        else check([this]{activate(active);});
    },viewing && !inSettings?Selected:Normal,Align::Left);
    button(u,"settings","settings",slim?"":"设置",12,height-54,slim?40:124,41,
           [this]{setSettingsPage(true);},inSettings?Selected:Normal,Align::Left);
    float tx=rail-52,ty=height-54-shift;
    button(u,"theme",prefs.dark?"sun":"moon","",tx,ty,40,41,[this]{prefs.dark=!prefs.dark;saveSettings();});
    hint(u,"theme",prefs.dark?"切换到浅色":"切换到深色");
    hint(u,"collapse",slim?"展开侧栏":"收起侧栏");
    if(slim){
        hint(u,"all","所有照片");
        hint(u,"favorites","我的收藏");
        hint(u,"view","查看图片");
        hint(u,"settings","设置");
    }
}
void Sprig::welcome(Ui& u,bool files){
    float center=rail+(width-rail)/2;
    float artSize=files?66.f:height<540?192.f:height<660?240.f:286.f;
    float artHeight=files?66.f:artSize*.625f;
    float top=60+(height-60-artHeight-(files?182:162))*.46f;
    if(files){
        box(u,"empty.mark",center-33,top,66,66,theme.mint,19);
        icon(u,"empty.pic","image",center-17,top+16,34,theme.green);
    } else artwork(u,"empty.cards",postcards,center-artSize/2,top-(artSize-artHeight)/2,artSize);
    top+=artHeight+12;
    label(u,"empty.title",files?"还没有打开图片":"把照片带到枝头",rail,top,width-rail,40,24,theme.ink,700,Align::Center);
    label(u,"empty.desc",files?"可以一次选择多张图片，在标签页之间切换。":"选择或拖入文件夹，照片会留在原来的位置。",rail,top+42,width-rail,30,14,theme.gray,400,Align::Center);
    if(files){
        button(u,"choose","plus","选择文件",center-61,top+92,122,42,[this]{pick(false);},Primary);
        label(u,"shortcut","Ctrl + O",rail,top+141,width-rail,28,12,theme.gray,400,Align::Center);
    } else {
        button(u,"add.first","folder","添加文件夹",center-146,top+92,134,42,[this]{pick(true);},Primary);
        button(u,"pics","","扫描系统图片目录",center+1,top+92,145,42,[this]{auto dir=picturesFolder();if(!dir.empty()) library.add(dir);else pick(true);},Soft);
    }
}
void Sprig::renameAlbum(Ui& u){
    const float w=std::min(440.f,width-24),x=(width-w)/2;
    auto lines=wrapText(managedFolder.path,w-74);
    if(lines.size()>3){
        lines[2]="…"+lines.back();
        lines.resize(3);
    }
    const float h=249+20*lines.size(),y=(height-h)/2;
    auto cancel=[this]{modal=Modal::None;};
    auto saveName=[this]{
        library.setAlbumName(managedFolder.id,albumName);
        modal=Modal::None;
    };
    u.rect("modal").position(x,y).size(w,h).radius(15).color(theme.surface).blockPointer().build();
    label(u,"modal.title","重命名相册",x+24,y+12,w-75,42,18,theme.ink,650);
    button(u,"dismiss","close","",x+w-49,y+16,32,32,cancel);
    label(u,"album.label","相册名称",x+24,y+59,140,30,14,theme.ink,550);
    button(u,"album.reset","","恢复文件夹名",x+w-125,y+59,110,30,[this]{
        albumName=managedFolder.folderName();
        focusAlbumName=true;
    });
    if(focusAlbumName){
        // Begin each rename with a fresh selection and no other album's undo history.
        auto& state=u.state<components::input_detail::InputModel::InputState>("album.name");
        state={};
        state.text=albumName;
        state.cursor=state.selectionEnd=int(albumName.size());
        u.requestFocus("album.name.hit");
        focusAlbumName=false;
    }
    components::input(u,"album.name").position(x+24,y+94).size(w-48,40).style(inputStyle())
        .value(albumName).placeholder("留空使用文件夹名").accessibleName("相册名称").inset(12).fontSize(18)
        .onChange([this](const string& s){albumName=s;}).onEnter(saveName).build();
    label(u,"album.note","仅在枝头中改名，不会更改原文件夹。",x+24,y+139,w-48,26,13,theme.gray);
    icon(u,"album.source","folder",x+24,y+175,16,theme.gray);
    for(int i=0;i<int(lines.size());++i)
        label(u,"album.path."+to_string(i),lines[i],x+48,y+172+20*i,w-72,21,13,theme.gray);
    box(u,"album.line",x+24,y+h-65,w-48,1,theme.line);
    button(u,"cancel","","取消",x+w-185,y+h-51,70,36,cancel,Soft);
    button(u,"album.save","","保存",x+w-106,y+h-51,82,36,saveName,Primary);
}
void Sprig::dialog(Ui& u){
    auto dismiss=[this]{modal=Modal::None;after={};};
    if(modal==Modal::FolderMenu){folderActions(u);return;}
    u.rect("modal.bg").size(width,height).color(prefs.dark?rgb(0,.42f):rgb(0x142b20,.16f)).onClick(dismiss).focusable(false).onScroll([](auto&){}).build();
    if(modal==Modal::Date){calendar(u);return;}
    if(modal==Modal::RenameAlbum){renameAlbum(u);return;}
    if(modal==Modal::Excluded){excludedFolders(u);return;}
    if(modal==Modal::ExcludeSiblings){confirmSiblings(u);return;}
    const bool remove=modal==Modal::Remove;
    float w=std::min(410.f,width-20),h=206,x=(width-w)/2,y=(height-h)/2;
    u.rect("modal").position(x,y).size(w,h).radius(15).color(theme.surface).blockPointer().onScroll([](auto&){}).build();
    label(u,"modal.title",remove?"移除相册「"+managedFolder.name+"」？":"保留未保存的修改？",x+24,y+12,w-75,42,18,theme.ink,650);
    button(u,"dismiss","close","",x+w-49,y+16,32,32,dismiss);
    label(u,"modal.line1",remove?managedFolder.path:"编辑结果会另存为 PNG 副本。",x+24,y+62,w-48,30);
    label(u,"modal.line2",remove?"原图保留。仅清除未被其他相册收录的照片索引和收藏。":"原图和原有的拍摄信息保持不变。",x+24,y+91,w-48,30,14,theme.gray);
    button(u,"cancel","","取消",x+20,y+146,68,36,dismiss,Soft);
    if(!remove) button(u,"discard","","放弃修改",x+w-206,y+146,85,36,[this]{
        auto next=std::move(after); modal=Modal::None; finish(); if(next) next();
    });
    button(u,"ok","",remove?"确认移除":"保存副本",x+w-112,y+146,91,36,[this,remove]{
        if(remove){
            modal=Modal::None;
            auto removeAlbum=[this,id=managedFolder.id]{
                prefs.forgetAlbum(id);
                trees.erase(id);
                library.remove(id);
                if(root==id) browse(0,false);
            };
            if(root==managedFolder.id) check(removeAlbum);
            else removeAlbum();
        }
        else if(save()){auto next=std::move(after);modal=Modal::None;if(next) next();}
    },remove?Danger:Primary);
}
} // namespace sprig
