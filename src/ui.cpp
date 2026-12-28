// SPDX-License-Identifier: MIT
#include "app.hpp"
#include "diagnostics.hpp"
#include "branding.hpp"
#include "platform.hpp"
#include "components/input.h"
#include <GLFW/glfw3.h>
#include <array>
#include <cmath>

namespace sprig {
namespace {
std::unordered_map<string,Texture> iconTextures;
}

Sprig::~Sprig(){
    SPRIG_LOG("settings.save.begin");
    if(!prefs.save(fs::u8path(options.profile))) SPRIG_LOG("settings.save.failed");
    SPRIG_LOG("settings.save.end");
    if(split.cursor) glfwDestroyCursor(split.cursor);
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
// Keep the distinguishing end of long paths. Use the renderer's UTF-8
// caret boundaries so the same code works at fractional display scales.
static string albumLabel(const string& text,float width,int weight){
    const auto scale=scaleFactor();
    auto metrics=core::TextPrimitive::measureTextMetrics(text,typeface(weight),14*1.25f*scale,weight);
    const auto& bytes=metrics.byteIndices;
    const auto& pos=metrics.caretX;
    if(metrics.width<=width*scale || bytes.size()<3 || pos.size()!=bytes.size()) return text;
    const auto room=(width-measure("…",14,weight)-1)*scale;
    std::size_t left=0,right=bytes.size()-1;
    while(left+1<right && pos[left+1]<=room*.38f) ++left;
    // Prefer a complete prefix and suffix, e.g. 杭州-…-断桥-夜景.
    const auto first=text.find('-');
    const bool joined=first!=string::npos && first+1<=bytes[left];
    if(joined) while(left && bytes[left]>first+1) --left;
    while(right>left+1 && pos.back()-pos[right-1]+pos[left]<=room) --right;
    if(joined){
        const auto split=text.find('-',bytes[right]);
        if(split!=string::npos) return text.substr(0,first+1)+"…"+text.substr(split);
    }
    return text.substr(0,bytes[left])+"…"+text.substr(bytes[right]);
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
        {"more","M12 4v.1M12 12v.1M12 20v.1"},
        {"rename","M4 16L16 4a3 3 0 0 1 4 4L8 20l-5 1z M14 6l4 4 M13 20h8"},
        {"open","M12 5H5a2 2 0 0 0-2 2v12a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2v-7 M14 3h7v7 M21 3L10 14"},
        {"expand","M6 9l6-6 6 6 M6 15l6 6 6-6"},
        {"fold","M6 3l6 6 6-6 M6 21l6-6 6 6"},
        {"exclude","M21 12a9 9 0 1 1-18 0 9 9 0 1 1 18 0 M8 12h8"},
        {"restore","M3 11a9 9 0 1 1 2 7 M3 5v6h6 M12 7v5l3 2"},
        {"image","M5 3H19Q21 3 21 5V19Q21 21 19 21H5Q3 21 3 19V5Q3 3 5 3Z M3 16L9 10L19.5 20.5 M17 7.5A1.5 1.5 0 1 0 14 7.5A1.5 1.5 0 1 0 17 7.5Z"},
        {"settings","M3 6h3m4 0h11M3 12h11m4 0h3M3 18h5m4 0h9M10 6a2 2 0 1 0-4 0a2 2 0 1 0 4 0M18 12a2 2 0 1 0-4 0a2 2 0 1 0 4 0M12 18a2 2 0 1 0-4 0a2 2 0 1 0 4 0"},
        {"side","M3 4h18v16H3z M9 4v16"},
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
    svg+=name=="more"?"3.5":"2";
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
    const float gap=7, left=beside?rail+gap:8;
    const float w=std::min(width-left-8,measure(text,13)+22);
    if(w<24) return;
    auto lines=beside?wrapText(text,w-22):vector<string>{text};
    const auto limit=std::size_t(std::max(1,int((height-26)/20)));
    if(lines.size()>limit){
        lines[limit-1]="…"+lines.back();
        lines.resize(limit);
    }
    const float h=10+20*lines.size();
    const float x=beside?left:std::clamp(center-w/2,8.f,std::max(8.f,width-w-8));
    float y=beside?std::clamp((top+bottom-h)/2,8.f,std::max(8.f,height-h-8)):bottom+gap;
    if(!beside && y+h+6>height) y=top-gap-h;
    if(y<6) return;
    u.stack("hint").position(x,y).size(w,h).zIndex(20).content([&]{
        u.rect("hint.bg").size(w,h).radius(7).color(theme.surface).border(1,theme.track).build();
        for(std::size_t i=0;i<lines.size();++i)
            label(u,i?"hint.text."+to_string(i):"hint.text",lines[i],9,5+20*i,w-18,20,13,theme.ink,400,
                  lines.size()>1?Align::Left:Align::Center);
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
static int railLimit(float width){
    // Keep 524 logical pixels for the compact editor and album toolbar.
    return std::clamp(std::min(int(width*.32f),int(width)-524),Preferences::railMin,Preferences::railMax);
}
void Sprig::sidebarSplitter(Ui& u){
    const bool enabled=!prefs.collapsed && !frame.fullscreen() && modal==Modal::None;
    if(!enabled) split.pressed=split.hot=false;
    const bool highlight=split.hot || split.pressed;
    // EUI provides arrow and hand shapes. Use the same GLFW window for the
    // resize cursor and hand control back when the pointer leaves the edge.
    if(highlight && !split.cursor) split.cursor=glfwCreateStandardCursor(GLFW_RESIZE_EW_CURSOR);
    if(highlight!=split.active){
        glfwSetCursor(glfwGetCurrentContext(),highlight?split.cursor:nullptr);
        split.active=highlight;
    }
    if(!enabled) return;
    const float y=WindowFrame::barHeight;
    if(highlight) box(u,"rail.highlight",rail-2,y,3,height-y,alpha(theme.green,split.pressed?.44f:.22f));
    box(u,"rail.grip",rail-2,(height+y)/2-16,3,32,highlight?theme.green:theme.track,1.5f);
    u.rect("rail.split").position(rail-4,y).size(8,height-y).color(clear)
        .accessibleName("拖动调整侧栏宽度，双击恢复默认").focusable(false)
        .onHover([this](bool over){split.hot=over;})
        .onPress([this](auto& e,auto&){
            split.pressed=true;
            split.moved=false;
            split.origin=rail;
            split.grab=float(e.x)/dpi-rail;
        })
        .onDrag([this](auto& e){
            const auto x=float(e.x)/dpi-split.grab;
            if(!split.moved && std::abs(x-split.origin)<2) return;
            split.moved=true;
            split.lastClick=0;
            const int next=std::clamp(int(std::round(x)),Preferences::railMin,railLimit(width));
            if(next==rail) return;
            prefs.railWidth=next;
            if(viewing && active>=0) tab().previewUntil=now()+.12;
        })
        .onClick([this]{
            if(split.moved) return;
            const double t=now();
            if(t-split.lastClick<.38){
                prefs.railWidth=Preferences::railDefault;
                split.lastClick=0;
                saveSettings();
            }else split.lastClick=t;
        })
        .onRelease([this](auto&,auto&){
            split.pressed=false;
            if(split.moved) saveSettings();
            split.moved=false;
        }).cursor(eui::CursorShape::Arrow).build();
}
void Sprig::compose(Ui& u,const eui::Screen& s){
    if(frame.lostMonitor()) fullscreen(false);
    if(!frame.fullscreen()) windowLimits();
    theme=prefs.dark?darkPalette:lightPalette;
    if(dpi!=scaleFactor()) iconTextures.clear();
    width=s.width; height=s.height; dpi=scaleFactor();
    const auto* previous=library.folder(root);
    const int source=previous?previous->source:0;
    if(library.poll()){
        for(int id:library.forgotten) prefs.forgetAlbum(id);
        const auto* selected=library.folder(root);
        if(root && (!selected || (selected->parent && !selected->direct))){
            root=library.folder(source)?source:0;
            query.clear();
            applyFilter();
        }
        if(modal==Modal::AlbumMenu || modal==Modal::Exclusions || modal==Modal::Remove || modal==Modal::RenameAlbum){
            if(auto f=library.folder(managedFolder.id)) managedFolder=*f;
            else dismissDialog();
        }
        if(!library.message.empty()) notice(library.message);
        if(library.added && !viewing && library.folder(library.added)){
            browse(library.added,false);
            revealRoot=true;
        }
    }
    images.poll();
    if(options.edit && images.current.loaded && active>=0){options.edit=false;edit();}
    if(!library.choices.empty() && modal==Modal::None && !frame.fullscreen()){
        modal=Modal::AddAlbum;
        importMode=Subfolders::Tree;
        applyRemaining=false;
        expires=0;
    }
    if(frame.fullscreen()){
        rail=0;
        sidebarSplitter(u);
        canvas(u,width,height,0);
        frame.updateCursor(u);
        images.finishFrame();
        return;
    }
    rail=prefs.collapsed?64:std::min(prefs.railWidth,railLimit(width));
    box(u,"page",0,0,width,height,theme.surface);
    sidebar(u,revealRoot);
    revealRoot=false;
    if(viewing) viewer(u); else album(u);
    sidebarSplitter(u);
    images.finishFrame();
    if(modal!=Modal::None)
        u.stack("modal.scope").size(width,height).focusScope()
            .onDismiss([this]{dismissDialog();})
            .content([&]{dialog(u);}).build();
    frame.modal=modal!=Modal::None;
    frame.paint(u,width);
    if(expires>now() && modal==Modal::None){
        float w=std::min(width-26,std::min(600.f,measure(message,14)+38));
        u.rect("toast").position((width-w)*.5f,height-106).size(w,38).radius(10).color(theme.mint).border(1,theme.track)
            .onTimer(.25f,[]{app::requestUpdate();}).build();
        label(u,"toast.msg",message,(width-w)*.5f+12,height-106,w-24,38,14,theme.ink,400,Align::Center);
    }
}
void Sprig::sidebar(Ui& u,bool revealAlbum){
    bool slim=rail<100;
    box(u,"rail",0,0,rail,height,theme.paper);
    box(u,"rule",rail-1,0,1,height,theme.line);
    if(!slim){
        artwork(u,"brand",logo,18,15,32);
        label(u,"title","枝头",55,0,46,61,20,theme.ink,700);
        label(u,"en","Sprig",103,2,48,60,15,theme.green,550);
    }
    auto& side=frame.side;
    side={slim?14.f:rail-46,13,35,35};
    button(u,"collapse","side","",side.x,side.y,side.w,side.h,[this]{toggleSide();});
    auto nav=[&](string id,string glyph,string text,float y,bool selected,Action action){
        button(u,id,glyph,slim?"":text,12,y,rail-24,41,[this,action]{check(action);},selected?Selected:Normal,Align::Left);
    };
    nav("all","grid","所有照片",73,!viewing&&!root&&!favorites,[this]{browse(0,false);});
    nav("favorites","heart","我的收藏",119,!viewing&&favorites,[this]{browse(0,true);});
    box(u,"sep",19,178,rail-38,1,theme.line);
    if(!slim) label(u,"folders","相册",24,186,110,40,13,theme.gray,500);
    button(u,"add","plus","",slim?14:rail-48,189,36,34,[this]{check([this]{pick(true);});});
    float shift=slim?46.f:0.f;
    float avail=std::max(1.f,height-230-108-shift-(library.busy?64:0));
    const auto& folders=library.folders();
    const auto& rows=library.sidebar();
    float limit=std::max(0.f,44.f*rows.size()-avail);
    if(revealAlbum){
        auto it=std::find_if(rows.begin(),rows.end(),[&](auto i){return folders[i].id==root;});
        if(it!=rows.end()){
            const float top=44.f*(it-rows.begin());
            folderScroll=std::min(top,std::max(folderScroll,top+40-avail));
        }
    }
    folderScroll=std::clamp(folderScroll,0.f,limit);
    string folderTip;
    float folderY=0;
    auto scrollFolders=[this](auto& e){folderScroll-=wheel(e,58);};
    u.stack("dirs").position(0,230).size(rail,avail).clip()
        .onFileDrop([this](auto& e,auto&){drop(e);})
        .onScroll(scrollFolders).content([&]{
        const auto first=std::size_t(folderScroll/44);
        float y=first*44.f-folderScroll;
        for(auto i=first;i<rows.size() && y<avail;++i,y+=44){
            const auto& f=folders[rows[i]];
            if(y+42>=0){
                auto id="dir"+to_string(f.id);
                bool selected=!viewing&&root==f.id;
                auto manage=[this,f,y]{
                    managedFolder=f;
                    albumMenuY=230+y;
                    modal=Modal::AlbumMenu;
                };
                const auto row=buttonFill(selected?Selected:Normal);
                u.rect(id).position(12,y).size(rail-24,40).radius(9)
                    .states(row.resting,row.hover,row.pressed)
                    .accessibleName(f.name)
                    .onHover([this,id](bool over){hover(id,over);})
                    .onClick([this,n=f.id]{check([this,n]{browse(n,false);});})
                    .onFileDrop([this](auto& e,auto&){drop(e);})
                    .onContextMenu([manage](auto&,auto&){manage();})
                    .onScroll(scrollFolders).build();
                Color c=f.offline?theme.red:selected?theme.green:theme.ink;
                const float iconX=slim?23.f:f.parent?47.f:35.f;
                icon(u,id+".ico","folder",iconX,y+11,18,c);
                if(f.collapsed && !viewing && !selected && library.inBranch(root,f.id))
                    box(u,id+".indicator",iconX+12,y+23,7,7,theme.green,4);
                if(!slim){
                    if(!f.parent && f.descendants){
                        const auto arrow=id+".arrow";
                        auto fill=buttonFill(Normal);
                        u.rect(arrow).position(iconX-22,y+5).size(22,30).radius(7)
                            .states(fill.resting,fill.hover,fill.pressed)
                            .accessibleName((f.collapsed?"展开 ":"折叠 ")+f.name)
                            .onClick([this,n=f.id,closed=f.collapsed]{library.collapse(n,!closed);})
                            .onContextMenu([manage](auto&,auto&){manage();})
                            .onScroll(scrollFolders).build();
                        icon(u,arrow+".i",f.collapsed?"right":"down",iconX-19,y+12,16,selected?theme.green:theme.gray);
                    }
                    const float room=rail-iconX-72;
                    const int weight=selected?600:400;
                    label(u,id+".name",albumLabel((f.offline?"离线 · ":"")+f.name,room,weight),
                          iconX+24,y,room,40,14,c,weight);
                    const auto more=id+".more";
                    const auto fill=buttonFill(Normal);
                    u.rect(more).position(rail-46,y+5).size(30,30).radius(7)
                        .states(fill.resting,fill.hover,fill.pressed)
                        .accessibleName("管理相册 "+f.name)
                        .onHover([this,more](bool over){hover(more,over);})
                        .onClick(manage).onContextMenu([manage](auto&,auto&){manage();})
                        .onFileDrop([this](auto& e,auto&){drop(e);})
                        .onScroll(scrollFolders).build();
                    icon(u,more+".i","more",rail-40,y+11,18,selected?theme.green:theme.gray);
                    if(hovered==more){folderTip="管理相册";folderY=230+y;}
                }
                if(hovered==id && modal==Modal::None){
                    folderTip=f.name==f.folderName()?f.path:f.name+"  ·  "+f.path;
                    folderY=230+y;
                }
            }
        }
    }).build();
    if(limit>0 && avail>26){
        const float bar=std::max(24.f,avail*avail/(avail+limit));
        box(u,"dirs.scroll",rail-10,230+folderScroll/limit*(avail-bar),4,bar,theme.track,2);
        auto seek=[this,bar,avail,limit](double py){
            folderScroll=limit*std::clamp((float(py)/dpi-230-bar/2)/(avail-bar),0.f,1.f);
        };
        u.rect("dirs.seek").position(rail-14,230).size(10,avail).color(clear)
            .onPress([seek](auto& e,auto&){seek(e.y);}).onDrag([seek](auto& e){seek(e.y);})
            .onScroll(scrollFolders).build();
    }
    if(!folderTip.empty()) showHint(u,folderTip,rail,folderY,folderY+40,true);
    if(library.busy){
        string title=library.paused?"继续扫描":"暂停扫描";
        button(u,"pause",library.paused?"play":"pause",slim?"":title,12,height-164-shift,rail-24,34,[this]{library.pause(!library.paused);},Normal,Align::Left);
        if(!slim) label(u,"count","已检查 "+to_string(library.scanned)+(library.discovering?" 个文件夹":" 张"),
                        23,height-133,rail-40,22,12,theme.green);
    }
    nav("view","image","查看图片",height-100-shift,viewing,[this]{if(!viewing) activate(active);});
    button(u,"settings","settings",slim?"":"设置",12,height-54,slim?40:rail-72,41,[this]{modal=Modal::Settings;},Normal,Align::Left);
    float tx=rail-52,ty=height-54-shift;
    button(u,"theme",prefs.dark?"sun":"moon","",tx,ty,40,41,[this]{prefs.dark=!prefs.dark;saveSettings();});
    hint(u,"theme",prefs.dark?"切换到浅色":"切换到深色");
    hint(u,"add","添加文件夹");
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
        button(u,"pics","","扫描系统图片目录",center+1,top+92,145,42,[this]{auto dir=picturesFolder();if(!dir.empty()) library.inspect({dir});else pick(true);},Soft);
    }
}
void Sprig::addAlbumDialog(Ui& u){
    auto& batch=library.choices.front();
    const auto& path=batch.front();
    const bool multi=batch.size()>1;
    const float w=std::min(464.f,width-24),h=multi?408.f:372.f;
    const float x=(width-w)/2,y=(height-h)/2;
    auto cancel=[this]{finishImport(false);};
    u.rect("modal").position(x,y).size(w,h).color(theme.surface).radius(16).blockPointer().build();
    label(u,"modal.title","如何处理子文件夹？",x+24,y+13,w-76,40,19,theme.ink,650);
    button(u,"dismiss","close","",x+w-49,y+16,32,32,cancel);
    icon(u,"import.icon","folder",x+25,y+56,17,theme.gray);
    auto shortPath=measure(path,13)>w-74?"…"+fs::u8path(path).parent_path().filename().u8string()
        +" / "+fs::u8path(path).filename().u8string():path;
    label(u,"import.path",shortPath,x+50,y+49,w-74,30,13,theme.gray);
    auto option=[&](Subfolders mode,const string& id,const string& title,const string& detail){
        const float top=y+90+int(mode)*70;
        const bool selected=mode==importMode;
        const auto fill=buttonFill(selected?Selected:Soft);
        auto row=u.rect(id);
        row.position(x+20,top).size(w-40,64).radius(10).accessibleName(title+"，"+detail);
        row.states(fill.resting,fill.hover,fill.pressed).onClick([this,mode]{importMode=mode;});
        row.build();
        u.rect(id+".ring").position(x+36,top+24).size(16,16).radius(8).color(clear)
            .border(1.5f,selected?theme.green:theme.gray).build();
        if(selected) box(u,id+".dot",x+40,top+28,8,8,theme.green,4);
        label(u,id+".title",title,x+66,top+7,w-104,26,15,selected?theme.green:theme.ink,600);
        label(u,id+".detail",detail,x+66,top+32,w-104,23,13,theme.gray);
    };
    option(Subfolders::Include,"import.include","合并为一个相册","把本层和所有子文件夹中的照片放在同一个相册。");
    option(Subfolders::Ignore,"import.ignore","仅当前文件夹","只收录本层照片，跳过所有子文件夹。");
    option(Subfolders::Tree,"import.tree","按子相册展示","子相册平铺在下一层，可单独查看或汇总下层照片。");
    if(multi){
        const auto text="对本次其余 "+to_string(batch.size()-1)+" 个文件夹使用相同选择";
        u.rect("import.remaining").position(x+20,y+300).size(w-40,36).color(clear)
            .accessibleName(text).onClick([this]{applyRemaining=!applyRemaining;}).build();
        u.rect("import.box").position(x+26,y+310).size(16,16).radius(4)
            .color(applyRemaining?theme.primary:clear).border(1,applyRemaining?theme.primary:theme.gray).build();
        if(applyRemaining) icon(u,"import.tick","check",x+27,y+311,14,white);
        label(u,"import.batch",text,x+51,y+300,w-76,36,13,theme.ink);
    }
    box(u,"import.line",x+22,y+h-65,w-44,1,theme.line);
    button(u,"cancel","","取消",x+w-188,y+h-51,72,36,cancel,Soft);
    button(u,"import.add","","添加",x+w-106,y+h-51,84,36,[this]{finishImport(true);},Primary);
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
    button(u,"album.reset","","恢复默认名称",x+w-125,y+59,110,30,[this]{
        albumName=managedFolder.defaultName;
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
        .value(albumName).placeholder("留空使用默认名称").accessibleName("相册名称").inset(12).fontSize(18)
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
    auto dismiss=[this]{dismissDialog();};
    if(modal==Modal::AlbumMenu){albumMenu(u);return;}
    u.rect("modal.bg").size(width,height).color(prefs.dark?rgb(0,.42f):rgb(0x142b20,.16f)).onClick(dismiss).focusable(false).onScroll([](auto&){}).build();
    if(modal==Modal::Date){calendar(u);return;}
    if(modal==Modal::AddAlbum){addAlbumDialog(u);return;}
    if(modal==Modal::RenameAlbum){renameAlbum(u);return;}
    if(modal==Modal::Exclusions){excludedFolders(u);return;}
    bool settings=modal==Modal::Settings, remove=modal==Modal::Remove;
    const float w=std::min(remove?454.f:410.f,width-20);
    auto lines=remove?wrapText(managedFolder.path,w-48):vector<string>{};
    if(lines.size()>3){
        lines[2]="…"+lines.back();
        lines.resize(3);
    }
    const float extra=remove?8.f+20*lines.size():0;
    const float h=settings?392:206+extra,x=(width-w)/2;
    float y=(height-h)/2;
    u.rect("modal").position(x,y).size(w,h).radius(15).color(theme.surface).blockPointer().onScroll([](auto&){}).build();
    label(u,"modal.title",settings?"相册设置":remove?"移除相册「"+managedFolder.name+"」？":"保留未保存的修改？",x+24,y+12,w-75,42,18,theme.ink,650);
    button(u,"dismiss","close","",x+w-49,y+16,32,32,dismiss);
    if(settings){
        auto toggle=[&](const string& id,const string& text,float top,bool& v){
            label(u,id+"l",text,x+24,y+top,210,35);
            u.rect(id).position(x+w-67,y+top+6).size(42,23).radius(12).color(v?theme.primary:theme.track)
                .onClick([this,&v]{v=!v;saveSettings();}).build();
            box(u,id+"k",x+w-64+(v?19:0),y+top+9,17,17,white,9);
        };
        toggle("names","显示文件名",62,prefs.showNames);
        const string note=prefs.order.key==SortKey::Name?"（按时间排序时）":"";
        toggle("group","智能日期分组"+note,104,prefs.grouped);
        toggle("timeline","显示时间轴"+note,146,prefs.timeline);
        y+=42;
        label(u,"size.pref","缩略图 "+to_string(prefs.tile)+" px  ·  每行 "+to_string(columns)+" 张",x+24,y+147,w-142,34);
        button(u,"default","","恢复默认",x+w-106,y+147,82,34,[this]{changeTile(198);saveSettings();},Soft);
        box(u,"modal.rule",x+24,y+200,w-48,1,theme.line);
        artwork(u,"about.logo",logo,x+22,y+220,43);
        string build=string("枝头 Sprig  ")+version;
#ifdef SPRIG_ENABLE_LOGGING
        build+="  ·  日志版";
#endif
        label(u,"about.name",build,x+78,y+213,w-98,27,16,theme.green,600);
        label(u,"about.license","MIT License    ·    EUI-NEO",x+78,y+239,w-98,24,12,theme.gray);
        label(u,"authors","Ltabsyy    ·    Janwrice (Jws)    ·    ChatGPT",x+24,y+270,w-50,29,13);
        static const string repository="github.com/Ltabsyy/Sprig";
        label(u,"link.title",repository,x+24,y+300,w-55,30,13,theme.green);
        u.rect("link").position(x+24,y+300).size(measure(repository,13)+4,30).color(clear)
            .accessibleName(repository).onClick([]{eui::platform::openUrl("https://"+repository);}).build();
    } else {
        for(int i=0;i<int(lines.size());++i)
            label(u,"remove.path."+to_string(i),lines[i],x+24,y+58+20*i,w-48,21,13,theme.gray);
        y+=extra;
        const auto count=to_string(managedFolder.nodes)+" 个目录，"+to_string(managedFolder.indexed)+" 张照片";
        const bool hidden=managedFolder.hidden || managedFolder.nodes>managedFolder.descendants+1;
        label(u,"modal.line1",remove?"共 "+count+(hidden?"（含已排除项）":""):"编辑结果会另存为 PNG 副本。",x+24,y+62,w-48,30);
        label(u,"modal.line2",remove?"原图会保留。仅移除其他相册未收录的照片索引和收藏。":"原图和原有的拍摄信息保持不变。",x+24,y+91,w-48,30,14,theme.gray);
        button(u,"cancel","","取消",x+20,y+146,68,36,dismiss,Soft);
        if(!remove) button(u,"discard","","放弃修改",x+w-206,y+146,85,36,[this]{
            auto next=std::move(after); modal=Modal::None; finish(); if(next) next();
        });
        button(u,"ok","",remove?"确认移除":"保存副本",x+w-112,y+146,91,36,[this,remove]{
            if(remove){
                modal=Modal::None;
                auto selected=library.folder(root);
                const bool affected=selected && selected->source==managedFolder.id;
                auto removeAlbum=[this,id=managedFolder.id,affected]{
                    library.remove(id);
                    if(affected) browse(0,false);
                };
                if(affected) check(removeAlbum);
                else removeAlbum();
            }
            else if(save()){auto next=std::move(after);modal=Modal::None;if(next) next();}
        },remove?Danger:Primary);
    }
}
} // namespace sprig
