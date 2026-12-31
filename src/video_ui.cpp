// SPDX-License-Identifier: MIT
#include "app.hpp"
#include "platform.hpp"
#include <cmath>

namespace sprig {
void Sprig::setVolume(int level,bool muted){
    prefs.volume=std::clamp(level,0,100);
    prefs.muted=muted;
    images.video.volume(muted?0:prefs.volume/100.f);
}
void Sprig::videoCanvas(Ui& u,float w,float h,float top){
    const auto& movie=images.video;
    const bool full=frame.fullscreen();
    if(full) box(u,"canvas.bg",-2,-2,w+4,h+4,rgb(0));
    else box(u,"canvas.bg",rail,top,w,h,theme.canvas);
    if(movie.stream){
        const bool tall=movie.info.angle%180!=0;
        const float ratio=float(movie.info.aspect);
        const float iw=std::min(tall?h:w,(tall?w:h)*ratio);
        const float ih=iw/ratio;
        images.video.displaySize(std::max(iw,ih)*dpi);
        u.image("video.frame").stream(movie.stream).position(rail+(w-iw)/2,top+(h-ih)/2)
            .size(iw,ih).fit(eui::ImageFit::Stretch)
            .rotate(float(-movie.info.angle*3.14159265/180)).build();
    }else{
        label(u,"video.message",movie.error.empty()?"正在打开视频…":movie.error,
              rail+6,top+h/2-20,w-12,40,14,full?darkPalette.gray:theme.gray,400,Align::Center);
    }
    u.rect("video.canvas").position(rail,top).size(w,h).color(clear).focusable(false)
        .onMove([this](auto&,auto&){return frame.pointerActivity();})
        .cursor(eui::CursorShape::Arrow).onClick([this]{
            frame.pointerActivity();
            if(now()-lastClick<.32){
                images.video.toggle(); // Undo the first click before changing the window.
                fullscreen(!frame.fullscreen());
            }else{
                lastClick=now();
                images.video.toggle();
            }
        }).build();
    if(movie.playing() || movie.waiting())
        u.rect("video.clock").size(1,1).color(clear).onFrame([](float){}).build();
    if(full && (frame.cursorVisible() || scrub>=0)) videoControls(u);
}
void Sprig::videoControls(Ui& u){
    const auto& movie=images.video;
    const bool full=frame.fullscreen();
    const float bar=full?std::min(width-40,1000.f):width-rail;
    const float left=full?(width-bar)/2:rail;
    const float y=height-(full?68:45);
    const auto original=theme;
    if(full){
        theme=darkPalette;
        box(u,"video.bar",left,y-11,bar,56,rgb(0x101916,.9f),14);
    }else box(u,"footer.line",left,y-11,bar,1,theme.line);
    auto control=[&](const string& id,const string& glyph,const string& title,float x,Action action,Style style=Normal){
        button(u,id,glyph,"",x,y,34,34,std::move(action),style);
        u.find(id)->accessibleName=title;
        if(!full) hint(u,id,title);
    };
    control("video.play",movie.playing()?"pause":movie.ended?"restore":"play",
        movie.playing()?"暂停  空格":movie.ended?"重新播放  空格":"播放  空格",left+12,[this]{images.video.toggle();});
    float right=left+bar-46;
    control("fullscreen",full?"shrink":"fullscreen",full?"退出全屏  Esc":"全屏  F11",right,[this,full]{fullscreen(!full);});
    if(!full){
        right-=38;
        control("info","info","属性  I",right,[this]{tab().info=!tab().info;infoScroll=0;},tab().info?Selected:Normal);
        if(tab().list){
            right-=38;
            control("star",isFavorite()?"love":"heart",isFavorite()?"取消收藏  F":"收藏  F",right,
                    [this]{favorite();},isFavorite()?Selected:Normal);
        }
    }
    const bool sound=!movie.info.audio.empty() && !movie.info.silent;
    const bool mute=prefs.muted || prefs.volume==0;
    if(bar>=596 && sound){
        const float volume=bar>=780?82:54;
        right-=volume+22;
        slider(u,"video.volume",right,y+17,volume,mute?0:prefs.volume/100.f,
               [this](float value){setVolume(int(std::round(value*100)),false);});
        u.find("video.volume")->accessibleName="音量";
    }
    right-=40;
    control("video.mute",!sound || mute?"silent":"sound",
            !sound?(movie.info.silent?"此音轨无法播放":"无音轨"):mute?"取消静音  M":"静音  M",right,
            [this]{setVolume(prefs.volume?prefs.volume:70,!prefs.muted && prefs.volume!=0);},sound?Normal:Disabled);
    const double duration=movie.info.duration;
    const double position=scrub>=0?scrub:movie.position;
    const string elapsed=videoTime(movie.ended && scrub<0?std::round(position):position);
    const string total=duration>0?videoTime(std::round(duration)):"–:––";
    const float textWidth=total.size()>5?72.f:50.f;
    const float start=left+58+textWidth;
    const float length=std::max(16.f,right-16-textWidth-start);
    label(u,"video.elapsed",elapsed,left+47,y,textWidth,34,13,theme.ink,500,Align::Center);
    label(u,"video.duration",total,start+length+10,y,textWidth,34,13,theme.gray,400,Align::Center);
    const float mark=duration>0?length*float(std::clamp(position/duration,0.,1.)):0;
    box(u,"video.track",start,y+15,length,4,theme.track,2);
    if(duration>0 && movie.error.empty()){
        box(u,"video.fill",start,y+15,mark,4,theme.green,2);
        box(u,"video.head",start+mark-6,y+11,12,12,theme.green,6);
        auto drag=[=](double x){scrub=duration*std::clamp((float(x)/dpi-start)/length,0.f,1.f);};
        u.rect("video.seek").position(start-6,y+2).size(length+12,30).color(clear)
            .accessibleName("播放进度").onPress([drag](auto& e,auto&){drag(e.x);})
            .onDrag([drag](auto& e){drag(e.x);})
            .onRelease([this](auto& e,auto&){
                if(scrub>=0 && e.action==eui::PointerAction::Release) images.video.seek(scrub);
                scrub=-1;
            }).build();
    }
    theme=original;
}
} // namespace sprig
