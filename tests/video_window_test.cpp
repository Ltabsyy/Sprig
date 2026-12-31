// SPDX-License-Identifier: MIT
#include "app.hpp"
#include "platform.hpp"
#include <GLFW/glfw3.h>
#include <cmath>
#include <iostream>

namespace app {
int probe(sprig::Sprig& a,eui::Ui& ui,bool interactive){
    using namespace sprig;
    using Key=eui::InputKey;
    static const double start=now();
    static int step=0,clip=-1,still=-1,bad=-1;
    static double pausedAt=0,time=0,gridReady=0;
    auto& video=a.images.video;
    auto fail=[&](const string& message){
        std::cerr<<"Video step "<<step<<" "<<message<<" "<<video.error<<"\n";
        return -1;
    };
    auto key=[&](Key key){
        eui::KeyEvent event;
        event.key=key;
        a.key(event);
    };
    auto click=[&](const string& id){
        auto node=ui.find(id);
        if(!node || !node->onClick) return false;
        node->onClick();
        return true;
    };
    auto capture=[&](const char* name){
        if(!std::getenv("SPRIG_TEST_SHOTS")) return true;
        const auto target=fs::u8path(a.options.profile)/name;
        std::error_code ec;
        fs::remove(target,ec);
        return snapshot(target.u8string());
    };
    if(interactive || !a.options.silentDevice) return fail("must run hidden and silent");
    if(now()-start>22) return fail("timeout");
    if(step!=8 && !video.error.empty()) return fail("unexpected playback failure");
    switch(step){
    case 0:{
        if(!a.library.ready || a.library.busy || a.images.busy() || !ui.find("thumb.0")) return 0;
        const auto& photos=a.library.photos();
        for(int i=0;i<int(photos.size());++i){
            if(photos[i].name=="vp8.webm") clip=i;
            if(photos[i].name=="photo.jpg") still=i;
            if(photos[i].name=="av1.mkv") bad=i;
        }
        if(clip<0 || still<0 || bad<0) return fail("missing mixed media");
        string id="thumb."+to_string(clip);
        if(!ui.find(id+".image") || !ui.find(id+".play") || !ui.find(id+".time") ||
           ui.find(id+".time")->text!="0:02") return fail("poster or duration");
        if(!gridReady){gridReady=now();return 0;}
        if(now()-gridReady<.12) return 0;
        if(!capture("grid.png")) return fail("grid capture");
        eui::PointerEvent p;
        p.x=p.y=40*a.dpi;
        p.action=eui::PointerAction::Release;
        ui.find(id)->onRelease(p,{0,0,120*a.dpi,120*a.dpi});
        ++step; break;
    }
    case 1:
        if(!video.ready || video.position<.2) return 0;
        if(!ui.find("video.frame") || !ui.find("video.volume") || ui.find("edit") ||
           !click("video.play") || video.playing()) return fail("video toolbar");
        key(Key::E);
        if(a.editing) return fail("editor");
        key(Key::I);
        pausedAt=video.position;
        time=now();
        ++step; break;
    case 2:{
        if(now()-time<.2) return 0;
        if(!ui.find("props") || ui.find("meta.title") || video.position!=pausedAt ||
           !capture("video.png")) return fail("properties/pause");
        bool muted=a.prefs.muted;
        key(Key::M);
        if(muted==a.prefs.muted || !click("video.mute") || muted!=a.prefs.muted) return fail("mute");
        auto slider=ui.find("video.seek");
        if(!slider || !slider->onPress || !slider->onRelease) return fail("seek");
        eui::PointerEvent p;
        p.x=(slider->x+slider->width.value*.5)*a.dpi;
        p.action=eui::PointerAction::Press;
        slider->onPress(p,{});
        p.action=eui::PointerAction::Release;
        slider->onRelease(p,{});
        ++step; break;
    }
    case 3:
        if(!video.ready) return 0;
        if(!video.paused || std::abs(video.position-1)>.05) return fail("seek target");
        key(Key::F11);
        ++step; break;
    case 4:
        if(!a.frame.fullscreen() || !ui.find("video.frame") || !ui.find("video.play") ||
           ui.find("props") || glfwGetWindowMonitor(glfwGetCurrentContext())) return fail("hidden fullscreen");
        time=now();
        step=10; break;
    case 10:{
        if(now()-time<1.9) return 0;
        auto target=ui.find("video.canvas");
        if(ui.find("video.play") || !target || !target->onMove) return fail("idle controls");
        eui::PointerEvent e;
        target->onMove(e,{});
        ++step; break;
    }
    case 11:
        if(!ui.find("video.play")) return fail("wake controls");
        key(Key::Space);
        if(!video.playing()) return fail("resume");
        step=5; break;
    case 5:
        if(!video.ended) return 0;
        key(Key::Escape);
        key(Key::I);
        key(Key::Space);
        ++step; break;
    case 6:
        if(!video.ready) return 0;
        if(!video.playing() || a.frame.fullscreen() || !click("star")) return fail("restart");
        a.selectPhoto(still);
        ++step; break;
    case 7:
        if(!a.images.current.loaded) return 0;
        if(video.active() || ui.find("video.frame") || !ui.find("edit") || !a.images.current.texture)
            return fail("return to photo");
        a.selectPhoto(bad);
        ++step; break;
    case 8:
        if(video.waiting()) return 0;
        if(video.error.find("av1")==string::npos || !ui.find("video.message")) return fail("unsupported video");
        a.selectPhoto(clip);
        ++step; break;
    case 9:
        if(!video.ready) return 0;
        if(!click("star") || !click("back") || a.viewing || video.active()) return fail("back to album");
        return 1;
    }
    return 0;
}
} // namespace app
