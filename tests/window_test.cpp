// SPDX-License-Identifier: MIT
#include "app.hpp"
#include "branding.hpp"
#include "platform.hpp"
#include "core/input/input_state.h"
#include <cmath>
#include <cstdlib>
#include <iostream>
#ifdef _WIN32
#include "frame_checks.hpp"
#else
#include <GLFW/glfw3.h>
#endif
#include <glad/glad.h>

// Run the same app and GPU path as the product. Exercise the callbacks actually
// attached to EUI nodes; this executable only uses the dedicated fixture profile.
namespace app {
static const char* checkSampler() {
    using namespace sprig;
    PhotoSampler sampler;
    Bitmap pattern{64,64,vector<unsigned char>(64*64*4,255)};
    for(int y=0;y<64;y++) for(int x=0;x<64;x++){
        auto p=pattern.rgba.data()+(y*64+x)*4;
        if(x<32) p[0]=p[1]=p[2]=((x+y)%2)*255;
        else {p[0]=p[3]=(x%2)*255;p[1]=0;p[2]=255-p[3];}
    }
    auto source=upload(pattern);
    glPixelStorei(GL_PACK_ROW_LENGTH,31);
    auto original=readTexture(source);
    GLint row=0;
    glGetIntegerv(GL_PACK_ROW_LENGTH,&row);
    glPixelStorei(GL_PACK_ROW_LENGTH,0);
    if(row!=31 || original.rgba!=pattern.rgba) return "raw texture pixels or pack state";
    if(!source || sampler.sample(source,0,{64,64,8,2,40,50},false)!=source)
        return "identity filter";
    for(bool moving:{true,false}){
        SampleArea area{16,16,2,1,12,10};
        auto tex=sampler.sample(source,0,area,moving);
        if(!tex || tex->descriptor().width!=12 || tex->descriptor().height!=10 ||
           sampler.sample(source,0,area,moving)!=tex) return "visible area filter or cache";
        const auto b=readTexture(tex);
        if(!b) return "filtered pixels";
        auto p=b.rgba.data()+(5*12+1)*4;
        if(std::abs(p[0]-188)>2 || p[0]!=p[1] || p[1]!=p[2] || p[3]!=255)
            return moving?"trilinear light level":"Lanczos light level";
        auto q=b.rgba.data()+(5*12+10)*4;
        if(q[0]<253 || q[1]!=0 || q[2]!=0 || std::abs(q[3]-128)>2)
            return moving?"trilinear alpha":"Lanczos alpha";
    }
    for(int y=0;y<64;y++) for(int x=0;x<64;x++){
        auto p=pattern.rgba.data()+(y*64+x)*4;
        p[0]=p[1]=p[2]=x<32?65:204; p[3]=255;
    }
    source=upload(pattern,source);
    auto quick=readTexture(sampler.sample(source,1,{512,512,200,300,120,1},true));
    if(quick.width!=120 || quick.rgba[0]!=65 || quick.rgba[119*4]!=204) return "live magnification";
    auto large=readTexture(sampler.sample(source,1,{512,512,200,300,120,1},false));
    if(large.width!=120 || large.rgba[0]!=65 || large.rgba[119*4]!=204) return "panned zoom";
    for(int i=0;i<120;i++) if(large.rgba[i*4]<64 || large.rgba[i*4]>205)
        return "magnification ringing";
    std::fill(pattern.rgba.begin(),pattern.rgba.end(),255);
    source=upload(pattern,source);
    auto updated=readTexture(sampler.sample(source,2,{512,512,200,300,120,1},false));
    if(!updated || updated.rgba[0]!=255)
        return "stale edited texture";
    return nullptr;
}

int probe(sprig::Sprig& a,eui::Ui& ui,bool interactive){
    using namespace sprig;
    using Key=eui::InputKey;
    static const auto started=now();
    static int stage=0;
    static bool favorite=false;
    static float beforeEdit=0;
    static vector<Photo> neighbors;
    static fs::path large;
    static const Bitmap pixels{3,2,{51,52,53,255, 65,66,67,71, 90,91,92,0,
                                    10,11,12,128, 20,21,22,36, 30,31,32,255}};
    static fs::path scrollFolder;
    static fs::path trip,outing;
    static const auto deep=fs::u8path("杭州/西湖风景区/白堤/断桥/夜景");
    static std::size_t beforeImport=0;
    static int tripId=0,outingId=0,nightId=0,bridgeId=0,promotedId=0;
    static const string dawnName="黄昏与晨曦 · 海岸线与漫长假期里的第一场日出";
    static int cityId=0,dawnId=0,otherTab=0;
    static std::weak_ptr<const vector<Photo>> otherGallery;
    static float cardsY=0,gridX=0,gridW=0,addX=0,addY=0;
    static GLFWcursorposfun cursorMotion=nullptr;
    static int scrollRoot=0;
    static float albumY=0,allY=0,favoritesY=0;
    static int normalW=0,normalH=0,initialW=0,initialH=0;
#ifdef _WIN32
    static RECT normalBounds{},maximizedBounds{};
#endif
    static double stageStarted=started;
    static std::uint64_t revision=0;
    auto fail=[&](const char* error) {
        std::cerr<<"Stage "<<stage<<": "<<error<<"\n";
        if(a.frame.fullscreen()){
            auto window=glfwGetCurrentContext();
            int w=0,h=0;
            glfwGetFramebufferSize(window,&w,&h);
            std::cerr<<"framebuffer "<<w<<"x"<<h<<", layout "<<a.width<<"x"<<a.height<<", dpi "<<a.dpi
               <<", focused "<<glfwGetWindowAttrib(window,GLFW_FOCUSED)
               <<", iconified "<<glfwGetWindowAttrib(window,GLFW_ICONIFIED)<<"\n";
            std::cerr<<"image "<<a.images.current.path<<" loaded "<<a.images.current.loaded<<"\n";
            if(auto p=ui.find("photo"))
                std::cerr<<"photo "<<p->x<<" "<<p->y<<" "<<p->width.value<<"x"<<p->height.value<<"\n";
            const auto capture=fs::u8path(a.options.profile)/("failed-"+to_string(std::uint64_t(started*1000))+".png");
            snapshot(capture.u8string());
        }
        return -stage-10;
    };
    auto dir=[](int id){return "dir"+to_string(id);};
    auto treeRow=[](int id){return "tree."+to_string(id);};
    // Compare declared bounds. Layout has not committed the current frame yet.
    static vector<float> rootLayout;
    auto albumBounds=[&](int id){
        vector<float> bounds;
        const auto row=dir(id);
        for(const auto& part:{row,row+".name",row+".toggle",row+".more",string("add")}){
            auto n=ui.find(part);
            if(!n) return vector<float>{};
            bounds.insert(bounds.end(),{n->x,n->width.value});
        }
        return bounds;
    };
    auto card=[&](int id){
        const auto& cards=a.library.cards();
        for(int i=0;i<int(cards.size());++i) if(cards[i].id==id) return "folder.card."+to_string(i);
        return string{};
    };
    // Exercise hit testing and event routing without moving the system cursor.
    enum Gesture {Move,Left,Right};
    auto point=[&](float x,float y,Gesture gesture=Move){
        auto window=glfwGetCurrentContext();
        int w,h;
        glfwGetWindowSize(window,&w,&h);
        x*=w/a.width;
        y*=h/a.height;
        core::queuePointerMotion(window,x,y,{},{});
        if(gesture==Move) return;
        auto button=gesture==Left?core::PointerButton::Left:core::PointerButton::Right;
        core::queuePointerButton(window,x,y,button,core::PointerAction::Press,{});
        core::queuePointerButton(window,x,y,button,core::PointerAction::Release,{});
    };
    auto rightClick=[&](const string& id){
        auto node=ui.find(id);
        if(!node || !node->onContextMenu) return false;
        eui::PointerEvent e;
        e.action=eui::PointerAction::Release;
        e.button=eui::PointerButton::Right;
        e.x=node->frame.x+5;e.y=node->frame.y+6;
        node->onContextMenu(e,{});
        return a.modal==Modal::AlbumMenu;
    };
    auto click=[&](const string& id){
        auto p=ui.find(id);
        if(!p || !p->onClick) return false;
        p->onClick();return true;
    };
    auto clickHeart=[&]{
        auto thumb=ui.find("thumb.0");
        if(!thumb || !thumb->onRelease) return false;
        eui::PointerEvent e;
        e.action=eui::PointerAction::Release;
        e.x=106*a.dpi;e.y=14*a.dpi;
        thumb->onRelease(e,{0,0,120*a.dpi,120*a.dpi});
        return true;
    };
    auto press=[&](Key key,bool ctrl=false){
        eui::KeyEvent k; k.key=key;k.modifiers.control=ctrl;k.modifiers.super=ctrl;
        a.key(k);
    };
    static const bool shots=std::getenv("SPRIG_TEST_SHOTS")!=nullptr;
    static bool captureFailed=false;
    auto captureStage=[&](const char* name){
        if(shots){
            const auto path=fs::u8path(a.options.profile)/(string(name)+"-"+to_string(std::uint64_t(started*1000))+".png");
            if(!snapshot(path.u8string())){
                std::cerr<<"Could not capture "<<path.u8string()<<"\n";
                captureFailed=true;
            }
        }
    };
    auto readScreen=[&]{
        auto capture=large;
        capture.replace_extension(".screen.png");
        if(!snapshot(capture.u8string())) return Bitmap{};
        auto screen=decode(capture.u8string());
        fs::remove(capture);
        return screen;
    };
    auto disabled=[&](const char* id){
        auto node=ui.find(id);
        return node && node->disabled && !node->onClick;
    };
    auto separated=[&](const string& left,const string& right){
        auto l=ui.find(left),r=ui.find(right);
        return l && r && l->x+l->width.value<=r->x;
    };
    auto dragSidebar=[&](float x){
        auto split=ui.find("rail.split");
        if(!split || !split->onDrag || !split->onPress || !split->onRelease || !split->onHoverChanged) return false;
        eui::PointerEvent p;
        p.x=(a.rail+2)*a.dpi;
        split->onHoverChanged(true);
        split->onPress(p,{});
        core::dsl::DragEvent drag;
        drag.x=(x+2)*a.dpi;
        split->onDrag(drag);
        p.x=drag.x;
        split->onRelease(p,{});
        split->onHoverChanged(false);
        return true;
    };
    auto galleryAt=[&](int index,float stepsFromCenter=0){
        const auto id="gallery."+to_string(index);
        auto strip=ui.find("gallery.strip"),tile=ui.find(id);
        if(!strip || !strip->clip || !tile) return false;
        const float center=strip->x+tile->x+tile->width.value/2;
        const float expected=(a.rail+a.width)/2+stepsFromCenter*(tile->width.value+8);
        auto outline=ui.find(id+".outline");
        if(index==a.tab().index){
            if(!outline || std::abs(strip->x+outline->x+outline->width.value/2-expected)>.01f) return false;
        }else if(outline) return false;
        return std::abs(center-expected)<.01f;
    };
    auto fullscreenFits=[&]{
        if(!a.frame.fullscreen() || bool(glfwGetWindowMonitor(glfwGetCurrentContext()))!=interactive) return false;
        int w=0,h=0;
        glfwGetFramebufferSize(glfwGetCurrentContext(),&w,&h);
        if(std::abs(a.width*a.dpi-w)>1 || std::abs(a.height*a.dpi-h)>1) return false;
#ifdef _WIN32
        if(interactive && !frame_test::Window(a.dpi).coversMonitor()) return false;
#endif
        for(auto id:{"rail","tab.0","back","frame.2","props","footer.line","fullscreen","hint"})
            if(ui.find(id)) return false;
        auto hit=ui.find("canvas.hit"),bg=ui.find("canvas.bg"),image=ui.find("photo");
        if(!hit || !bg || !image || !image->gpuImage || hit->x!=0 || hit->y!=0 ||
           hit->width.value!=a.width || hit->height.value!=a.height ||
           bg->color.r || bg->color.g || bg->color.b || bg->color.a!=1) return false;
        auto& info=a.images.current.info;
        float scale=std::min(a.width/info.width,a.height/info.height);
        return std::abs(image->width.value-info.width*scale)*a.dpi<1 &&
               std::abs(image->height.value-info.height*scale)*a.dpi<1 &&
               std::abs(2*image->x+image->width.value-a.width)*a.dpi<1.1f &&
               std::abs(2*image->y+image->height.value-a.height)*a.dpi<1.1f;
    };
#ifdef _WIN32
    if(!interactive){
        auto hwnd=glfwGetWin32Window(glfwGetCurrentContext());
        if(IsWindowVisible(hwnd) || IsZoomed(hwnd) || GetForegroundWindow()==hwnd || GetCapture()==hwnd)
            return fail("background test took over the desktop");
    }
#endif
    if(captureFailed) return fail("stage capture failed");
    if(now()-started>70) return fail("timeout");
    if(!a.library.ready || a.library.busy || a.library.revision<a.filterRevision) return 0;
    if(stage==0){
        // Start with the application defaults even when reusing a test profile.
        static bool initialized=false;
        if(!initialized){
            initialized=true;
            std::cout<<(interactive?"Interactive":"Hidden")<<" window, OpenGL "<<glGetString(GL_RENDERER)<<"\n";
            a.prefs={};
            a.applyFilter();
            return 0;
        }
        if(a.library.photos().empty() || a.images.busy()) return 0;
        if(humanSize(1024)!="1.0 KiB" || humanSize(1048576)!="1.00 MiB" ||
           humanSize(1572864)!="1.50 MiB" || humanSize(1350000)!="1.29 MiB")
            return fail("file size precision");
        auto add=ui.find("add");
        if(!add || add->color.a!=0 || add->color.r!=add->hoverColor.r ||
           add->color.g!=add->hoverColor.g || add->color.b!=add->hoverColor.b ||
           add->hoverColor.a<=0 || add->hoverColor.a>.12f) return fail("hover should fade one light tint");
#ifdef _WIN32
        static frame_test::Probe frame;
        if(auto error=frame.check(a,ui,interactive)) return fail(error);
        if(!frame.complete()) return 0;
#endif
        if(auto error=checkSampler()) return fail(error);
        glfwGetWindowSize(glfwGetCurrentContext(),&initialW,&initialH);
        if(!dragSidebar(120) || a.prefs.railWidth!=196 || !dragSidebar(a.width)) return fail("sidebar drag");
        const int limit=std::clamp(std::min(int(a.width*.32f),int(a.width)-524),196,340);
        if(a.prefs.railWidth!=limit || !dragSidebar(294) || a.prefs.railWidth!=std::min(294,limit))
            return fail("sidebar bounds and grab offset");
        Preferences saved;
        if(!saved.load(fs::u8path(a.options.profile)) || saved.railWidth!=a.prefs.railWidth)
            return fail("sidebar width not saved");
        if(!ui.find("thumb.0.image")) return fail("missing thumbnail");
        auto icon=ui.find("theme.i");
        if(!icon || !icon->gpuImage || icon->gpuImage->descriptor().width!=std::lround(18*a.dpi))
            return fail("icon was not rasterized at the display resolution");
        auto thumb=ui.find("thumb.0.image")->gpuImage;
        if(!thumb || thumb->descriptor().width!=thumb->descriptor().height ||
           thumb->descriptor().width<std::min(320L,std::lround(a.grid.tileSize*a.dpi)))
            return fail("insufficient thumbnail resolution");
        auto target=ui.find("thumb.0");
        if(!target || !target->onRelease) return fail("missing open action");
        eui::PointerEvent e;
        e.action=eui::PointerAction::Release;e.x=e.y=60;
        target->onRelease(e,{0,0,120,120});
    }else if(stage==1){
        if(a.active<0) return fail("no tab");
        if(!a.images.current.loaded) return 0;
        if(a.rail!=a.prefs.railWidth || !ui.find("rail.split")) return fail("viewer sidebar width");
#ifdef _WIN32
        frame_test::Window window(a.dpi);
        for(auto id:{"tab.0","tab.0.close","tab.new"})
            if(!window.clientControl(ui,id)) return fail(id);
#endif
        if(!ui.find("photo") || !a.images.current.texture || a.images.current.info.width!=320) return fail("oriented photo");
        if(a.fit*a.dpi>1.0001f) return fail("small photos should not be enlarged");
        if(!click("info")) return fail("properties");
    }else if(stage==2){
        if(!ui.find("meta.title") || !ui.find("data.7.0") || a.images.current.exif.fields.empty()) return fail("metadata missing");
        auto info=a.tab().info;
        press(Key::M);
        if(a.editing || info!=a.tab().info) return fail("unexpected M shortcut");
        favorite=a.isFavorite();
        if(!click("star")) return fail("favorite");
        press(Key::R);press(Key::Equal);
        if(a.tab().turns!=1 || a.tab().zoom<=1) return fail("view transforms");
        beforeEdit=a.rail;
        if(!click("edit")) return fail("editor");
    }else if(stage==3){
        if(a.edited || a.editor.image().rgba!=decode(a.tab().path).rgba) return fail("oriented edit pixels");
        if(!a.editing || a.tab().turns || !a.tab().info || ui.find("props") || ui.find("preview") ||
           !ui.find("rail") || !ui.find("rail.split") || a.rail!=beforeEdit || ui.find("next") || ui.find("star"))
            return fail("editor panels");
        auto hit=ui.find("canvas.hit");
        if(!hit || !hit->onPress || !hit->onDrag || hit->x!=a.rail || hit->width.value!=a.width-a.rail ||
           hit->height.value<a.height-167) return fail("editor canvas beside sidebar");
        if(!a.selection){
            if(!disabled("undo") || !disabled("redo") || !disabled("crop.apply") || ui.find("rotate") ||
               !ui.find("turn.l")) return fail("initial edit actions");
            eui::PointerEvent p;
            p.button=eui::PointerButton::Left;
            p.x=(hit->x+hit->width.value/2)*a.dpi;
            p.y=(hit->y+hit->height.value/2)*a.dpi;
            hit->onPress(p,{});
            core::dsl::DragEvent drag;
            drag.x=p.x+34*a.dpi;drag.y=p.y+35*a.dpi;drag.button=p.button;
            hit->onDrag(drag); hit->onRelease(p,{});
            if(!a.selection) return fail("crop handles");
            return 0;
        }
        if(!ui.find("size")) return fail("missing crop dimensions");
        const auto output=ui.find("size")->text;
        press(Key::Y,true);
        if(!a.selection) return fail("disabled redo cleared pending selection");
        press(Key::Enter);
        if(!a.dirty() || a.editor.image().width>=320) return fail("crop");
        if(output!="输出  "+to_string(a.editor.image().width)+" × "+to_string(a.editor.image().height))
            return fail("crop did not match the previewed output dimensions");
        press(Key::Z,true);
        if(a.dirty() || a.editor.image().width!=320) return fail("undo");
        press(Key::Y,true);
        if(!a.dirty()) return fail("redo");
#ifdef _WIN32
        if(interactive){
            if(!frame_test::Window(a.dpi).clickClose()) return fail("custom close");
        }else{
            // Test the native close callback without capturing the desktop mouse.
            SendMessageW(frame_test::Window(a.dpi).hwnd,WM_CLOSE,0,0);
        }
#else
        if(a.closing()) return fail("dirty guard");
#endif
        if(a.modal!=Modal::Unsaved) return fail("close bypassed dirty guard");
    }else if(stage==4){
        if(!ui.find("discard") || a.modal!=Modal::Unsaved) return fail("exit dialog");
        press(Key::Escape);press(Key::W,true);
    }else if(stage==5){
        if(!click("discard") || a.active!=-1 || a.editing) return fail("discard & close");
    }else if(stage==6){
        if(!click("all")) return fail("return");
    }else if(stage==7){
        if(a.library.photos().empty() || a.library.isFavorite(a.library.photos()[0].path)==favorite) return 0;
        if(a.modal==Modal::None){
            if(!a.grid.days.empty() || !a.grid.ticks.empty() || !click("jump") || a.modal!=Modal::Date)
                return fail("continuous grid should defer date indexing until a jump");
            return 0;
        }
        if(a.modal!=Modal::Date || a.grid.days.empty() || !a.grid.ticks.empty() || !click("period0"))
            return fail("date jump without grouping or timeline");
        if(!click("settings")) return fail("settings");
    }else if(stage==8){
        if(a.grid.grouped || ui.find("date.0") || ui.find("axis") || ui.find("thumb.0.name"))
            return fail("default album display");
        if(a.prefs.sidebarTree || !ui.find("sidebarTree") || !click("group") || !click("timeline") || !click("names")) return fail("preferences");
        press(Key::Escape);
        if(!clickHeart()) return fail("thumbnail favorite action");
        a.prefs.setTile(32);
    }else if(stage==9){
        if(a.library.photos().empty() || a.library.isFavorite(a.library.photos()[0].path)!=favorite) return 0;
        if(!ui.find("thumb.0") || !ui.find("thumb.0.name")) return fail("no compact thumbnail/caption");
        if(a.grid.tileSize<29 || a.grid.tileSize>34 || a.grid.gap>2.5f) return fail("wrong tile size or gap");
        eui::PointerEvent e;
        e.action=eui::PointerAction::Release;
        e.x=e.y=16*a.dpi;
        auto edge=32*a.dpi;
        ui.find("thumb.0")->onRelease(e,{0,0,edge,edge});
        if(a.active<0) return fail("center of a 32 px tile must open, not favorite");
        a.prefs.setTile(Preferences::tileDefault);
        press(Key::Escape);
    }else if(stage==10){
        if(!a.grid.grouped || !ui.find("axis") || !ui.find("date.0")) return fail("date view");
        revision=a.library.revision;
        if(!click("theme") || !click("sort") || !click("direction")) return fail("album controls");
        if(!a.prefs.dark || a.prefs.order.key!=SortKey::Name || !a.prefs.order.ascending) return fail("album order/theme");
        a.prefs.dark=a.prefs.showNames=a.prefs.order.ascending=false;
        a.prefs.order.key=SortKey::Modified;
        a.loadSettings();
        if(!a.prefs.dark || !a.prefs.showNames || a.prefs.order.key!=SortKey::Name || !a.prefs.order.ascending)
            return fail("saved preferences");
    }else if(stage==11){
        if(a.library.revision<=revision) return 0;
        if(a.grid.grouped || ui.find("axis") || ui.find("jump") || ui.find("date.0") ||
           !a.prefs.grouped || !a.prefs.timeline || !ui.find("thumb.0.name")) return fail("name sort and date settings");
        if(!ui.find("page") || ui.find("page")->color.r>.25f) return fail("dark surface");
        if(!click("settings")) return fail("reopen settings");
    }else if(stage==12){
        if(!ui.find("about.license") || ui.find("about.license")->text.find("MIT")==string::npos)
            return fail("license");
        const auto expectedName=string("枝头 Sprig  ")+sprig::version;
        if(!ui.find("about.name") || ui.find("about.name")->text!=expectedName ||
           !ui.find("link.title") || ui.find("link.title")->text!="github.com/Ltabsyy/Sprig" ||
           !ui.find("link") || !ui.find("link")->onClick) return fail("settings version and repository");
        if(shots && now()-stageStarted<.15) return 0;
        captureStage("about");
        if(!click("names") || a.prefs.showNames) return fail("hide filenames");
        press(Key::Escape);
    }else if(stage==13){
        if(ui.find("thumb.0.name") || !click("sort")) return fail("restore time view");
        if(a.prefs.order.key!=SortKey::Modified || !a.prefs.order.ascending) return fail("independent sort direction");
        if(!click("direction") || !click("theme")) return fail("restore settings");
        revision=a.library.revision;
    }else if(stage==14){
        if(a.library.revision<=revision) return 0;
        if(!a.grid.grouped || !ui.find("axis") || !ui.find("date.0") || a.prefs.dark) return fail("time view restored");
        auto window=glfwGetCurrentContext();
        int w=0,h=0,fw=0,fh=0;
        glfwGetWindowSize(window,&w,&h);
        glfwGetFramebufferSize(window,&fw,&fh);
        glfwSetWindowSize(window,int(std::ceil(720*a.dpi*w/fw)),int(std::ceil(485*a.dpi*h/fh)));
    }else if(stage==15){
        if(now()-stageStarted<.2) return 0;
        if(a.rail<196 || a.rail>a.width-523 || a.prefs.railWidth!=beforeEdit) return fail("temporary width clamp");
        auto title=ui.find("album"),sort=ui.find("sort"),direction=ui.find("direction"),refresh=ui.find("refresh");
        if(!title || !sort || !direction || !refresh || title->y<sort->y+sort->height.value ||
           !separated("direction","search") || !separated("search","refresh") ||
           sort->x+sort->width.value>direction->x || direction->x+direction->width.value>refresh->x)
            return fail("overlapping compact toolbar");
        if(!click("collapse")) return fail("collapse sidebar");
    }else if(stage==16){
        auto sun=ui.find("theme"),settings=ui.find("settings"),view=ui.find("view");
        if(ui.find("rail.split") || !sun || !settings || !view || sun->y+sun->height.value>settings->y ||
           view->y+view->height.value>sun->y) return fail("overlapping sidebar");
        if(!click("collapse")) return fail("expand sidebar");
        // Render a real high-resolution fixture, then check the front buffer.
        // A GPU resource may be present in the layout but rejected by EUI.
        large=fs::u8path(a.options.profile)/("large-"+to_string(std::uint64_t(now()*1e6))+".png");
        Bitmap solid{3840,2160,vector<unsigned char>(3840*2160*4,255)};
        for(std::size_t i=0;i<solid.rgba.size();i+=4){
            solid.rgba[i]=19; solid.rgba[i+1]=134; solid.rgba[i+2]=90;
            const int x=int(i/4%3840);
            if(std::abs(x-1920)<96) solid.rgba[i]=solid.rgba[i+1]=solid.rgba[i+2]=(x%2)*255;
        }
        if(!savePngCopy(solid,large.u8string())) return fail("large preview fixture");
        auto order=std::make_shared<vector<Photo>>();
        order->push_back({large.u8string()});
        order->push_back(a.library.photos().front());
        a.open({large.u8string(),order,0});
        for(bool changedSize:{false,true}){
            auto replaced=std::make_shared<vector<Photo>>(*order);
            if(changedSize) ++replaced->back().bytes;
            else ++replaced->back().modified;
            a.open({large.u8string(),replaced,0});
            if(a.tab().list!=replaced) return fail("outdated gallery thumbnail");
            a.open({large.u8string(),order,0});
        }
    }else if(stage==17){
        if(!a.images.current.loaded) return 0;
        if(a.images.current.bitmap.rgba.capacity()) return fail("retained 4K CPU pixels");
        auto photo=ui.find("photo");
        if(!photo || !photo->gpuImage || photo->gpuImage==a.images.current.texture ||
           photo->gpuImage->descriptor().width!=std::lround(photo->width.value*a.dpi) ||
           photo->gpuImage->descriptor().height!=std::lround(photo->height.value*a.dpi))
            return fail("filtered preview");
        auto canvas=ui.find("canvas.hit");
        if(!canvas || canvas->focusable || !disabled("prev") || !ui.find("gallery.position") ||
           !galleryAt(0) || !galleryAt(1,1) || !separated("prev","gallery.strip") || !separated("gallery.strip","next") ||
           !separated("edit","star") || !separated("star","less.zoom") ||
           !separated("rotate","fit") || !separated("fit","fullscreen"))
            return fail("compact navigation");
        for(auto id:{"prev","next","star"}) if(ui.find(id)->y<canvas->y+canvas->height.value)
            return fail("navigation covers the photo");
    }else if(stage==18){
        if(now()-stageStarted<.16) return 0;
        captureStage("compact-navigation");
        auto screen=readScreen();
        if(!screen) return fail("decode preview");
        auto at=(std::size_t(screen.height/2)*screen.width+screen.width/2)*4;
        if(std::abs(screen.rgba[at]-19)>1 || std::abs(screen.rgba[at+1]-134)>1 ||
           std::abs(screen.rgba[at+2]-90)>1) return fail("blank or incorrect filtered preview");
        auto center=(std::size_t(screen.height/2)*screen.width+std::lround((a.rail+a.width)*a.dpi/2))*4;
        for(int i=-3;i<=3;i++) if(std::abs(screen.rgba[center+4*i]-188)>2)
            return fail("aliased stripes in fit view");
        press(Key::Digit1);
    }else if(stage==19){
        static int phase=0;
        static Texture quick;
        static bool stepped=false;
        if(!a.images.current.loaded) return 0;
        if(phase==0){
            if(now()-stageStarted<.15) return 0;
            if(!ui.find("photo") || ui.find("photo")->gpuImage!=a.images.current.texture ||
               std::abs(a.fit*a.dpi*a.tab().zoom-1)>0.0001f) return fail("original pixels at 100%");
            auto screen=readScreen();
            if(!screen) return fail("capture 1:1");
            auto center=(std::size_t(screen.height/2)*screen.width+std::lround((a.rail+a.width)*a.dpi/2))*4;
            for(int i=-8;i<8;i++) if(std::abs(screen.rgba[center+4*i]-screen.rgba[center+4*i+4])<252)
                return fail("1:1 blurred single pixel stripes");
            press(Key::R);
            press(Key::Equal);
            ++phase;
            return 0;
        }
        if(phase==1){
            if(!ui.find("refine") || !ui.find("photo") || ui.find("photo")->gpuImage==a.images.current.texture)
                return fail("missing interactive zoom preview");
            quick=ui.find("photo")->gpuImage;
            ++phase;
            return 0;
        }
        if(phase==2){
            if(ui.find("refine")) return 0;
            if(!ui.find("photo") || ui.find("photo")->gpuImage==quick ||
               ui.find("photo")->gpuImage==a.images.current.texture) return fail("missing zoom refinement");
            quick.reset();
            stageStarted=now();
            ++phase;
            return 0;
        }
        if(!stepped){
            if(now()-stageStarted<.12) return 0;
            auto screen=readScreen();
            if(!screen) return fail("rotated capture");
            auto canvas=ui.find("canvas.hit");
            int y=int(std::lround((canvas->y+canvas->height.value/2)*a.dpi));
            int x=int(std::lround((a.rail+a.width)*a.dpi/2));
            for(int i=-2;i<=2;++i) if(std::abs(screen.rgba[((y+i)*screen.width+x)*4]-188)>2)
                return fail("rotated zoom sampling");
            if(!click("gallery.1") || a.tab().index!=1 || a.tab().path!=a.library.photos().front().path)
                return fail("next photo");
            stepped=true;
            return 0;
        }
        if(a.tab().index==1){
            if(!disabled("next") || !galleryAt(1) || !galleryAt(0,-1) ||
               !click("prev") || a.tab().index!=0 || a.tab().path!=large.u8string())
                return fail("previous photo");
            return 0;
        }
        if(!click("back") || a.viewing) return fail("return to album");
    }else if(stage==20){
        if(!ui.find("thumb.0") || !ui.find("sort")) return fail("album after return");
        if(ui.find("sort.tip") || !ui.find("refresh")->onHoverChanged) return fail("album hints");
        a.expires=0;
        ui.find("refresh")->onHoverChanged(true);
    }else if(stage==21){
        if(!ui.find("hint") || ui.find("hint")->y<ui.find("refresh")->y+ui.find("refresh")->height.value){
            if(now()-stageStarted<1.5) return 0;
            return fail("hint overlaps refresh");
        }
        if(now()-stageStarted<.65) return 0;
        captureStage("compact-hint");
        ui.find("refresh")->onHoverChanged(false);
        // Both releases see the same pre-poll snapshot. They must cancel out.
        if(!clickHeart() || !clickHeart()) return fail("rapid thumbnail favorites");
        auto entry=ui.find("thumb.0");
        eui::PointerEvent e;
        e.action=eui::PointerAction::Release;e.x=e.y=50;
        entry->onRelease(e,{0,0,120,120});
    }else if(stage==22){
        if(!a.images.current.loaded || now()-stageStarted<.2) return 0;
        if(a.isFavorite()!=favorite) return fail("favorite state after reopening");
        if(ui.find("gallery.strip") || ui.find("gallery.scroll")) return fail("gallery for single photo");
        if(!ui.find("info.t") || !ui.find("edit.t") || !ui.find("star.t") || !ui.find("rotate") ||
           !separated("star","less.zoom") || !separated("edit","star") ||
           !separated("rotate","fit") || !separated("fit","fullscreen")) return fail("compact footer");
        captureStage("compact-view");
        if(!click("info") || !click("edit")) return fail("compact edit");
    }else if(stage==23){
        if(now()-stageStarted<.15) return 0;
        press(Key::F11);
        if(ui.find("fullscreen") || a.frame.fullscreen() || !a.editing) return fail("fullscreen in editor");
        if(!disabled("undo") || !disabled("redo") || ui.find("rotate") ||
           !ui.find("tool.move.i") || !separated("turn.l","cancel.edit") || ui.find("props") ||
           !separated("rail","tool.move") || !ui.find("title") || !separated("rail","size") ||
           !separated("crop.desc","less.zoom")) return fail("compact edit toolbar");
        captureStage("compact-editor");
        if(!click("tool.pen") || !click("turn.l")) return fail("pen and editor rotate");
    }else if(stage==24){
        if(now()-stageStarted<.12) return 0;
        if(!separated("brush","brush.size") || !separated("brush.size","less.zoom") ||
           ui.find("brush")->width.value<40) return fail("compact brush toolbar");
        captureStage("compact-pen");
        if(!disabled("redo") || !click("undo")) return fail("active undo");
        press(Key::B,true);
    }else if(stage==25){
        if(!a.editing || !ui.find("rail") || a.rail!=64 || !separated("rail","tool.move"))
            return fail("manual collapse while editing");
        press(Key::B,true);
        if(!disabled("undo") || !click("redo")) return fail("active redo");
    }else if(stage==26){
        if(!click("undo") || !click("cancel.edit")) return fail("leave clean editor");
    }else if(stage==27){
        if(!ui.find("rail") || !ui.find("props")) return fail("restore viewer panels");
        if(!click("back")) return fail("leave compact viewer");
    }else if(stage==28){
        if(a.library.folders().empty()) return fail("missing folder");
        auto id="dir"+to_string(a.library.folders().front().id);
        if(!click(id.c_str())) return fail("select album");
    }else if(stage==29){
        auto id="dir"+to_string(a.library.folders().front().id);
        auto row=ui.find(id),more=ui.find(id+".more");
        if(!row || !more || !ui.find("all") || row->color.g!=theme.mint.g || row->width.value!=ui.find("all")->width.value ||
           more->x+more->width.value>row->x+row->width.value || ui.find(id+".remove"))
            return fail("selected album must include the management button");
        if(!click((id+".more").c_str()) || a.modal!=Modal::AlbumMenu) return fail("album management");
    }else if(stage==30){
        if(now()-stageStarted<.12) return 0;
        if(a.modal==Modal::AlbumMenu){
            if(!ui.find("album.open") || !click("album.rename")) return fail("rename from album menu");
            stageStarted=now();
            return 0;
        }
        captureStage("manage-album");
        auto field=ui.find("album.name.hit");
        if(!field || !field->onTextInput || !field->onKeyEvent || !ui.isFocused("album.name.hit"))
            return fail("album input focus");
        core::TextInputEvent name;
        name.text="海边的夏天";
        field->onTextInput(name);
        if(a.albumName!=name.text || !field->onKeyEvent({Key::Enter}) || a.modal!=Modal::None)
            return fail("rename album with Enter");
    }else if(stage==31){
        if(a.library.folders().front().name!="海边的夏天" || now()-stageStarted<.15) return 0;
        auto row="dir"+to_string(a.library.folders().front().id);
        if(!ui.find("album") || !ui.find(row+".name") ||
           ui.find("album")->text!="海边的夏天" || ui.find(row+".name")->text!="海边的夏天")
            return fail("display album name");
        captureStage("renamed-album");
        while(!a.tabs.empty()) a.closeTab(a.active);
        a.activate(-1);
    }else if(stage==32){
        if(now()-stageStarted<.15) return 0;
        auto btn=ui.find("choose"),icon=ui.find("choose.i"),title=ui.find("choose.t");
        if(!btn || !icon || !title || title->x-icon->x-icon->width.value<6 ||
           std::abs((icon->x-btn->x)-(btn->x+btn->width.value-title->x-measure("选择文件",14,550)))>1.1f)
            return fail("unbalanced choose button");
        captureStage("compact-empty");
        if(!click("back")) return fail("leave empty viewer");
    }else if(stage==33){
        if(!click("date.0") || a.modal!=Modal::Date) return fail("open calendar");
    }else if(stage==34){
        if(!click("period0next") || a.datePrefix.size()!=4) return fail("calendar year");
    }else if(stage==35){
        if(!click("period0next") || a.datePrefix.size()!=7) return fail("calendar month");
    }else if(stage==36){
        if(ui.find("period0next") || !click("period0") || a.jump!=0 || a.modal!=Modal::None)
            return fail("jump to first date");
    }else if(stage==37){
        if(a.jump!=-1 || a.flash!=a.library.photos().front().path || !ui.find("thumb.0"))
            return fail("calendar jump target");
        auto dir=ui.find("dir"+to_string(a.library.folders().front().id));
        if(!dir || !dir->onContextMenu) return fail("album context action");
        dir->onContextMenu({},{});
    }else if(stage==38){
        if(a.modal==Modal::AlbumMenu){
            if(!click("album.rename")) return fail("rename via context menu");
            return 0;
        }
        if(a.modal!=Modal::RenameAlbum || !click("album.reset") || a.albumName!=a.managedFolder.folderName() ||
           !click("album.save")) return fail("restore folder name");
    }else if(stage==39){
        const auto& f=a.library.folders().front();
        if(f.name!=f.folderName()) return 0;
        if(!click(("dir"+to_string(f.id)+".more").c_str())) return fail("reopen album manager");
    }else if(stage==40){
        if(!click("folder.remove") || a.modal!=Modal::Remove) return fail("confirm removal");
    }else if(stage==41){
        if(!click("cancel") || a.library.folders().empty()) return fail("cancel album removal");
        ui.find("thumb.0")->onHoverChanged(true);
    }else if(stage==42){
        if(now()-stageStarted<.15) return 0;
        if(!ui.find("thumb.0.heart") || ui.find("thumb.0.shade")) return fail("thumbnail heart");
        captureStage("thumbnail-heart");
        if(!clickHeart()) return fail("toggle thumbnail heart");
    }else if(stage==43){
        if(a.library.isFavorite(a.library.photos().front().path)==favorite) return 0;
        if(!ui.find("thumb.0.heart") || !clickHeart()) return fail("toggle favorite back");
    }else if(stage==44){
        if(a.library.isFavorite(a.library.photos().front().path)!=favorite) return 0;
        if(!ui.find("thumb.0.heart")) return fail("lost hover when updating favorite");
        a.prefs.collapsed=true;
        a.open({a.library.photos().front().path});
    }else if(stage==45){
        if(!a.images.current.loaded) return 0;
        if(a.rail!=64 || !click("edit")) return fail("enter editor with collapsed sidebar");
    }else if(stage==46){
        if(!a.editing || a.rail!=64 || !ui.find("rail") || !separated("rail","tool.move"))
            return fail("editor changed collapsed sidebar");
        if(!click("actual")) return fail("editor zoom action");
    }else if(stage==47){
        if(!ui.find("actual.t") || ui.find("actual.t")->text!="100%" || !ui.find("photo") ||
           a.edited || ui.find("photo")->gpuImage!=a.images.current.texture || !click("fit")) return fail("editor original pixels");
        if(!click("turn.l") || !click("all") || !a.dirty() || a.modal!=Modal::Unsaved)
            return fail("sidebar bypassed unsaved changes");
    }else if(stage==48){
        if(!click("discard") || a.editing || a.viewing) return fail("discard before returning to album");
        a.prefs.collapsed=false;
    }else if(stage==49){
        // Give the same fixture seven distinct cache keys. Only the two rows
        // either side of the visible one should be ready without a request.
        neighbors.assign(7,a.library.photos().front());
        for(int i=0;i<7;++i) neighbors[i].modified+=i+1;
        a.images.prefetch(neighbors,3,4,160,1);
    }else if(stage==50){
        // As in the grid, keep requesting the same range while it's in view.
        if(a.images.busy()){
            a.images.prefetch(neighbors,3,4,160,1);
            return 0;
        }
        for(int i:{1,2,4,5}){
            auto t=a.images.thumbnail(neighbors[i],160);
            if(!t || !*t || (*t)->descriptor().width!=160) return fail("adjacent row was not prefetched");
        }
        for(int i:{0,6}) if(a.images.thumbnail(neighbors[i],160)) return fail("unbounded thumbnail prefetch");
        press(Key::F11);
        if(a.frame.fullscreen()) return fail("fullscreen in album");
        auto order=std::make_shared<vector<Photo>>();
        order->push_back({large.u8string()});
        order->push_back(a.library.photos().front());
        a.open({large.u8string(),order,0});
    }else if(stage==51){
        if(!a.images.current.loaded) return 0;
        if(!click("info")) return fail("properties before fullscreen");
        a.tab().zoom=1.3f;a.tab().dx=12;
    }else if(stage==52){
        glfwGetWindowSize(glfwGetCurrentContext(),&normalW,&normalH);
#ifdef _WIN32
        normalBounds=frame_test::Window(a.dpi).outer;
#endif
        if(!ui.find("props") || !click("fullscreen")) return fail("fullscreen button");
    }else if(stage==53){
        // The compositor may still be resizing the window on the first
        // frame after the transition. Wait for the actual client geometry.
        if(!fullscreenFits()){
            if(now()-stageStarted<1.5) return 0;
            return fail("fullscreen landscape layout or native frame");
        }
        a.key({Key::F11,core::KeyAction::Repeat});
        press(Key::B,true);
        if(!a.frame.fullscreen() || a.prefs.collapsed) return fail("repeat or sidebar shortcut in fullscreen");
    }else if(stage==54){
        auto window=glfwGetCurrentContext();
        if(glfwGetInputMode(window,GLFW_CURSOR)!=GLFW_CURSOR_HIDDEN){
            // A real pointer move restarts the app's idle timer, including
            // moves sent by the desktop during a display mode change.
            static auto last=cursorPosition();
            auto position=cursorPosition();
            if(last!=position){last=position;stageStarted=now();}
            if(now()-stageStarted<4) return 0;
            return fail("idle cursor in fullscreen");
        }
        captureStage("fullscreen-landscape");
        auto hit=ui.find("canvas.hit");
        if(!hit || !hit->onMove || !hit->onDrag || !hit->onClick) return fail("fullscreen input");
        hit->onMove({},{});
        if(glfwGetInputMode(window,GLFW_CURSOR)!=GLFW_CURSOR_NORMAL) return fail("wake cursor");
        press(Key::Digit1);
        if(std::abs(a.tab().zoom*a.fit*a.dpi-1)>.0001f) return fail("fullscreen original pixels");
        core::dsl::DragEvent drag;
        drag.deltaX=17*a.dpi;
        hit->onDrag(drag);
        if(a.tab().dx!=17) return fail("fullscreen drag");
        hit->onClick();hit->onClick();
        if(a.tab().zoom!=1 || a.tab().dx!=0 || !a.frame.fullscreen()) return fail("fullscreen double click");
        press(Key::Escape);
        a.key({Key::Escape,core::KeyAction::Repeat});
    }else if(stage==55){
        if(now()-stageStarted<.2) return 0;
        int w=0,h=0;
        glfwGetWindowSize(glfwGetCurrentContext(),&w,&h);
        if(w!=normalW || h!=normalH || a.frame.fullscreen() || glfwGetWindowMonitor(glfwGetCurrentContext()) ||
           !a.viewing || !ui.find("props") || !ui.find("rail") || a.tab().zoom!=1.3f || a.tab().dx!=12)
            return fail("Esc did not restore windowed view");
#ifdef _WIN32
        frame_test::Window window(a.dpi);
        if(!EqualRect(&normalBounds,&window.outer) || (interactive && !window.maximizeButton())) return fail("normal window placement");
#endif
    }else if(stage==56){
        if(now()-stageStarted<.2) return 0;
#ifdef _WIN32
        if(interactive){
            frame_test::Window window(a.dpi);
            if(!IsZoomed(window.hwnd)) return fail("maximize before fullscreen");
            maximizedBounds=window.outer;
            if(!window.pressF11()) return fail("queue native F11");
        }else press(Key::F11);
#else
        press(Key::F11);
#endif
    }else if(stage==57){
        if(now()-stageStarted<.2) return 0;
        if(!fullscreenFits()){
            if(now()-stageStarted<1.5) return 0;
            return fail("F11 from maximized window");
        }
        press(Key::Right);
    }else if(stage==58){
        if(!a.images.current.loaded) return 0;
        if(a.tab().index!=1 || !fullscreenFits()) return fail("fullscreen portrait after stepping");
    }else if(stage==59){
        if(now()-stageStarted<.2) return 0;
        auto screen=readScreen();
        if(!screen) return fail("fullscreen capture");
        // probe runs during compose, before buffer swap. Wait for the orange
        // center of the portrait instead of sampling the previous striped frame.
        auto center=(std::size_t(screen.height/2)*screen.width+screen.width/2)*4;
        if(screen.rgba[center]<=screen.rgba[center+1]+30){
            if(now()-stageStarted<2) return 0;
            return fail("fullscreen portrait not presented");
        }
        captureStage("fullscreen-portrait");
        if(std::abs(screen.width-screen.height*2.f/3)>4){
            // The background must stay black all the way to the screen edge.
            for(auto i:{std::size_t(0),screen.rgba.size()-4})
                if(screen.rgba[i] || screen.rgba[i+1] || screen.rgba[i+2]) return fail("fullscreen edge tint");
        }
        const bool starred=a.isFavorite();
        press(Key::F);
        if(a.isFavorite()==starred) return fail("fullscreen favorite");
        press(Key::F);
        press(Key::F11);
    }else if(stage==60){
        if(now()-stageStarted<.2) return 0;
        if(a.frame.fullscreen() || !ui.find("props") || a.tab().zoom!=1 || a.tab().dx || a.tab().index!=1)
            return fail("old pan or zoom leaked to the next photo");
#ifdef _WIN32
        frame_test::Window window(a.dpi);
        if(interactive && (!IsZoomed(window.hwnd) || !EqualRect(&maximizedBounds,&window.outer) || !window.maximizeButton()))
            return fail("F11 did not restore maximized placement");
#endif
    }else if(stage==61){
        if(now()-stageStarted<.2) return 0;
        beforeEdit=a.rail;
#ifdef _WIN32
        frame_test::Window window(a.dpi);
        if(IsZoomed(window.hwnd) || !EqualRect(&normalBounds,&window.outer))
            return fail("lost normal bounds after leaving maximized fullscreen");
#endif
        press(Key::F11);
    }else if(stage==62){
        if(!a.frame.fullscreen()) return fail("cannot re-enter fullscreen");
        press(Key::E);
    }else if(stage==63){
        if(now()-stageStarted<.2) return 0;
        if(!a.editing || a.frame.fullscreen() || !ui.find("rail") || a.rail!=beforeEdit || ui.find("props"))
            return fail("edit from fullscreen");
        fs::remove(large);
        press(Key::Escape);
        while(!a.tabs.empty()) a.closeTab(a.active);
        a.backToAlbum();
        // A separate temporary album makes the viewport span many rows.
        scrollFolder=fs::canonical(fs::u8path(a.options.profile)).parent_path()/("scroll-"+to_string(std::uint64_t(now()*1e6)));
        if(!fs::create_directory(scrollFolder)) return fail("scroll test directory");
        auto source=fs::u8path(a.library.photos().front().path);
        for(int i=0;i<48;++i) fs::copy_file(source,scrollFolder/("sample-"+to_string(i)+".jpg"));
        a.prefs.timeline=false;
        a.prefs.setTile(160);
        a.library.add(scrollFolder.u8string());
    }else if(stage==64){
        if(!a.root || a.library.photos().size()!=48) return 0;
        scrollRoot=a.root;
        auto bar=ui.find("scroll.seek");
        if(!bar || !bar->onPress) return fail("scrollbar for multi-row album");
        eui::PointerEvent p;
        p.y=(bar->y+bar->height.value*.32f)*a.dpi;
        bar->onPress(p,{});
        albumY=a.scroll;
        if(albumY<a.viewH) return fail("scrollbar did not move");
    }else if(stage==65){
        if(!click(("dir"+to_string(scrollRoot)).c_str())) return fail("reselect album");
    }else if(stage==66 || stage==68){
        if(std::abs(a.scroll-albumY)>.01f) return fail("album moved on reselect or back");
        const int index=a.grid.firstAt(a.scroll)+a.columns;
        auto tile=ui.find("thumb."+to_string(index));
        if(!tile || !tile->onRelease) return fail("scrolled tile missing");
        eui::PointerEvent e;
        e.action=eui::PointerAction::Release;
        e.x=e.y=30;
        tile->onRelease(e,{0,0,120,120});
        for(int i=0;i<18;++i) press(Key::Right);
        if(!a.viewing || a.tab().index!=index+18) return fail("stepping away from album viewport");
    }else if(stage==67){
        if(!click("back")) return fail("return after stepping");
    }else if(stage==69){
        // Browse the 48-photo strip independently of the full-size image.
        static int phase=0;
        static const int original=a.tab().index;
        auto strip=ui.find("gallery.scroll");
        if(!strip || !strip->onScroll) return fail("missing gallery scroll target");
        if(phase==0){
            if(!galleryAt(original)) return fail("selected image not centered");
            strip->onScroll({0,100});
        }else if(phase==1){
            if(!galleryAt(0) || ui.find("gallery.position") || a.tab().index!=original ||
               a.images.current.path!=a.library.photos()[original].path || !click("gallery.0"))
                return fail("scrolling to start changed the main photo");
        }else if(phase==2){
            if(a.tab().index!=0 || !galleryAt(0)) return fail("first photo not centered");
            strip->onScroll({0,-1});
        }else if(phase==3){
            if(!galleryAt(0,-1)) return fail("mouse wheel did not move the strip");
            const double pitch=ui.find("gallery.0")->width.value+8;
            strip->onScroll({0,0,-.5*pitch*a.dpi,1});
        }else if(phase==4){
            if(a.tab().index!=0 || a.tab().zoom!=1 || !galleryAt(0,-1.5f))
                return fail("fractional touchpad scroll");
            a.tab().zoom=1.25f;
            if(!click("gallery.0")) return fail("reselect photo");
        }else if(phase==5){
            if(!galleryAt(0) || a.tab().zoom!=1.25f) return fail("recenter without changing zoom");
            strip->onScroll({-100,0});
        }else if(phase==6){
            if(!galleryAt(47) || a.tab().index!=0 || !click("gallery.46")) return fail("select near end");
        }else if(phase==7){
            if(!galleryAt(46) || a.tab().index!=46) return fail("center clicked thumbnail");
            strip->onScroll({0,25});
        }else if(phase==8){
            if(!galleryAt(21) || a.tab().index!=46) return fail("detached strip");
            press(Key::Right);
        }else if(!galleryAt(47) || a.tab().index!=47 || !disabled("next")){
            return fail("keyboard navigation after scrolling");
        }
        if(++phase<=9) return 0;
        // Close both the original tab and the new one, returning to the grid.
        press(Key::W,true);
        press(Key::W,true);
    }else if(stage==70){
        if(a.viewing || std::abs(a.scroll-albumY)>.01f) return fail("close jumped to last viewed photo");
        for(int i=0;i<15;++i) a.library.favorite(a.library.photos()[i].path);
    }else if(stage==71){
        if(!a.library.isFavorite(a.library.photos()[14].path)) return 0;
        if(std::abs(a.scroll-albumY)>.01f || !click("all")) return fail("album position after favorite refresh");
    }else if(stage==72){
        press(Key::Home);
        press(Key::PageDown);
        allY=a.scroll;
        if(allY<=0 || !click("favorites")) return fail("scroll all photos");
    }else if(stage==73){
        press(Key::End);
        favoritesY=a.scroll;
        if(favoritesY<=0 || !click(("dir"+to_string(scrollRoot)).c_str())) return fail("scroll favorites");
    }else if(stage==74){
        if(std::abs(a.scroll-albumY)>.01f) return fail("switch back to album");
        a.query="sample-";
        a.applyFilter();
    }else if(stage==75){
        if(a.scroll!=0) return fail("new search should start at the top");
        press(Key::End);
        if(!click("clear")) return fail("clear search");
    }else if(stage==76){
        if(std::abs(a.scroll-albumY)>.01f) return fail("search overwrote album position");
        press(Key::B,true);
    }else if(stage==77){
        press(Key::B,true);
    }else if(stage==78){
        if(std::abs(a.scroll-albumY)>.01f) return fail("layout drift after toggling sidebar");
        a.saveSettings();
        a.prefs={};
        a.loadSettings();
        if(!click("favorites") || !click("all")) return fail("rapid album switch");
    }else if(stage==79){
        if(std::abs(a.scroll-allY)>.01f) return fail("restore all photos after settings reload");
        press(Key::Home);
        if(!click("favorites")) return fail("return to favorites");
    }else if(stage==80){
        if(std::abs(a.scroll-favoritesY)>.01f) return fail("restore favorites after settings reload");
        press(Key::Home);
        if(!click(("dir"+to_string(scrollRoot)).c_str())) return fail("return to saved album");
    }else if(stage==81){
        if(std::abs(a.scroll-albumY)>.01f) return fail("restore album after settings reload");
        if(!click(("dir"+to_string(scrollRoot)+".more").c_str())) return fail("manage test album");
    }else if(stage==82){
        if(!click("folder.remove")) return fail("remove test album");
    }else if(stage==83){
        if(!click("ok")) return fail("confirm removal of test album");
    }else if(stage==84){
        if(a.root || a.prefs.position(scrollRoot,false).index!=-1) return fail("removed album position retained");
        glfwSetWindowSize(glfwGetCurrentContext(),initialW,initialH);
        a.prefs.timeline=true;
        a.prefs.setTile(Preferences::tileDefault);
        for(int i=0;i<48;++i) fs::remove(scrollFolder/("sample-"+to_string(i)+".jpg"));
        beforeImport=a.library.folders().size();
        trip=scrollFolder/fs::u8path("旅行");
        outing=scrollFolder/fs::u8path("秋游");
        for(const auto& folder:{trip,outing}){
            const auto child=folder/(folder==trip?fs::u8path("夜景"):deep);
            fs::create_directories(child);
            for(const auto& dir:{folder,child})
                fs::copy_file(fs::u8path(a.library.photos().front().path),dir/"a.jpg");
        }
        const auto bridge=trip/fs::u8path("夜景/断桥");
        fs::create_directories(bridge);
        fs::copy_file(trip/"a.jpg",bridge/"b.jpg");
        auto tile=ui.find("thumb.0");
        if(!tile || !tile->onFileDrop) return fail("missing thumbnail drop target");
        const auto dawn=trip/fs::u8path(dawnName);
        fs::create_directories(dawn);
        fs::copy_file(trip/"a.jpg",dawn/"sun.jpg");
        for(int i=0;i<28;++i){
            const auto dir=outing/fs::u8path("杭州")/to_string(i);
            fs::create_directories(dir);
            fs::copy_file(trip/"a.jpg",dir/"c.jpg");
        }
        tile->onFileDrop({{trip.u8string(),outing.u8string()}},{});
    }
    // Album navigation, using an isolated tree with long names and deep nesting.
    if(stage==85){
        tripId=a.library.topLevel(trip.u8string());
        outingId=a.library.topLevel(outing.u8string());
        if(!tripId || !outingId || now()-stageStarted<.15) {
            if(now()-stageStarted>3) return fail("batch import missing independent roots");
            return 0;
        }
        if(a.modal!=Modal::None || a.prefs.sidebarTree || a.rail!=a.prefs.railWidth || !ui.find("rail.split"))
            return fail("direct batch drop or default sidebar layout");
        for(const auto& f:a.library.folders()){
            if(f.source==tripId){
                if(f.name=="夜景") nightId=f.id;
                if(f.name=="断桥") bridgeId=f.id;
                if(f.name==dawnName) dawnId=f.id;
            }else if(f.parent==outingId) cityId=f.id;
        }
        if(!nightId || !bridgeId || !cityId || !dawnId || a.library.folder(bridgeId)->depth!=2 ||
           a.library.folder(nightId)->aggregate() || !a.library.folder(outingId)->collapsed ||
           ui.find(treeRow(cityId)) || ui.find(dir(outingId)+".toggle")) return fail("real directory hierarchy");
        if(!click(dir(outingId))) return fail("choose outing");
    }else if(stage==86){
        if(a.images.busy()) return 0;
        if(!ui.find("folder.card.0.cover") || a.library.cards().size()!=1 || a.library.photos().size()!=1 ||
           !ui.find("scope") || !ui.find("path.current") || !ui.find("axis") || a.grid.ticks.front().y<=0)
            return fail("child cover and date track");
        if(!click("folder.card.0")) return fail("enter intermediate folder");
    }else if(stage==87){
        if(a.root!=cityId || a.library.cards().size()!=29 || !a.library.photos().empty() ||
           !ui.find("total") || ui.find("total")->text!="29 个子相册" ||
           !a.grid.rows.empty() || !ui.find("scroll.seek") || ui.find("empty") || ui.find("axis") ||
           !ui.find("path.ancestor.0") || ui.find("folder.card.28")) return fail("folder-only grid");
        a.scrollTo(342);
        cardsY=a.scroll;
        if(cardsY<160 || a.albumPosition().index!=-1 || a.albumPosition().offset<=0) return fail("scroll within covers");
        a.saveSettings();
        a.prefs={};a.loadSettings();
        // Drive the real breadcrumb hit regions, not just their callbacks.
        cursorMotion=glfwSetCursorPosCallback(glfwGetCurrentContext(),nullptr);
        auto name=ui.find("path.ancestor.0");
        point(name->x+12,name->y+16,Left);
    }else if(stage==88){
        if(now()-stageStarted<.1) return 0;
        if(a.root!=outingId || a.pathMenu.target || !click("folder.card.0")) return fail("return to intermediate folder");
    }else if(stage==89){
        if(std::abs(a.scroll-cardsY)>.1f) return fail("cover position lost");
        press(Key::Home);
        auto crumb=ui.find("path.ancestor.0");
        if(!crumb) return fail("missing ancestor");
        point(crumb->x+12,crumb->y+16);
    }else if(stage==90){
        if(now()-stageStarted<.1) return 0;
        static int phase=0;
        auto toggle=ui.find("path.ancestor.0.toggle"),current=ui.find("path.current");
        auto panel=ui.find("path.menu");
        if(!toggle || !current || a.root!=cityId || !separated("path.ancestor.0","path.ancestor.0.toggle") ||
           !separated("path.ancestor.0.toggle","path.current")) return fail("breadcrumb hit areas");
        const bool closed=phase<3 || phase==4 || phase==6;
        if(closed && (panel || a.pathMenu.target)) return fail("breadcrumb opened on hover or failed to dismiss");
        if(!closed && (!panel || a.pathMenu.target!=(phase<6?cityId:outingId)))
            return fail("breadcrumb click or unwanted hover switch");
        if(phase==0) point(toggle->x+12,toggle->y+18);
        else if(phase==1) point(current->x+12,current->y+18);
        else if(phase==2 || phase==3 || phase==4){
            if(phase==2) captureStage("path-hover");
            if(phase==3) captureStage("path-click");
            point(current->x+12,current->y+18,Left);
        }else if(phase==5){
            auto grid=ui.find("grid"),card=ui.find("folder.card.0");
            if(!grid || !card || panel->x<grid->x+card->x+20) return fail("no uncovered card");
            point(grid->x+card->x+20,grid->y+card->y+20,Left);
        }else if(phase==6) point(toggle->x+12,toggle->y+18,Left);
        else if(phase==7) point(current->x+12,current->y+18);
        else{
            auto rows=ui.find("path.rows"),item=ui.find("path.item.0");
            if(!rows || !item) return fail("ancestor child list");
            captureStage("path-ancestor");
            point(panel->x+rows->x+140,panel->y+rows->y+item->y+18,Right);
        }
        if(++phase<=8){stageStarted=now();return 0;}
    }else if(stage==91){
        if(now()-stageStarted<.1) return 0;
        static int phase=0;
        auto panel=ui.find("path.menu");
        if(!panel){
            std::cerr<<"phase "<<phase<<" target "<<a.pathMenu.target<<" root "<<a.root<<" modal "<<int(a.modal)<<"\n";
            captureStage("lost-path");
            return fail("lost path preview");
        }
        if(phase==0){
            if(!ui.find("album.rename") || !ui.find("album.excludeChildren") ||
               !ui.find("album.promote") || a.managedFolder.id!=cityId || a.root!=cityId)
                return fail("path preview actions");
            captureStage("path-context");
            press(Key::Escape);
        }else if(phase==1){
            if(ui.find("album.menu") || a.pathMenu.target!=outingId) return fail("close nested context menu");
            auto current=ui.find("path.current");
            point(current->x+12,current->y+16,Left);
        }else if(phase==2){
            auto rows=ui.find("path.rows"),item=ui.find("path.item.4");
            if(!rows || !item || !ui.find("path.scroll") || a.pathMenu.target!=cityId)
                return fail("switch from preview actions to child list");
            point(panel->x+rows->x+72,panel->y+rows->y+item->y+24,Left);
        }else if(phase==3){
            auto up=ui.find("path.up");
            if(!up || !ui.find("path.end") || a.root!=a.library.children(cityId)[4] ||
               a.pathMenu.target!=a.root || panel->height.value>125)
                return fail("compact menu at leaf");
            point(panel->x+up->x+24,panel->y+up->y+16,Left);
        }else{
            if(a.root!=cityId || a.pathMenu.target!=cityId || !ui.find("path.item.4"))
                return fail("return from an empty preview");
            press(Key::Escape);
            point(10,10);
        }
        if(++phase<=4){stageStarted=now();return 0;}
        a.query="夜景";a.applyFilter();
    }else if(stage==92){
        if(a.pathMenu.target || ui.find("path.menu") || a.library.cards().size()!=1 || a.library.cards()[0].count!=1 ||
           !click("folder.card.0") || a.query!="夜景") return fail("filtered directory navigation");
    }else if(stage==93){
        if(a.ancestors.size()!=2 || !click("folder.card.0")) return fail("deep intermediate folder");
    }else if(stage==94){
        if(a.ancestors.size()!=3 || !click("folder.card.0")) return fail("deeper intermediate folder");
    }else if(stage==95){
        if(a.ancestors.size()!=4 || !click("folder.card.0")) return fail("reach leaf");
    }else if(stage==96){
        static int phase=0;
        if(phase==0){
            if(a.ancestors.size()!=5 || a.library.photos().size()!=1 || !ui.find("album") ||
               ui.find("album")->text!="夜景") return fail("leaf alias and search");
            a.open({a.library.photos().front().path,a.library.snapshot(),0});
            otherTab=a.active;
            otherGallery=a.tab().list;
        }else if(phase==1){
            if(!click("back")) return fail("return from leaf photo");
        }else if(phase==2){
            auto current=ui.find("path.current");
            if(!current) return fail("missing path after returning");
            point(current->x+10,current->y+20);
        }else if(phase==3){
            if(now()-stageStarted<.1) return 0;
            if(ui.find("path.menu") || !rightClick("path.current")) return fail("hover after viewer back or leaf actions");
        }else if(phase==4){
            auto toggle=ui.find("path.ancestor.0.toggle");
            if(!toggle) return fail("deep path missing first ancestor");
            point(toggle->x+12,toggle->y+20,Right);
        }else if(phase==5){
            if(now()-stageStarted<.1) return 0;
            if(a.managedFolder.id!=outingId || a.pathMenu.target) return fail("retarget menu to ancestor arrow");
            auto current=ui.find("path.current");
            point(current->x+12,current->y+18,Right);
        }else if(phase==6){
            if(now()-stageStarted<.1) return 0;
            if(a.managedFolder.id!=a.root || !click("album.siblings")) return fail("deep batch action");
        }else{
            auto place=ui.find("batch.source");
            if(!place || place->text!="秋游  /  杭州  /  西湖风景区  /  白堤  /  断桥" ||
               !click("cancel") || !click("clear")) return fail("batch parent path");
        }
        if(++phase<=7){stageStarted=now();return 0;}
        if(!click("settings")) return fail("tree settings");
    }else if(stage==97){
        if(!click("sidebarTree") || !a.prefs.sidebarTree || ui.find("rail.split")) return fail("enable tree");
        a.prefs.sidebarTree=false;
        a.loadSettings();
        if(!a.prefs.sidebarTree) return fail("tree preference not saved");
        press(Key::Escape);
    }else if(stage==98){
        if(!ui.find(treeRow(a.root)) || !ui.find("dirs.seek")) return 0;
        if(a.folderScroll<=0 || a.library.folder(outingId)->collapsed)
            return fail("automatic ancestor reveal");
        auto bar=ui.find("dirs.seek");
        if(!bar->onDrag) return fail("missing folder scrollbar");
        core::dsl::DragEvent d;
        d.y=100*a.dpi;bar->onDrag(d);
        if(a.folderScroll!=0) return fail("sidebar drag");
    }else if(stage==99){
        // Captures read the previously rendered frame, not this composition.
        if(shots && now()-stageStarted<.1) return 0;
        rootLayout=albumBounds(outingId);
        if(rootLayout.empty() || !separated(dir(outingId)+".more","dirs.seek") ||
           !separated("dirs.seek","rail.split")) return fail("sidebar scrollbar hit area");
        captureStage("tree-scroll");
        if(!click(dir(outingId)+".toggle") || a.root==outingId) return fail("disclosure navigated");
    }else if(stage==100){
        if(!a.library.folder(outingId)->collapsed || (shots && now()-stageStarted<.1)) return 0;
        captureStage("tree-no-scroll");
        if(ui.find("dirs.seek") || rootLayout!=albumBounds(outingId)) return fail("scrollbar moved album controls");
        if(!click("rail.split") || !click("rail.split") || a.prefs.railWidth!=240)
            return fail("reset sidebar width");
        if(!click(dir(tripId))) return fail("open trip");
    }else if(stage==101){
        if(a.root!=tripId || a.library.cards().size()!=2 || a.library.photos().size()!=1 ||
           !a.library.folder(tripId)->collapsed || !click(dir(tripId))) return fail("first vs second click");
        a.library.favorite(a.library.photos().front().path);
        gridX=ui.find("grid")->x; gridW=ui.find("grid")->width.value;
    }else if(stage==102){
        if(a.library.folder(tripId)->collapsed) return 0;
        auto name=ui.find(treeRow(dawnId)+".name");
        auto row=ui.find(treeRow(dawnId));
        if(!name || name->text.find("…")==string::npos || name->text.find("日出")==string::npos || !row)
            return fail("shortened child label");
        auto add=ui.find("add");
        if(!add || !add->onClick) return fail("missing sidebar add button");
        addX=add->x;addY=add->y;
        point(82,ui.find("dirs")->y+row->y+17);
    }else if(stage==103){
        if(now()-stageStarted<.15) return 0;
        static int phase=0;
        auto panel=ui.find("tree.panel"),album=ui.find(dir(tripId));
        auto add=ui.find("add"),heading=ui.find("folders");
        if(!add || !heading || add->x!=addX || add->y!=addY ||
           (panel && (panel->y<addY+add->height.value || panel->y<heading->y+heading->height.value)))
            return fail("floating tree moved or covered the header");
        if(phase==4){
            if(panel || !a.tree.hot.empty() || a.hovered!="add" || !ui.find("rail.split"))
                return fail("add button not reachable from expanded tree");
            captureStage("tree-header");
            auto row=ui.find(treeRow(dawnId));
            point(82,ui.find("dirs")->y+row->y+17);
            ++phase;stageStarted=now();return 0;
        }
        if(!panel || panel->width.value<=a.rail || panel->width.value>ui.find("seek")->x ||
           ui.find(treeRow(dawnId)+".name")->text!=dawnName || ui.find("grid")->x!=gridX ||
           ui.find("grid")->width.value!=gridW || ui.find("rail.split")) return fail("hover width changed grid");
        const auto toggle=dir(outingId)+".toggle";
        auto arrow=ui.find(toggle);
        if(!arrow || !album) return fail("missing top-level disclosure");
        if(phase==0){
            rootLayout=albumBounds(outingId);
            if(rootLayout.empty() || ui.find("dirs.seek")) return fail("initial floating layout");
            captureStage("tree-wide");
        }else if(phase<=3){
            if(a.tree.hot!=toggle || rootLayout!=albumBounds(outingId) ||
               ui.find(dir(outingId)+".name")->text!="秋游") return fail("floating disclosure moved label or controls");
            if(phase==1) captureStage("tree-root-hover");
            if(phase>=2){
                if(a.library.folder(outingId)->collapsed!=(phase==3)) return 0;
                if(bool(ui.find("dirs.seek"))!=(phase==2)) return fail("floating scrollbar");
                if(phase==2) captureStage("tree-wide-scroll");
            }
        }
        if(phase<3){
            point(arrow->x+12,ui.find("dirs")->y+arrow->y+13,phase?Left:Move);
            ++phase;stageStarted=now();return 0;
        }
        if(phase==3){
            point(addX+18,addY+17);
            ++phase;stageStarted=now();return 0;
        }
        point(panel->width.value-30,ui.find("dirs")->y+album->y+album->height.value+2);
    }else if(stage==104){
        if(now()-stageStarted<.1) return 0;
        auto arrow=ui.find(treeRow(nightId)+".toggle");
        if(!ui.find("tree.panel") || a.tree.hot!="dirs" || !arrow) return fail("panel gap");
        point(arrow->x+10,ui.find("dirs")->y+arrow->y+12,Left);
    }else if(stage==105){
        static int phase=0;
        if(now()-stageStarted<.1 || a.library.folder(nightId)->collapsed) return 0;
        auto dirs=ui.find("dirs"),night=ui.find(treeRow(nightId)),dawn=ui.find(treeRow(dawnId));
        if(!ui.find(treeRow(bridgeId)) || !night || !dawn || a.root!=tripId || a.viewing)
            return fail("click leaked through menu or navigated on disclosure");
        if(phase==0 || phase==4){
            if(!ui.find("tree.panel") || dirs->width.value<=a.rail){
                std::cerr<<"phase "<<phase<<" hot "<<a.tree.hot<<" hovered "<<a.hovered
                         <<" rail "<<a.rail<<" panel "<<dirs->width.value<<"\n";
                captureStage("lost-panel");
                return fail("lost wide panel");
            }
            point(dirs->width.value-65,dirs->y+night->y+17,Right);
        }else if(phase==1){
            if(!ui.find("tree.panel") || !ui.find("album.menu") || a.managedFolder.id!=nightId)
                return fail("row beyond sidebar");
            point(76,dirs->y+dawn->y+17,Right);
        }else if(phase==2){
            auto grid=ui.find("grid"),second=ui.find("folder.card.1");
            if(!ui.find("tree.panel") || !ui.find("album.menu") || a.managedFolder.id!=dawnId || !second)
                return fail("retarget context menu");
            point(grid->x+second->x+second->width.value-22,grid->y+second->y+18,Left);
        }else{
            if(a.modal!=Modal::None || ui.find("tree.panel")) return fail("dismiss over folder card");
            point(84,dirs->y+night->y+17);
        }
        if(++phase<=4){stageStarted=now();return 0;}
        a.prefs.dark=true;
    }else if(stage==106){
        if(now()-stageStarted<.15) return 0;
        if(a.managedFolder.id!=nightId || !ui.find("tree.panel") || !ui.find("album.local.check") || ui.find("folder.remove") ||
           !ui.find("album.siblings") || !ui.find("album.fold") || !ui.find("album.exclude") ||
           !ui.find("album.promote")) return fail("child actions");
        captureStage("tree-child");
        if(!click("album.rename")) return fail("rename child from tree");
        point(10,10);
    }else if(stage==107){
        glfwSetCursorPosCallback(glfwGetCurrentContext(),cursorMotion);
        a.albumName="夜色";a.prefs.dark=false;
        if(!click("album.save")) return fail("save child name");
    }else if(stage==108){
        if(a.library.folder(nightId)->name!="夜色") return 0;
        if(ui.find("tree.panel") || !ui.find("rail.split") || !ui.find(treeRow(nightId)+".name") ||
           ui.find(treeRow(nightId)+".name")->text!="夜色" || !ui.find(card(nightId)+".name") ||
           ui.find(card(nightId)+".name")->text!="夜色" || !rightClick(card(nightId))) return fail("shared name");
    }else if(stage==109){
        if(a.managedFolder.id!=nightId || !click("album.promote")) return fail("promote from card");
    }else if(stage==110){
        promotedId=a.library.topLevel((trip/fs::u8path("夜景")).u8string());
        if(!promotedId || a.root!=promotedId) return 0;
        if(a.library.photos().size()!=1 || a.library.folder(promotedId)->name!="夜景" ||
           a.library.folder(promotedId)->total!=2 || a.library.folder(nightId)->name!="夜色" ||
           !click("scope")) return fail("independent top level");
    }else if(stage==111){
        if(a.library.photos().size()!=2) return 0;
        if(a.library.folder(nightId)->aggregate() || !a.library.cards().empty()) return fail("independent scope");
        if(!click(treeRow(nightId))) return fail("browse original");
    }else if(stage==112){
        if(a.root!=nightId || !ui.find("album") || ui.find("album")->text!="夜色" ||
           a.library.photos().size()!=1 || !rightClick("path.current")) return fail("current album actions");
    }else if(stage==113){
        auto promote=ui.find("album.promote.t");
        if(!promote || promote->text!="转到顶层相册" || !click("album.promote") || a.root!=promotedId)
            return fail("go to independent album");
    }else if(stage==114){
        if(!click(dir(tripId)+".more")) return fail("parent actions");
    }else if(stage==115){
        auto menu=ui.find("album.menu");
        if(!menu || menu->y+menu->height.value>a.height || ui.find("album.exclude") ||
           !ui.find("album.aggregate.count") || ui.find("album.aggregate.count")->text!="4" ||
           !ui.find("album.excludeChildren") || !click("album.aggregate")) return fail("tree menu");
        if(!click(dir(tripId))) return fail("switch to aggregate view");
    }else if(stage==116){
        if(a.library.photos().size()!=4) return 0;
        if(!a.library.cards().empty() || ui.find("folder.card.0")) return fail("aggregate shows cards");
        for(int id:{tripId,nightId,bridgeId}){
            auto& photos=a.library.photos();
            auto it=std::find_if(photos.begin(),photos.end(),[&](auto& p){return p.root==id;});
            if(it==photos.end()) return fail("photo in aggregate");
            a.open({it->path,a.library.snapshot(),int(it-photos.begin())});
        }
        if(!a.library.isFavorite((trip/"a.jpg").u8string())) return fail("lost root star");
    }else if(stage==117){
        if(!a.images.current.loaded) return 0;
        if(!click("edit")) return fail("edit inside branch");
    }else if(stage==118){
        if(!a.editing || !click("turn.l") || !a.dirty() || !rightClick(treeRow(bridgeId)))
            return fail("dirty edit before exclusion");
    }else if(stage==119){
        if(!click("album.exclude")) return fail("exclude edited photo");
    }else if(stage==120){
        if(a.library.exclusions().size()!=1 || !a.tabs[a.active-1].list) return 0;
        if(a.tab().list || !a.editing || !a.dirty() || a.tab().index!=-1 ||
           a.tabs[a.active-1].list!=a.tabs[a.active-2].list || a.tabs[a.active-1].list->size()!=3)
            return fail("hidden photo still reachable, edit lost, or duplicate galleries");
        if(otherGallery.expired() || otherGallery.lock()!=a.tabs[otherTab].list)
            return fail("exclusion discarded another source's gallery");
        auto path=a.tab().path;
        press(Key::Left);
        if(a.tab().path!=path || !click("back") || a.modal!=Modal::Unsaved) return fail("protected edit");
    }else if(stage==121){
        if(!click("discard") || a.viewing || !click(treeRow(nightId))) return fail("return to child");
    }else if(stage==122){
        if(a.root!=nightId || !a.library.cards().empty() || !rightClick("path.current")) return fail("hidden cover");
    }else if(stage==123){
        if(!click("album.exclude")) return fail("exclude parent of already excluded branch");
    }else if(stage==124){
        if(a.library.exclusions().size()!=2 || a.root!=tripId || a.library.photos().size()!=2) return 0;
        if(a.library.folder(nightId) || !a.library.folder(promotedId) || a.library.folder(promotedId)->total!=2 ||
           !click(dir(tripId)+".more")) return fail("fallback and independent folder");
    }else if(stage==125){
        if(!click("album.exclusions")) return fail("open exclusion manager");
    }else if(stage==126){
        if(now()-stageStarted<.15) return 0;
        if(!ui.find("restore.all") || !ui.find("restore."+to_string(bridgeId))) return fail("nested rules omitted");
        captureStage("excluded");
        if(!click("restore."+to_string(nightId))) return fail("restore parent only");
    }else if(stage==127){
        if(a.library.exclusions().size()!=1 || a.library.photos().size()!=3) return 0;
        if(a.library.folder(bridgeId) || !click("restore.all")) return fail("nested rule restore");
    }else if(stage==128){
        if(!a.library.exclusions().empty() || !a.tab().list || a.library.photos().size()!=4) return 0;
        if(a.tab().list->size()!=4 || a.tab().list!=a.tabs[a.active-1].list ||
           (*a.tab().list)[a.tab().index].path!=a.tab().path) return fail("shared strip restore");
        press(Key::Escape);
        if(!click("scope")) return fail("local via scope");
    }else if(stage==129){
        if(a.library.cards().size()!=2) return 0;
        if(!rightClick(card(nightId))) return fail("card menu");
    }else if(stage==130){
        if(!click("album.siblings") || a.modal!=Modal::ExcludeMany) return fail("confirm batch exclusion");
    }else if(stage==131){
        if(!ui.find("batch.count") || ui.find("batch.count")->text.find("2 个")==string::npos ||
           !click("cancel") || !a.library.exclusions().empty()) return fail("cancel batch");
        a.query="sun.jpg";a.applyFilter();
    }else if(stage==132){
        if(a.library.cards().size()!=1 || !rightClick(card(dawnId))) return fail("search result menu");
    }else if(stage==133){
        if(!click("album.siblings")) return fail("siblings while searching");
    }else if(stage==134){
        if(ui.find("batch.count")->text.find("2 个")==string::npos || !click("ok"))
            return fail("full unfiltered sibling count");
    }else if(stage==135){
        if(a.library.exclusions().size()!=2) return 0;
        if(a.library.folder(nightId) || a.library.folder(dawnId) || !a.library.cards().empty() ||
           !a.library.photos().empty() || !click("clear")) return fail("filtered exclusion");
        a.library.restoreAll(tripId);
    }else if(stage==136){
        if(!a.library.exclusions().empty() || a.library.cards().size()!=2) return 0;
        if(!rightClick("path.current")) return fail("parent menu");
    }else if(stage==137){
        if(!click("album.excludeChildren")) return fail("exclude from parent");
    }else if(stage==138){
        if(!click("ok")) return fail("confirm all children");
    }else if(stage==139){
        if(a.library.exclusions().size()!=2) return 0;
        if(a.library.photos().size()!=1 || !a.library.cards().empty()) return fail("parent also excluded");
        a.library.restoreAll(tripId);
    }else if(stage==140){
        if(!a.library.exclusions().empty() || !a.library.folder(nightId)) return 0;
        if(!click("settings")) return fail("settings for disabling tree");
    }else if(stage==141){
        if(!click("sidebarTree") || a.prefs.sidebarTree) return fail("disable sidebar tree");
        press(Key::Escape);
    }else if(stage==142){
        if(ui.find(treeRow(nightId)) || ui.find("tree.panel") || !click(card(nightId)))
            return fail("right side navigation with sidebar tree disabled");
    }else if(stage==143){
        if(a.root!=nightId || !click(dir(tripId)+".more")) return fail("remove from child");
    }else if(stage==144){
        if(ui.find("album.fold") || !click("folder.remove")) return fail("remove entire tree");
    }else if(stage==145){
        if(now()-stageStarted<.15) return 0;
        auto line=ui.find("modal.line1");
        if(!line || line->text.find("4 个目录，4 张照片")==string::npos || !ui.find("remove.path.0"))
            return fail("removal summary");
        captureStage("remove-tree");
        if(!click("ok") || a.root) return fail("remove while viewing child");
    }else if(stage==146){
        if(a.library.folder(tripId)) return 0;
        if(a.library.folder(nightId) || !a.library.folder(outingId) || !a.library.folder(promotedId) ||
           a.library.folder(promotedId)->total!=2 || !fs::exists(trip/"a.jpg"))
            return fail("unexpected effects of tree removal");
        a.activate(a.active-2);
        if(a.isFavorite()) return fail("deleted favorite retained in an open tab");
        press(Key::F);
        a.backToAlbum();
        a.library.remove(promotedId);
        a.library.remove(outingId);
    }else if(stage==147){
        if(a.library.folders().size()!=beforeImport) return 0;
        if(a.isFavorite()) return fail("failed toggle in a removed album restored the star");
        if(a.tabs[otherTab].origin || a.tabs[otherTab].list)
            return fail("removed source kept its gallery");
        a.receive({trip.u8string()});
    }else if(stage==148){
        if(!a.root || a.library.photos().size()!=1 || a.library.cards().size()!=2) return 0;
        auto* folder=a.library.folder(a.root);
        if(!folder || folder->mode!=Subfolders::Tree || folder->aggregate() ||
           a.library.photos().front().root!=folder->id) return fail("re-added tree defaults");
        const auto& photo=a.library.photos().front();
        a.open({photo.path,a.library.snapshot(),0});
        if(a.library.isFavorite(photo.path) || a.isFavorite()) return fail("stale favorite after re-adding album");
        a.closeTab(a.active);
        a.browse(0,false);
        a.library.remove(folder->id);
    }else if(stage==149){
        if(a.library.folders().size()!=beforeImport) return 0;
        for(int i=0;i<8;i++) a.images.show(((i%2?trip:outing)/"a.jpg").u8string());
        a.images.show({});
        if(!savePngCopy(pixels,large.u8string())) return fail("new RGBA fixture");
        a.open({large.u8string()});
    }else if(stage==150){
        if(!a.images.current.loaded || a.images.busy()) return 0;
        fs::remove(trip/fs::u8path(dawnName)/"sun.jpg");
        fs::remove(trip/fs::u8path(dawnName));
        for(int i=0;i<28;++i){
            const auto dir=outing/fs::u8path("杭州")/to_string(i);
            fs::remove(dir/"c.jpg");
            fs::remove(dir);
        }
        fs::remove(trip/fs::u8path("夜景/断桥/b.jpg"));
        fs::remove(trip/fs::u8path("夜景/断桥"));
        for(const auto& folder:{trip,outing}){
            const auto child=folder/(folder==trip?fs::u8path("夜景"):deep);
            fs::remove(child/"a.jpg");
            for(auto dir=child;dir!=folder;dir=dir.parent_path()) fs::remove(dir);
            fs::remove(folder/"a.jpg");
            fs::remove(folder);
        }
        fs::remove(scrollFolder);
        if(a.images.current.path!=large.u8string() || !fs::remove(large)) return fail("latest photo");
        press(Key::E);
        if(!a.editing || a.editor.image().rgba!=pixels.rgba) return fail("edit offline original");
        if(!a.editor.beginStroke(.5f,.5f,1,0xff0000,false)) return fail("paint on offline photo");
        a.editor.endStroke();
        a.changed=true;
    }else if(stage==151){
        if(!a.edited || readTexture(a.edited).rgba!=a.editor.image().rgba ||
           readTexture(a.images.current.texture).rgba!=pixels.rgba) return fail("edited original in place");
        press(Key::Z,true);
    }else if(stage==152){
        if(a.edited || a.dirty() || a.editor.image().rgba!=pixels.rgba) return fail("undo to original texture");
        press(Key::Escape);
        if(!savePngCopy({8193,1,vector<unsigned char>(8193*4,255)},large.u8string())) return fail("replace photo");
        press(Key::E);
        if(!a.editing || a.editor.image().rgba!=pixels.rgba) return fail("edit after replacement");
        press(Key::Escape);
        press(Key::F5);
    }else if(stage==153){
        if(!a.images.current.loaded) return 0;
        if(!a.images.current.reduced() || a.images.current.info.width!=8193 ||
           a.images.current.texture->descriptor().width!=8192) return fail("reloaded reduced preview");
        press(Key::E);
        if(a.editing || !fs::remove(large)) return fail("reduced preview is read only");
        std::cout<<"Completed window checks through stage "<<stage<<"\n";
        return 1;
    }
    stageStarted=now(); ++stage; requestUpdate(); return 0;
}
} // namespace app
