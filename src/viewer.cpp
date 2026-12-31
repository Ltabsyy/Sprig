// SPDX-License-Identifier: MIT
#include "app.hpp"
#include "platform.hpp"
#include <cmath>
#include <cctype>

namespace sprig {
namespace {
string dimensions(int width,int height){
    return width>0?to_string(width)+" × "+to_string(height):"—";
}
// Invert quarter turns on the clipped screen rectangle. Rotating the result
// around its own center then places it back at exactly the same screen pixels.
SampleArea visibleArea(int w,int h,int left,int top,int right,int bottom,int turns){
    switch(turns){
    case 1: return {h,w,top,w-right,bottom-top,right-left};
    case 2: return {w,h,w-right,h-bottom,right-left,bottom-top};
    case 3: return {h,w,h-bottom,left,bottom-top,right-left};
    default:return {w,h,left,top,right-left,bottom-top};
    }
}
}
void Sprig::tabsBar(Ui& u){
    // Leave space to drag the window even with both navigation arrows visible.
    float available=width-rail-frame.inset()-(frame.native?190.f:150.f);
    int capacity=std::max(1,int(available/145));
    float tw=std::min(195.f,available/std::max(1,std::min(int(tabs.size()),capacity)));
    firstTab=std::max(0,std::min(firstTab,int(tabs.size())-capacity));
    if(active<firstTab) firstTab=std::max(0,active);
    if(active>=firstTab+capacity) firstTab=active-capacity+1;
    auto go=[this](int i){check([this,i]{activate(i);});};
    float x=rail+12;
    button(u,"back","back","",x,12,35,36,[this]{check([this]{backToAlbum();});});
    hint(u,"back","返回相册");
    x+=40;
    if(firstTab>0){
        button(u,"tab.prev","left","",x,13,32,34,[=]{go(firstTab-1);});x+=34;
    }
    for(int i=firstTab;i<std::min(firstTab+capacity,int(tabs.size()));i++,x+=tw){
        string id="tab."+to_string(i);
        const auto fill=buttonFill(i==active?Selected:Soft);
        auto name=fs::u8path(tabs[i].path).filename().u8string();
        u.rect(id).position(x,10).size(tw-5,40).radius(9).states(fill.resting,fill.hover,fill.pressed)
            .acceptedButtons(eui::PointerButton::Left|eui::PointerButton::Middle)
            .onRelease([this,i,go](auto& e,auto& b){
                if(e.action!=eui::PointerAction::Release || e.x<b.x || e.x>b.x+b.width || e.y<b.y || e.y>b.y+b.height) return;
                if(e.button==eui::PointerButton::Middle) check([this,i]{closeTab(i);});
                else if(active!=i) go(i);
            }).build();
        icon(u,id+".file",isVideo(name)?"video":"image",x+10,22,16,i==active?theme.green:theme.gray);
        label(u,id+".name",(i==active&&dirty()?"●  ":"")+name,x+31,10,tw-72,40,13,theme.ink,i==active?550:400);
        button(u,id+".close","close","",x+tw-39,15,29,30,[this,i]{check([this,i]{closeTab(i);});});
    }
    if(firstTab+capacity<int(tabs.size())){
        button(u,"tab.next","right","",x,13,32,34,[=]{go(firstTab+capacity);}); x+=33;
    }
    button(u,"tab.new","plus","",x+1,12,35,36,[this]{check([this]{pick(false);});});
    frame.controls={rail+12,10,x+36-(rail+12),40};
}
void Sprig::viewer(Ui& u){
    tabsBar(u);
    if(active<0){welcome(u,true);return;}
    if(editing && changed){
        if(editor.dirty()) edited=upload(editor.image(),edited);
        else edited.reset();
        ++generation;changed=false;
    }
    const float space=width-rail;
    const float panel=!editing && tab().info?std::min(326.f,space*.39f):0;
    const float top=editing?110:60;
    const float strip=!editing && tab().list && tab().list->size()>1?(height<560?64.f:82.f):0.f;
    const float canvasHeight=std::max(60.f,height-top-56-strip);
    if(images.video.active()) videoCanvas(u,space-panel,canvasHeight,top);
    else canvas(u,space-panel,canvasHeight,top);
    if(panel) properties(u,panel,canvasHeight);
    if(strip) gallery(u,height-56-strip,strip);
    if(images.video.active()){videoControls(u);return;}
    const bool tight=!editing && space<600;
    const float key=tight?30:34,percentWidth=tight?61:69,step=tight?32:38;
    const float last=width-(tight?12:16)-key;
    const float fitX=last-(editing?0:step);
    const float zoomEnd=fitX-(editing?0:step)-(tight?12:20);
    const float y=height-45,x=zoomEnd-2*key-percentWidth;
    box(u,"footer.line",rail,y-11,space,1,theme.line);
    if(editing) tools(u,y,x);
    else viewerActions(u,y,x);
    float percent=100*tab().zoom*fit*dpi;
    char percentLabel[32];
    std::snprintf(percentLabel,sizeof percentLabel,percent<10?"%.2f%%":"%.0f%%",percent);
    button(u,"less.zoom","minus","",x,y,key,34,[this]{zoom(1/Tab::zoomStep);});
    button(u,"actual","",percentLabel,x+key,y,percentWidth,34,[this]{actualPixels();});
    hint(u,"actual","实际像素  1");
    button(u,"more.zoom","plus","",zoomEnd-key,y,key,34,[this]{zoom(Tab::zoomStep);});
    box(u,"v.rule",zoomEnd+(tight?6:10),y+7,1,20,theme.line);
    if(!editing){
        button(u,"rotate","rotate","",fitX-step,y,key,34,[this]{rotate(1);});
        hint(u,"rotate","旋转预览");
        button(u,"fullscreen","fullscreen","",last,y,key,34,[this]{fullscreen(true);});
        hint(u,"fullscreen","全屏查看  F11  ·  Esc 退出");
    }
    button(u,"fit","fit","",fitX,y,key,34,[this]{tab().reset();});
    hint(u,"fit","适应窗口");
}
void Sprig::gallery(Ui& u,float top,float h){
    const auto& t=tab();
    const int total=int(t.list->size());
    const float space=width-rail,side=h-16,pitch=side+8;
    // One scroll target covers the thumbnails, gaps and empty ends of the strip.
    u.rect("gallery.scroll").position(rail,top).size(space,h).color(clear)
        .onScroll([this,pitch](const core::ScrollEvent& e){
            if(active<0 || !tab().list) return;
            auto& current=tab();
            const auto dominant=[](double x,double y){return std::abs(x)>std::abs(y)?x:y;};
            const double pixels=dominant(e.pixelX,e.pixelY);
            const double delta=pixels!=0?pixels/(dpi*pitch):dominant(e.x,e.y);
            const double last=double(current.list->size())-1;
            current.galleryOffset=std::clamp(current.galleryOffset-delta,
                                             -double(current.index),last-current.index);
        }).build();
    box(u,"gallery.line",rail,top,space,1,theme.line);
    button(u,"prev","left","",rail+6,top+(h-34)/2,32,34,[this,i=t.index]{selectPhoto(i-1);},t.index>0?Normal:Disabled);
    button(u,"next","right","",width-38,top+(h-34)/2,32,34,[this,i=t.index]{selectPhoto(i+1);},t.index+1<total?Normal:Disabled);
    u.find("prev")->accessibleName="上一张";
    u.find("next")->accessibleName="下一张";

    // Anchor the strip at its midpoint. Clip partial thumbnails at both arrows
    // and let the first and last photo reach the same center as every other one.
    constexpr float inset=42;
    const float span=space-2*inset;
    const double center=t.index+t.galleryOffset;
    const double radius=(span+side+4)/(2*pitch);
    const int first=std::max(0,int(std::ceil(center-radius)));
    const int end=std::min(total,int(std::floor(center+radius))+1);
    const int edge=int(std::ceil(side*dpi));
    u.stack("gallery.strip").position(rail+inset,top).size(span,h).clip().content([&]{
        for(int index=first;index<end;++index){
            const auto& p=(*t.list)[index];
            const string id="gallery."+to_string(index);
            const float x=(span-side)/2+float(index-center)*pitch,y=8;
            const auto image=images.thumbnail(p,edge);
            if(image && *image)
                u.image(id+".image").position(x,y).size(side,side).texture(*image).fit(eui::ImageFit::Stretch).radius(6).build();
            else {
                box(u,id+".bg",x,y,side,side,theme.paper,6);
                icon(u,id+".placeholder","image",x+(side-18)/2,y+(side-18)/2,18,theme.gray);
            }
            if(isVideo(p.name)){
                box(u,id+".tag",x+3,y+3,18,18,rgb(0x0a1611,.74f),5);
                icon(u,id+".play","play",x+5,y+5,14,white);
            }
            if(index==t.index){
                u.rect(id+".outline").position(x-2,y-2).size(side+4,side+4).radius(8).color(clear).border(2,theme.green).build();
                const string number=to_string(index+1)+" / "+to_string(total);
                const float font=std::min(12.f,12*(side-4)/std::max(1.f,measure(number,12,550)));
                box(u,id+".badge",x,y+side-18,side,18,rgb(0x102019,.83f),5);
                label(u,"gallery.position",number,x,y+side-18,side,18,font,white,550,Align::Center);
            }
            u.rect(id).position(x,y).size(side,side).radius(6).color(clear)
                .accessibleName(p.name+" "+to_string(index+1)+" / "+to_string(total))
                .onClick([this,index]{selectPhoto(index);}).focusable(false).build();
        }
    }).build();
    images.prefetch(*t.list,first,end,edge,2);
}
void Sprig::viewerActions(Ui& u,float y,float right){
    const auto& t=tab();
    const float left=rail+12,room=right-left-8;
    constexpr float iconWidth=34,fullActions=74+4+74+4+88;
    const bool compact=t.list && room<fullActions;
    const float group=compact?3*iconWidth+8:t.list?fullActions:74+4+74;
    float x=left+std::max(0.f,std::min((width-rail-group)/2-12,room-group));
    const auto& p=images.current;
    if(x-left>190 && p.loaded){
        const auto text=dimensions(p.info.width,p.info.height)+"   ·   "+humanSize(p.bytes);
        label(u,"size",text,left+4,y-1,x-left-12,36,13,theme.gray);
    }
    const float w=compact?iconWidth:74;
    button(u,"info","info",compact?"":"属性",x,y,w,34,[this]{tab().info=!tab().info;infoScroll=0;},t.info?Selected:Normal);
    button(u,"edit","pen",compact?"":"编辑",x+w+4,y,w,34,[this]{edit();});
    if(t.list){
        const bool starred=isFavorite();
        button(u,"star",starred?"love":"heart",compact?"":starred?"已收藏":"收藏",
               x+2*(w+4),y,compact?iconWidth:88,34,[this]{favorite();},starred?Selected:Normal);
        u.find("star")->accessibleName=starred?"取消收藏":"收藏";
    }
    if(compact){
        hint(u,"info","属性  I");
        hint(u,"edit","编辑  E");
    }
}
void Sprig::canvas(Ui& u,float w,float h,float top){
    auto& t=tab();
    auto& p=images.current;
    const bool full=frame.fullscreen();
    bool turned=t.turns%2!=0;
    int bw=editing?editor.image().width:p.info.width, bh=editing?editor.image().height:p.info.height;
    int iw=std::max(1,turned?bh:bw),ih=std::max(1,turned?bw:bh);
    const float padding=full?0:42;
    fit=std::max(.00001f,std::min((w-padding)/iw,(h-padding)/ih));
    if(!full && !editing && !p.info.vectorImage) fit=std::min(fit,1.f/dpi);
    const float scale=fit*t.zoom;
    const int pixelsW=std::max(1,int(std::round(scale*iw*dpi)));
    const int pixelsH=std::max(1,int(std::round(scale*ih*dpi)));
    const float dw=pixelsW/dpi,dh=pixelsH/dpi;
    float mx=std::max(0.f,(w+dw)/2-32),my=std::max(0.f,(h+dh)/2-32);
    t.dx=std::clamp(t.dx,-mx,mx); t.dy=std::clamp(t.dy,-my,my);
    const int originX=int(std::round((rail+(w-dw)/2+t.dx)*dpi));
    const int originY=int(std::round((top+(h-dh)/2+t.dy)*dpi));
    const float px=originX/dpi-rail,py=originY/dpi-top;
    const float scaleX=dw/iw,scaleY=dh/ih;
    auto point=[=](double x,double y){
        return std::pair<float,float>{(float(x)-originX)*iw/pixelsW,(float(y)-originY)*ih/pixelsH};
    };
    // Keep EUI's antialiased background edge outside the framebuffer.
    if(full) box(u,"canvas.bg",-2,-2,w+4,h+4,rgb(0));
    else box(u,"canvas.bg",rail,top,w,h,theme.canvas);
    u.stack("viewport").position(rail,top).size(w,h).clip().content([&]{
        if(!p.info.extraFrames.empty()){
            if(gifFrame>int(p.info.extraFrames.size())){gifFrame=0;gifTime=0;}
            if(now()>=gifTime){
                int n=int(p.info.extraFrames.size())+1;
                gifFrame=gifTime==0?0:(gifFrame+1)%n;
                p.texture=upload(gifFrame?p.info.extraFrames[gifFrame-1]:p.bitmap,p.texture);
                gifTime=now()+std::max(20,p.info.delays[gifFrame])/1000.;
                ++generation;
            }
            u.rect("animate").size(1,1).color(clear).onFrame([](float){}).build();
        }
        const auto& source=editing && editor.dirty()?edited:p.texture;
        if(!source){
            label(u,"loading",p.loaded?"无法读取这张图片":"正在载入…",0,h/2-19,w,38,15,full?darkPalette.gray:theme.gray,400,Align::Center);
            return;
        }
        int left=std::clamp(int(std::floor(rail*dpi))-originX,0,pixelsW);
        int right=std::clamp(int(std::ceil((rail+w)*dpi))-originX,0,pixelsW);
        int upper=std::clamp(int(std::floor(top*dpi))-originY,0,pixelsH);
        int lower=std::clamp(int(std::ceil((top+h)*dpi))-originY,0,pixelsH);
        if(left>=right || upper>=lower) return;
        auto area=visibleArea(pixelsW,pixelsH,left,upper,right,lower,t.turns);
        const bool moving=now()<t.previewUntil;
        if(moving) u.rect("refine").size(1,1).color(clear).onFrame([](float){}).build();
        Texture texture=p.info.extraFrames.empty()?images.sampler.sample(source,generation,area,moving):source;
        if(texture==source){
            left=upper=0; right=pixelsW; lower=pixelsH;
            area.w=area.width; area.h=area.height;
        }
        const float cx=px+(left+right)*.5f/dpi,cy=py+(upper+lower)*.5f/dpi;
        const float imageW=area.w/dpi,imageH=area.h/dpi;
        if(!full && (dw<5 || dh<5)) u.rect("tiny").position(px-2,py-2).size(dw+4,dh+4).color(clear).border(1,theme.green).build();
        u.image("photo").position(cx-imageW/2,cy-imageH/2).size(imageW,imageH)
            .texture(texture,generation).fit(eui::ImageFit::Stretch).rotate(t.turns*1.570796327f).build();
        if(editing && selection){
            float l=px+selection.x*scaleX,r=l+selection.w*scaleX,a=py+selection.y*scaleY,d=a+selection.h*scaleY;
            Color veil=rgb(0x0b1610,.51f);
            box(u,"mask.t",px,py,dw,a-py,veil);box(u,"mask.b",px,d,dw,py+dh-d,veil);
            box(u,"mask.l",px,a,l-px,d-a,veil);box(u,"mask.r",r,a,px+dw-r,d-a,veil);
            u.rect("selection").position(l,a).size(r-l,d-a).color(clear).border(1.5f,white).build();
            for(int n=1;n<=2;++n){
                box(u,"crop.h"+to_string(n),l,a+n*(d-a)/3,r-l,1,rgb(0xffffff,.55f));
                box(u,"crop.v"+to_string(n),l+n*(r-l)/3,a,1,d-a,rgb(0xffffff,.55f));
            }
            int n=0;
            for(float x:{l,r}) for(float y:{a,d}) box(u,"handle"+to_string(n++),x-4,y-4,8,8,white,2);
        }
    }).build();
    u.rect("canvas.hit").position(rail,top).size(w,h).color(clear)
        .acceptedButtons(eui::PointerButton::Left|eui::PointerButton::Middle)
        .onMove([this](auto&,auto&){return frame.pointerActivity();})
        .onScroll([this,w,h,top](auto& e){
            frame.pointerActivity();
            auto [x,y]=cursorPosition();
            zoom(std::pow(1.14f,std::clamp(wheel(e,60)/60,-4.f,4.f)),x-rail-w/2,y-top-h/2);
        })
        .onFileDrop(dropHandler())
        .onGesture([this](auto& e){frame.pointerActivity();if(e.scale>0) zoom(float(e.scale));})
        .onPress([=](auto& e,auto&){
            frame.pointerActivity();
            if(!editing || e.button!=eui::PointerButton::Left || tool==Tool::Move) return;
            auto [x,y]=point(e.x,e.y);
            startX=x;startY=y;start=selection;handles=0;
            if(tool==Tool::Crop){
                float pad=8/scale;
                if(start && x>=start.x-pad && x<=start.x+start.w+pad && y>=start.y-pad && y<=start.y+start.h+pad){
                    if(std::abs(x-start.x)<pad) handles|=1;
                    else if(std::abs(x-start.x-start.w)<pad) handles|=2;
                    if(std::abs(y-start.y)<pad) handles|=4;
                    else if(std::abs(y-start.y-start.h)<pad) handles|=8;
                    if(!handles) handles=16;
                }else selection={};
            } else if(x>=0&&y>=0&&x<iw&&y<ih) {
                changed=editor.beginStroke(x,y,brush,paint,tool==Tool::Mosaic);
            }
        }).onDrag([=](auto& e){
            if(active<0) return;
            frame.pointerActivity();
            if(!editing || tool==Tool::Move || e.button==eui::PointerButton::Middle){
                tab().dx+=float(e.deltaX)/dpi;tab().dy+=float(e.deltaY)/dpi;
                tab().preview();
                return;
            }
            auto [x,y]=point(e.x,e.y);
            if(tool!=Tool::Crop){if(editor.strokeTo(x,y)) changed=true;return;}
            if(handles==16){
                selection.x=std::clamp(start.x+x-startX,0.f,std::max(0.f,iw-start.w));
                selection.y=std::clamp(start.y+y-startY,0.f,std::max(0.f,ih-start.h));
                return;
            }
            float l=handles?start.x:startX,r=handles?start.x+start.w:x;
            float a=handles?start.y:startY,d=handles?start.y+start.h:y;
            if(handles&1)l=x;
            if(handles&2)r=x;
            if(handles&4)a=y;
            if(handles&8)d=y;
            l=std::clamp(l,0.f,float(iw));r=std::clamp(r,0.f,float(iw));
            a=std::clamp(a,0.f,float(ih));d=std::clamp(d,0.f,float(ih));
            selection={std::min(l,r),std::min(a,d),std::abs(r-l),std::abs(d-a)};
        }).onRelease([this](auto&,auto&){editor.endStroke();})
        .onClick([this]{
            if(!editing && active>=0 && now()-lastClick<.32) tab().reset();
            lastClick=now();
        }).focusable(false).cursor(eui::CursorShape::Arrow).build();
}
void Sprig::properties(Ui& u,float panel,float h){
    auto& p=images.current;
    float x=width-panel,top=60;
    box(u,"props.div",x,top,1,h,theme.line);
    label(u,"props","属性",x+18,top+4,150,41,18,theme.ink,650);
    button(u,"props.close","close","",width-46,top+8,31,31,[this]{tab().info=false;});
    float area=std::max(20.f,h-50);
    vector<std::pair<string,string>> fields;
    string ext=fs::u8path(p.path).extension().u8string();
    if(!ext.empty()) ext.erase(0,1);
    for(auto& c:ext) c=char(std::toupper((unsigned char)c));
    fields.emplace_back("尺寸",dimensions(p.info.width,p.info.height));
    if(images.video.active()){
        const auto& meta=images.video.info;
        if(meta.duration>0) fields.emplace_back("时长",videoTime(std::round(meta.duration)));
        if(!meta.codec.empty()) fields.emplace_back("视频编码",meta.codec);
        if(meta.fps>0){
            char rate[32];
            std::snprintf(rate,sizeof rate,"%.2f fps",meta.fps);
            fields.emplace_back("帧率",rate);
        }
        if(meta.angle) fields.emplace_back("旋转",to_string(meta.angle)+"°");
        if(meta.hdr) fields.emplace_back("色彩","HDR 转 SDR");
        fields.emplace_back("音频",meta.audio.empty()?"无音轨":meta.audio+(meta.silent?"（无法播放）":""));
    }
    if(p.reduced())
        fields.emplace_back("预览尺寸",dimensions(p.texture->descriptor().width,p.texture->descriptor().height));
    fields.emplace_back("格式",ext=="JPG"?"JPEG":ext);
    fields.emplace_back("大小",humanSize(p.bytes));
    fields.emplace_back("修改时间",p.modified);
    if(!p.created.empty()) fields.emplace_back("创建时间",p.created);
    fields.emplace_back("路径",p.path);
    int basic=int(fields.size());
    fields.insert(fields.end(),p.exif.fields.begin(),p.exif.fields.end());
    float offset=38;
    float keyWidth=std::min(89.f,panel*.31f),avail=panel-keyWidth-38;
    u.stack("props.body").position(x,top+48).size(panel,area).clip().content([&]{
        label(u,"filename",fs::u8path(p.path).filename().u8string(),18,-infoScroll,panel-35,32,15,theme.ink,600);
        for(int i=0;i<=int(fields.size());i++){
            if(i==basic && !images.video.active()){
                box(u,"meta.line",18,offset+6-infoScroll,panel-36,1,theme.line);
                label(u,"meta.title","拍摄信息",18,offset+14-infoScroll,panel-36,34,15,theme.green,600);
                offset+=53;
                if(p.exif.fields.empty()){
                    label(u,"none",p.loaded?"未读取到 EXIF 信息":"读取中…",18,offset-infoScroll,panel-30,27,13,theme.gray);
                    offset+=34;
                }
            }
            if(i==int(fields.size())) break;
            auto& [k,v]=fields[i];
            bool stacked=panel<230 || measure(k,13)>keyWidth-5;
            auto parts=wrapText(v,stacked?panel-38:avail);
            auto id="data."+to_string(i);
            float y=offset-infoScroll;
            float dy=stacked?21.f:0.f;
            if(y<area && y+dy+24+parts.size()*19>0){
                label(u,id+".name",k,18,y,stacked?panel-38:keyWidth-3,23,13,theme.gray);
                for(int n=0;n<int(parts.size());++n)
                    label(u,id+"."+to_string(n),parts[n],stacked?18:18+keyWidth,y+dy+19*n,stacked?panel-32:avail+6,23,13,theme.ink);
            }
            offset+=dy+std::max(28.f,10+19.f*parts.size());
        }
    }).build();
    float limit=std::max(0.f,offset-area+12);
    if(infoScroll>limit){infoScroll=limit; app::requestUpdate();}
    auto scrollInfo=[this,limit](const core::ScrollEvent& e){infoScroll=std::clamp(infoScroll-wheel(e,65),0.f,limit);};
    u.rect("props.scroll").position(x,top+48).size(panel,area).color(clear).onScroll(scrollInfo)
        .onDrag([this,limit](auto& e){infoScroll=std::clamp(infoScroll-float(e.deltaY)/dpi,0.f,limit);})
        .cursor(eui::CursorShape::Arrow).build();
    if(limit>0){
        float length=std::max(18.f,area*area/(limit+area));
        box(u,"props.bar",width-8,top+48+(area-length)*infoScroll/limit,4,length,theme.track,2);
        u.rect("props.drag").position(width-15,top+48).size(15,area).color(clear).onScroll(scrollInfo)
            .onDrag([=](auto& e){infoScroll=std::clamp(infoScroll+float(e.deltaY)/dpi*limit/(area-length),0.f,limit);}).build();
    }
}
} // namespace sprig
