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
    auto read = [](const Texture& texture) {
        const auto& d=texture->descriptor();
        Bitmap b{d.width,d.height,vector<unsigned char>(d.width*d.height*4)};
        GLint previous=0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D,&previous);
        glBindTexture(GL_TEXTURE_2D,d.texture);
        glGetTexImage(GL_TEXTURE_2D,0,GL_RGBA,GL_UNSIGNED_BYTE,b.rgba.data());
        glBindTexture(GL_TEXTURE_2D,previous);
        return b;
    };
    PhotoSampler sampler;
    Bitmap pattern{64,64,vector<unsigned char>(64*64*4,255)};
    for(int y=0;y<64;y++) for(int x=0;x<64;x++){
        auto p=pattern.rgba.data()+(y*64+x)*4;
        if(x<32) p[0]=p[1]=p[2]=((x+y)%2)*255;
        else {p[0]=p[3]=(x%2)*255;p[1]=0;p[2]=255-p[3];}
    }
    auto source=upload(pattern);
    if(!source || sampler.sample(source,0,{64,64,8,2,40,50},false)!=source)
        return "identity filter";
    for(bool moving:{true,false}){
        SampleArea area{16,16,2,1,12,10};
        auto tex=sampler.sample(source,0,area,moving);
        if(!tex || tex->descriptor().width!=12 || tex->descriptor().height!=10 ||
           sampler.sample(source,0,area,moving)!=tex) return "visible area filter or cache";
        const auto b=read(tex);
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
    auto quick=read(sampler.sample(source,1,{512,512,200,300,120,1},true));
    if(quick.width!=120 || quick.rgba[0]!=65 || quick.rgba[119*4]!=204) return "live magnification";
    auto large=read(sampler.sample(source,1,{512,512,200,300,120,1},false));
    if(large.width!=120 || large.rgba[0]!=65 || large.rgba[119*4]!=204) return "panned zoom";
    for(int i=0;i<120;i++) if(large.rgba[i*4]<64 || large.rgba[i*4]>205)
        return "magnification ringing";
    std::fill(pattern.rgba.begin(),pattern.rgba.end(),255);
    source=upload(pattern,source);
    if(read(sampler.sample(source,2,{512,512,200,300,120,1},false)).rgba[0]!=255)
        return "stale edited texture";
    return nullptr;
}

int probe(sprig::Sprig& a,eui::Ui& ui){
    using namespace sprig;
    using Key=eui::InputKey;
    static const auto started=now();
    static int stage=0;
    static bool favorite=false;
    static float beforeEdit=0;
    static vector<Photo> neighbors;
    static fs::path large;
    static fs::path scrollFolder;
    static int scrollRoot=0;
    static const string treeName="冬日的海岸线与日落 · 原片和精修照片";
    static const string deepName="海风"+string(96,'W')+"落日";
    static float albumY=0,allY=0,favoritesY=0;
    static int normalW=0,normalH=0;
#ifdef _WIN32
    static RECT normalBounds{},maximizedBounds{};
#endif
    static double stageStarted=started;
    static std::uint64_t revision=0;
    static GLFWcursorposfun cursorMotion=nullptr;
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
    auto click=[&](const char* id){
        auto p=ui.find(id);
        if(!p || !p->onClick) return false;
        p->onClick();return true;
    };
    auto movePointer=[&](float x,float y,bool select=false,core::PointerButton button=core::PointerButton::Left){
        auto window=glfwGetCurrentContext();
        int w,h;
        glfwGetWindowSize(window,&w,&h);
        x*=w/a.width;
        y*=h/a.height;
        core::queuePointerMotion(window,x,y,{},{});
        if(select){
            core::queuePointerButton(window,x,y,button,core::PointerAction::Press,{});
            core::queuePointerButton(window,x,y,button,core::PointerAction::Release,{});
        }
    };
    auto albumMenu=[&](int album){
        auto id="dir"+to_string(album);
        auto dirs=ui.find("dirs"),row=ui.find(id);
        if(!dirs || !row || !row->onContextMenu || ui.find(id+".more")) return false;
        eui::PointerEvent e;
        e.button=eui::PointerButton::Right;
        e.action=eui::PointerAction::Release;
        e.x=row->x+row->width.value*.6f;
        e.y=dirs->y+row->y+row->height.value/2;
        row->onContextMenu(e,{});
        return a.modal==Modal::FolderMenu && a.managedFolder.id==album && a.folderTarget.path.empty();
    };
    auto menuItems=[&](bool topLevel){
        if(a.modal!=Modal::FolderMenu || !ui.find("folder.menu") || !ui.find("menu.open") ||
           !ui.find("menu.open")->onClick) return false;
        for(auto id:{"menu.rename","menu.excluded","folder.remove"})
            if(bool(ui.find(id))!=topLevel) return false;
        for(auto id:{"menu.add","menu.exclude","menu.siblings"})
            if(bool(ui.find(id))==topLevel) return false;
        return true;
    };
    auto hoverCrumb=[&](const char* id){
        auto p=ui.find(id);
        if(!p) return false;
        movePointer(p->x+10,p->y+12);
        return true;
    };
    auto pointAtItem=[&](int index,bool select=false,core::PointerButton button=core::PointerButton::Left){
        auto panel=ui.find("path.menu"),rows=ui.find("path.rows");
        auto item=ui.find("path.item."+to_string(index));
        if(!panel || !rows || !item) return false;
        const float x=button==core::PointerButton::Right?item->width.value*.6f:32.f;
        movePointer(panel->x+rows->x+x,panel->y+rows->y+item->y+item->height.value/2,select,button);
        return true;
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
    auto captureStage=[&](const char* name){
        if(std::getenv("SPRIG_TEST_SHOTS")){
            const auto path=fs::u8path(a.options.profile)/(string(name)+"-"+to_string(std::uint64_t(started*1000))+".png");
            snapshot(path.u8string());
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
    auto separated=[&](const char* left,const char* right){
        auto l=ui.find(left),r=ui.find(right);
        return l && r && l->x+l->width.value<=r->x;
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
        if(!a.frame.fullscreen() || !glfwGetWindowMonitor(glfwGetCurrentContext())) return false;
        int w=0,h=0;
        glfwGetFramebufferSize(glfwGetCurrentContext(),&w,&h);
        if(std::abs(a.width*a.dpi-w)>1 || std::abs(a.height*a.dpi-h)>1) return false;
#ifdef _WIN32
        if(!frame_test::Window(a.dpi).coversMonitor()) return false;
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
    if(now()-started>40) return fail("timeout");
    // A layout pass requested by the index can precede dispatch of the
    // previous step's queued move. Check its result only after dispatch.
    if(stage>=89 && core::hasPendingPointerInput(glfwGetCurrentContext())) return 0;
    if(!a.pathMenu.hot.empty() && !ui.find("path.menu"))
        return fail("hover must show the folder menu in the same update");
    if(a.pathMenu.hot.empty() && ui.find("path.menu") && a.modal!=Modal::FolderMenu)
        return fail("leaving the path and popup must dismiss the menu in the same update");
    if(a.pathMenu.open && a.library.revision<a.filterRevision && !ui.find("path.menu"))
        return fail("popup flickered while filtering");
    if(!a.library.ready || a.library.busy || a.library.revision<a.filterRevision) return 0;
    if(stage==0){
        // A previous interrupted run can leave the fixture profile collapsed.
        if(a.prefs.collapsed){a.prefs.collapsed=false;return 0;}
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
        if(auto error=frame.check(a,ui)) return fail(error);
        if(!frame.complete()) return 0;
#endif
        if(auto error=checkSampler()) return fail(error);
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
    }else if(stage==3 && !a.inSettings){
        if(!a.editing || a.tab().turns || !a.tab().info || ui.find("props") || ui.find("preview") ||
           !ui.find("rail") || a.rail!=beforeEdit || ui.find("next") || ui.find("star"))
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
        if(!click("settings") || !a.inSettings) return fail("settings with unsaved edits");
        return 0;
    }else if(stage==3){
        press(Key::Z,true);
        press(Key::F11);
        if(!a.dirty() || ui.find("canvas.hit") || !ui.find("settings.title") ||
           a.frame.fullscreen() || !click("view") || a.inSettings || !a.dirty() || a.modal!=Modal::None)
            return fail("settings must preserve the editor and block hidden shortcuts");
#ifdef _WIN32
        if(!frame_test::Window(a.dpi).clickClose() || a.modal!=Modal::Unsaved)
            return fail("custom close bypassed dirty guard");
#else
        if(a.closing()) return fail("dirty guard");
#endif
    }else if(stage==4){
        if(!ui.find("discard") || a.modal!=Modal::Unsaved) return fail("exit dialog");
        press(Key::Escape);press(Key::W,true);
    }else if(stage==5){
        if(!click("discard") || a.active!=-1 || a.editing) return fail("discard & close");
    }else if(stage==6){
        if(!click("all")) return fail("return");
    }else if(stage==7){
        if(a.library.photos().empty() || a.library.photos()[0].favorite==favorite) return 0;
        if(!click("settings") || !a.inSettings) return fail("settings");
    }else if(stage==8 && a.inSettings){
        if(now()-stageStarted<.15) return 0;
        if(a.modal!=Modal::None || ui.find("modal.bg") || ui.find("grid") || !ui.find("rail") ||
           !ui.find("sidebar.tree") || a.prefs.sidebarTree || !ui.find("settings.back") ||
           !a.frame.controls.contains(a.rail+30,30)) return fail("settings page and default tree state");
        captureStage("settings-light");
        auto size=ui.find("settings.size");
        if(!size || !size->onPress || !size->onRelease) return fail("settings thumbnail slider");
        eui::PointerEvent pointer;
        pointer.x=(size->x+size->width.value*.5f)*a.dpi;
        size->onPress(pointer,{});
        size->onRelease(pointer,{});
        a.loadSettings();
        if(a.prefs.tile!=208 || !click("default") || a.prefs.tile!=198) return fail("thumbnail size and reset");
        if(!click("group") || !click("timeline") || !click("names")) return fail("preferences");
        press(Key::Escape);
        if(a.inSettings) return fail("escape from settings");
        return 0;
    }else if(stage==8){
        if(!clickHeart()) return fail("thumbnail favorite action");
        a.changeTile(32);
    }else if(stage==9){
        if(a.library.photos().empty() || a.library.photos()[0].favorite!=favorite) return 0;
        if(!ui.find("thumb.0") || !ui.find("thumb.0.name")) return fail("no compact thumbnail/caption");
        if(a.lastTile!=32 || a.grid.gap>2.5f) return fail("wrong tile size or gap");
        eui::PointerEvent e;
        e.action=eui::PointerAction::Release;
        e.x=e.y=16*a.dpi;
        auto edge=32*a.dpi;
        ui.find("thumb.0")->onRelease(e,{0,0,edge,edge});
        if(a.active<0) return fail("center of a 32 px tile must open, not favorite");
        a.prefs.grouped=true; a.prefs.timeline=true; a.changeTile(198);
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
        auto expectedName=string("枝头 Sprig  ")+sprig::version;
        if(!ui.find("about.name") || ui.find("about.name")->text!=expectedName ||
           !ui.find("authors") || ui.find("authors")->text!="Janwrice (Jws)    ·    Ltabsyy    ·    ChatGPT" ||
           !ui.find("link.title") || ui.find("link.title")->text!="github.com/Janwrice/Sprig" ||
           !ui.find("link") || !ui.find("link")->onClick) return fail("settings version, authors and repository");
        if(std::getenv("SPRIG_TEST_SHOTS") && now()-stageStarted<.15) return 0;
        captureStage("about");
        if(!click("names") || a.prefs.showNames || !click("settings.back") || a.inSettings)
            return fail("hide filenames and return");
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
    }else if(stage==15 && !a.inSettings){
        if(now()-stageStarted<.2) return 0;
        if(!separated("sort","direction") || !separated("direction","search") ||
           !separated("search","refresh") || !separated("refresh","less") ||
           !separated("zoom","more") || ui.find("more")->x+30>a.width-a.frame.inset() ||
           !ui.find("album") || ui.find("album")->y<ui.find("sort")->y+34)
            return fail("overlapping compact toolbar");
        if(!click("settings")) return fail("compact settings");
        stageStarted=now();
        return 0;
    }else if(stage==15){
        if(now()-stageStarted<.15) return 0;
        captureStage("settings-compact");
        auto about=ui.find("about");
        if(!about || about->y+about->height.value>a.height || !ui.find("sidebar.tree") ||
           !click("all") || a.inSettings || !click("collapse")) return fail("compact settings navigation");
    }else if(stage==16){
        auto sun=ui.find("theme"),settings=ui.find("settings"),view=ui.find("view");
        if(!sun || !settings || !view || sun->y+sun->height.value>settings->y ||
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
    }else if(stage==17){
        if(!a.images.current.loaded) return 0;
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
        auto refresh=ui.find("refresh");
        if(ui.find("sort.tip") || !refresh || !refresh->onHoverChanged) return fail("album hints");
        a.expires=0;
        // Drive the actual hit target while the viewer is replaced by the
        // album. The real cursor can otherwise override a synthetic hover.
        cursorMotion=glfwSetCursorPosCallback(glfwGetCurrentContext(),nullptr);
        movePointer(refresh->x+refresh->width.value/2,refresh->y+refresh->height.value/2);
    }else if(stage==21){
        if(!ui.find("hint") || ui.find("hint")->y<ui.find("refresh")->y+ui.find("refresh")->height.value){
            if(now()-stageStarted<1.5) return 0;
            return fail(ui.find("hint")?"hint overlaps refresh":"missing refresh hint");
        }
        if(now()-stageStarted<.65) return 0;
        captureStage("compact-hint");
        glfwSetCursorPosCallback(glfwGetCurrentContext(),cursorMotion);
        movePointer(10,10);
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
        auto row=ui.find(id);
        if(!row || !ui.find("all") || row->color.g!=theme.mint.g || row->width.value!=ui.find("all")->width.value ||
           ui.find(id+".remove") || !albumMenu(a.library.folders().front().id))
            return fail("selected album should offer management by context menu only");
    }else if(stage==30 && a.modal==Modal::FolderMenu){
        if(now()-stageStarted<.16) return 0;
        captureStage("menu-album");
        if(!menuItems(true) || !click("menu.rename") || a.modal!=Modal::RenameAlbum)
            return fail("rename from the top-level album menu");
        stageStarted=now();
        return 0;
    }else if(stage==30){
        if(now()-stageStarted<.16) return 0;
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
        if(!albumMenu(a.library.folders().front().id)) return fail("album context action");
    }else if(stage==38 && a.modal==Modal::FolderMenu){
        if(!menuItems(true) || !click("menu.rename") || a.modal!=Modal::RenameAlbum)
            return fail("reopen the rename dialog");
        return 0;
    }else if(stage==38){
        if(a.modal!=Modal::RenameAlbum || !click("album.reset") || a.albumName!=a.managedFolder.folderName() ||
           !click("album.save")) return fail("restore folder name");
    }else if(stage==39){
        const auto& f=a.library.folders().front();
        if(f.name!=f.folderName()) return 0;
        if(!albumMenu(f.id)) return fail("reopen album menu");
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
        if(a.library.photos().front().favorite==favorite) return 0;
        if(!ui.find("thumb.0.heart") || !clickHeart()) return fail("toggle favorite back");
    }else if(stage==44){
        if(a.library.photos().front().favorite!=favorite) return 0;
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
           ui.find("photo")->gpuImage!=a.edited || !click("fit")) return fail("editor original pixels");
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
        if(!EqualRect(&normalBounds,&window.outer) || !window.maximizeButton()) return fail("normal window placement");
#endif
    }else if(stage==56){
        if(now()-stageStarted<.2) return 0;
#ifdef _WIN32
        frame_test::Window window(a.dpi);
        if(!IsZoomed(window.hwnd)) return fail("maximize before fullscreen");
        maximizedBounds=window.outer;
        if(!window.pressF11()) return fail("queue native F11");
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
        if(!IsZoomed(window.hwnd) || !EqualRect(&maximizedBounds,&window.outer) || !window.maximizeButton())
            return fail("F11 did not restore maximized placement");
#endif
    }else if(stage==61){
        if(now()-stageStarted<.2) return 0;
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
        if(!a.editing || a.frame.fullscreen() || !ui.find("rail") || a.rail!=196 || ui.find("props"))
            return fail("edit from fullscreen");
        fs::remove(large);
        press(Key::Escape);
        while(!a.tabs.empty()) a.closeTab(a.active);
        a.backToAlbum();
        // A separate temporary album makes the viewport span many rows.
        scrollFolder=fs::u8path(a.options.profile).parent_path()/("scroll-"+to_string(std::uint64_t(now()*1e6)));
        if(!fs::create_directory(scrollFolder)) return fail("scroll test directory");
        auto source=fs::u8path(a.library.photos().front().path);
        const char* paths[]={"","2025/大理","2025/江南","2026/大理","海边","随拍"};
        for(int i=0;i<48;++i){
            auto dir=scrollFolder/fs::u8path(paths[i%6]);
            if(i%6==4) dir/=fs::u8path(treeName+"/"+deepName);
            if(i%6==5 || (i%6==2 && i>10))
                dir=scrollFolder/fs::u8path("随拍/相机 "+to_string(i+1));
            fs::create_directories(dir);
            fs::copy_file(source,dir/("sample-"+to_string(i)+".jpg"));
        }
        a.prefs.timeline=false;
        a.changeTile(160);
        a.library.add(scrollFolder.u8string());
    }
    // Split the stage chain to stay below MSVC's block nesting limit.
    if(stage==64){
        if(!a.root || a.library.photos().size()!=48) return 0;
        scrollRoot=a.root;
        a.library.setAlbumName(scrollRoot,"旅行");
        auto bar=ui.find("scroll.seek");
        if(!bar || !bar->onPress) return fail("scrollbar for multi-row album");
        eui::PointerEvent p;
        p.y=(bar->y+bar->height.value*.32f)*a.dpi;
        bar->onPress(p,{});
        albumY=a.scroll;
        if(albumY<a.viewH) return fail("scrollbar did not move");
    }else if(stage==65){
        static int step=0;
        if(step==0){
            auto selected=ui.find("dir"+to_string(scrollRoot));
            if(a.prefs.sidebarTree || !selected || selected->onClick || a.library.tree(scrollRoot) ||
               ui.find("dir"+to_string(scrollRoot)+".toggle") ||
               !click("settings")) return fail("no disclosure or tree subscription by default");
            ++step;
            return 0;
        }
        if(step==1){
            if(!click("sidebar.tree") || !a.prefs.sidebarTree) return fail("enable tree from settings");
            a.prefs.sidebarTree=false;
            a.loadSettings();
            if(!a.prefs.sidebarTree || !click("settings.back")) return fail("remember enabled tree");
            ++step;
            return 0;
        }
        if(!a.library.tree(scrollRoot)) return 0;
        if(a.trees.count(scrollRoot)) return fail("selecting an album should not expand its tree");
        if(!click(("dir"+to_string(scrollRoot)).c_str())) return fail("reselect album");
    }else if(stage==66 || stage==68){
        if(stage==66 && (!a.trees.count(scrollRoot) || !click(("dir"+to_string(scrollRoot)).c_str())))
            return fail("toggle the selected album tree without changing the photo position");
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
        if(!a.library.photos()[14].favorite) return 0;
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
        if(a.scope.active() || a.library.photos().size()!=48 || a.children(a.scope.path).size()!=4 ||
           ui.find("folder.card.0") || !ui.find("scope.t") || ui.find("scope.t")->text!="所有图片")
            return fail("initial recursive view");
        press(Key::Home);
        a.prefs.timeline=true;
        if(!click("scope")) return fail("direct view switch");
    }else if(stage==82){
        if(now()-stageStarted<.14 || a.images.busy()) return 0;
        captureStage("path-compact");
        if(!a.scope.directOnly || a.library.photos().size()!=8 || !ui.find("folder.card.0.cover") ||
           !ui.find("folder.card.3") || ui.find("folder.card.4") || !separated("path.current","total") ||
           !separated("total","scope") || a.grid.yFor(0)!=a.grid.leading || a.grid.leading<=0)
            return fail("immediate folder cards before direct photos");
        a.reveal(0);
    }else if(stage==83){
        if(a.scroll<=0 || a.flash.empty()) return fail("jump past folder covers");
        auto tile=ui.find("thumb.0");
        if(!tile || !tile->onRelease) return fail("first local photo");
        eui::PointerEvent e;
        e.action=eui::PointerAction::Release;
        e.x=e.y=30;
        tile->onRelease(e,{0,0,120,120});
    }else if(stage==84){
        if(!a.viewing || !a.tab().list || a.tab().list->size()!=8 || !click("back"))
            return fail("folder cards in gallery");
    }else if(stage==85){
        if(!a.scope.directOnly || a.scroll<=0) return fail("direct view after preview");
        press(Key::Home);
    }else if(stage==86){
        if(!click("folder.card.0")) return fail("enter folder");
    }else if(stage==87){
        if(a.scope.path!="2025" || !a.scope.directOnly || !a.library.photos().empty() ||
           !ui.find("folder.card.1") || ui.find("empty") || !ui.find("path.ancestor.0") ||
           !click("folder.card.0")) return fail("folder without direct photos");
    }else if(stage==88){
        // From here until test exit we inject all pointer motion through EUI.
        // A real cursor passing over this test window must not replace it.
        glfwSetCursorPosCallback(glfwGetCurrentContext(),nullptr);
        if(a.scope.path!="2025/大理" || !a.scope.directOnly || a.library.photos().size()!=8 ||
           ui.find("folder.card.0") || !hoverCrumb("path.current")) return fail("deep leaf view");
    }else if(stage==89){
        if(!ui.find("path.menu") && now()-stageStarted<1) return 0;
        if(!ui.find("path.end") || ui.find("path.item.0") || !ui.find("path.up") || !hoverCrumb("path.ancestor.0"))
            return fail("hover root from a deep leaf");
    }else if(stage==90){
        if(now()-stageStarted<.18) return 0;
        captureStage("path-root-hover");
        auto first=ui.find("path.item.0.name");
        if(a.scope.path!="2025/大理" || a.library.photos().size()!=8 || ui.find("path.up") ||
           !first || first->text!="2025" || !ui.find("path.item.3") || !hoverCrumb("path.ancestor.1"))
            return fail("root hover should preview all four children without changing the grid");
    }else if(stage==91){
        if(now()-stageStarted<.18) return 0;
        captureStage("path-parent-hover");
        auto second=ui.find("path.item.1.name");
        if(a.scope.path!="2025/大理" || a.library.photos().size()!=8 || !ui.find("path.up") ||
           !second || second->text!="江南" || ui.find("path.item.2") || !pointAtItem(1))
            return fail("parent hover should preview siblings only");
    }else if(stage==92){
        static int step=0;
        if(now()-stageStarted<.15) return 0;
        if(step==0){
            auto up=ui.find("path.up");
            if(a.pathMenu.hot!="path.item.1" || !up || up->onContextMenu ||
               !pointAtItem(1,true,core::PointerButton::Right)) return fail("right-click an ancestor's child");
        }else if(step==1){
            if(!menuItems(false) || a.managedFolder.id!=scrollRoot || a.folderTarget.path!="2025/江南" ||
               a.scope.path!="2025/大理" || !a.scope.directOnly || a.library.photos().size()!=8)
                return fail("folder actions must target the previewed sibling without navigating");
            auto action=ui.find("menu.add");
            movePointer(action->x+action->width.value-16,action->y+15);
        }else if(step==2){
            if(!menuItems(false) || !ui.find("path.menu") || a.pathMenu.path!="2025")
                return fail("keep the preview behind the folder actions");
            captureStage("path-context");
            press(Key::Escape);
            if(a.modal!=Modal::None || !hoverCrumb("path.ancestor.1")) return fail("dismiss path context menu");
        }else if(!pointAtItem(1,true)) return fail("resume navigating the preview after Escape");
        if(++step<=3){stageStarted=now();return 0;}
    }else if(stage==93){
        if(now()-stageStarted<.32) return 0;
        captureStage("path-sibling");
        if(a.scope.path!="2025/江南" || !a.scope.directOnly || a.library.photos().size()!=2 ||
           !ui.find("path.end") || !click("path.ancestor.0")) return fail("sibling selection in direct mode");
        movePointer(10,10);
    }else if(stage==94){
        if(!a.scope.path.empty() || !a.scope.directOnly || !click("scope")) return fail("ancestor click");
        auto window=glfwGetCurrentContext();
        int w,h,fw,fh;
        glfwGetWindowSize(window,&w,&h);
        glfwGetFramebufferSize(window,&fw,&fh);
        glfwSetWindowSize(window,int(1080*a.dpi*w/fw),int(680*a.dpi*h/fh));
    }else if(stage==95){
        if(now()-stageStarted<.24 || a.images.busy()) return 0;
        captureStage("path-all");
        if(a.scope.active() || !hoverCrumb("path.current")) return fail("hover in all mode");
    }else if(stage==96){
        static int step=0;
        if(step==0){
            if(now()-stageStarted<.34) return 0;
            captureStage("path-popup");
            if(!pointAtItem(0,true,core::PointerButton::Right)) return fail("folder actions in recursive mode");
        }else if(step==1){
            if(!menuItems(false) || a.folderTarget.path!="2025" || a.scope.active() || !click("menu.exclude"))
                return fail("exclude the first folder from the current path popup");
            movePointer(10,10);
        }else if(step==2){
            if(a.library.excluded(scrollRoot).empty() && now()-stageStarted<2) return 0;
            if(a.scope.active() || a.library.photos().size()!=38 || a.library.directories().count("2025"))
                return fail("path popup exclusion must update the same album");
            a.library.restore(scrollRoot,"2025");
        }else if(step==3){
            if(!a.library.excluded(scrollRoot).empty() && now()-stageStarted<2) return 0;
            if(a.library.photos().size()!=48 || !hoverCrumb("path.current")) return fail("restore popup exclusion");
        }else if(ui.find("path.up") || ui.find("path.item.4") || !pointAtItem(1,true))
            return fail("current directory only");
        if(++step<=4){stageStarted=now();return 0;}
    }else if(stage==97){
        if(now()-stageStarted<.32) return 0;
        captureStage("path-continue");
        if(a.scope.path!="2026" || a.scope.directOnly || a.library.photos().size()!=8 ||
           ui.find("folder.card.0") || !ui.find("path.up") || ui.find("path.item.1") || !pointAtItem(0,true))
            return fail("continue to a grandchild without hovering the path again");
    }else if(stage==98){
        if(now()-stageStarted<.32) return 0;
        if(a.scope.path!="2026/大理" || a.scope.directOnly || !ui.find("path.end") || !click("path.up"))
            return fail("keep menu open at a leaf");
    }else if(stage==99){
        if(now()-stageStarted<.34) return 0;
        if(a.scope.path!="2026" || !ui.find("path.item.0") || !click("path.ancestor.0"))
            return fail("go up without closing popup");
        movePointer(10,10);
    }else if(stage==100){
        if(!click("scope")) return fail("return to direct mode");
    }else if(stage==101){
        if(now()-stageStarted<.2 || a.images.busy()) return 0;
        captureStage("path-cards");
        if(!click("folder.card.3")) return fail("enter many children");
        a.prefs.dark=true;
    }else if(stage==102){
        const auto& children=a.children(a.scope.path);
        if(!a.library.photos().empty() || children.size()!=14 || !hoverCrumb("path.current"))
            return fail("intermediate directory with many children");
        if(children.front()!="随拍/相机 6" || children.back()!="随拍/相机 48")
            return fail("natural folder order");
    }else if(stage==103){
        if(now()-stageStarted<.34 || a.images.busy()) return 0;
        captureStage("path-nested");
        auto menu=ui.find("path.menu");
        if(!menu || !ui.find("path.up") || !ui.find("path.scroll") || !ui.find("folder.card.7") ||
           ui.find("thumb.0") || ui.find("path.item.13")) return fail("nested view");
        movePointer(menu->x+40,menu->y+75);
    }else if(stage==104){
        if(now()-stageStarted<.26) return 0;
        if(a.pathMenu.hot!="path.item.0") return fail("hover hit through popup");
        core::queueScrollInput(glfwGetCurrentContext(),0,-20);
    }else if(stage==105){
        static int step=0;
        static float offset=0;
        if(now()-stageStarted<.2) return 0;
        if(step==0) offset=a.pathMenu.scroll;
        if(!ui.find("path.menu") || !ui.find("path.item.13") || ui.find("path.item.0") ||
           a.pathMenu.scroll!=offset || offset<=0 || a.scroll!=0 || a.scope.path!="随拍" || !a.scope.directOnly)
            return fail("context clicks must preserve the scrolled folder list and the grid");
        if(step==0){
            if(!pointAtItem(13,true,core::PointerButton::Right)) return fail("right-click the last folder");
        }else if(step==1){
            if(!menuItems(false) || a.folderTarget.path!="随拍/相机 48" ||
               !pointAtItem(12,true,core::PointerButton::Right)) return fail("right-click a different path row");
        }else if(step==2){
            if(!menuItems(false) || a.managedFolder.id!=scrollRoot || a.folderTarget.path!="随拍/相机 45")
                return fail("one right-click must retarget the menu in the scrolled path popup");
            captureStage("path-retarget");
            if(!pointAtItem(13,true)) return fail("cancel path menu by left-clicking another folder");
        }else if(a.modal!=Modal::None || ui.find("folder.menu") || !pointAtItem(13,true))
            return fail("left-click should only dismiss actions and leave the path popup usable");
        if(++step<=3){stageStarted=now();return 0;}
    }else if(stage==106){
        if(now()-stageStarted<.34) return 0;
        if(a.pathMenu.hot=="path.item.13" && now()-stageStarted<1) return 0;
        if(a.pathMenu.hot!="path.panel") return fail("leaf popup must still cover the last clicked row");
        if(a.scope.path!="随拍/相机 48" || !ui.find("path.end") || a.pathMenu.scroll!=0 ||
           a.library.photos().size()!=1 || !hoverCrumb("path.ancestor.1"))
            return fail("last row click must not dismiss a shorter popup");
    }else if(stage==107){
        if(now()-stageStarted<.18) return 0;
        auto menu=ui.find("path.menu"),up=ui.find("path.up");
        if(!menu || !up || !ui.find("path.item.0") || a.scope.path!="随拍/相机 48")
            return fail("preview a different level after scrolling");
        movePointer(menu->x+up->x+30,menu->y+up->y+18,true);
    }else if(stage==108){
        if(now()-stageStarted<.32) return 0;
        if(!a.scope.path.empty() || !a.scope.directOnly || a.library.photos().size()!=8 ||
           ui.find("path.up") || !ui.find("path.item.3")) return fail("go up relative to the previewed folder");
        movePointer(10,10);
    }else if(stage==109){
        if(!a.pathMenu.hot.empty() && now()-stageStarted<1) return 0;
        if(ui.find("path.menu") || !click("path.current")) return fail("dismiss after scroll");
    }else if(stage==110){
        if(!ui.find("path.item.0")) return fail("open menu on click");
        press(Key::Escape);
        a.prefs.dark=false;
    }else if(stage==111){
        if(a.pathMenu.open || !click("all")) return fail("escape menu");
    }else if(stage==112){
        static int step=0;
        static float initialY=0;
        const auto id="dir"+to_string(scrollRoot);
        auto dirs=ui.find("dirs"),arrow=ui.find(id+".toggle");
        if(a.root || a.favorites || a.scope.active() || ui.find("path.current") || ui.find("scope") ||
           !dirs || !arrow || !arrow->onClick || !arrow->onContextMenu)
            return fail("unselected album disclosure must leave All Photos active");
        if(step==0){
            if(a.library.tree(scrollRoot) && now()-stageStarted<2) return 0;
            if(a.library.tree(scrollRoot) || a.trees.count(scrollRoot) ||
               ui.find("dir"+to_string(a.library.folders().front().id)+".toggle"))
                return fail("only branches should offer a disclosure, before loading the tree");
            revision=a.library.revision;
            initialY=a.scroll;
        }else if(a.library.revision!=revision || a.scroll!=initialY || !a.treeHot.empty())
            return fail("a root disclosure must not move the grid, navigate or open the floating panel");
        if(step<2){
            if(step==1){
                if(!ui.find("tree."+to_string(scrollRoot)+"/2025/") && now()-stageStarted<2) return 0;
                if(!a.trees.count(scrollRoot) || !ui.find("tree."+to_string(scrollRoot)+"/2025/"))
                    return fail("expand an unselected album from its arrow");
                if(now()-stageStarted<.15) return 0;
                captureStage("tree-unselected-open");
            }else{
                if(now()-stageStarted<.15) return 0;
                captureStage("tree-unselected-closed");
            }
            movePointer(arrow->x+15,dirs->y+arrow->y+15,true);
            ++step;
            stageStarted=now();
            return 0;
        }
        if(a.library.tree(scrollRoot) && now()-stageStarted<2) return 0;
        if(a.library.tree(scrollRoot) || a.trees.count(scrollRoot) || !click(id.c_str()))
            return fail("collapse and release the unselected tree before navigating by name");
    }
    if(stage==113){
        static int phase=0;
        static float gridX,gridW,photoY,panelW;
        const string album="dir"+to_string(scrollRoot);
        const int otherRoot=a.library.folders().front().id;
        const auto other="dir"+to_string(otherRoot);
        const string prefix="tree."+to_string(scrollRoot)+"/";
        const string parent=prefix+"海边/", child=parent+treeName+"/", leaf=child+deepName+"/";
        auto dirs=ui.find("dirs"),grid=ui.find("grid"),axis=ui.find("seek");
        if(!dirs || (!grid && phase!=36) || a.rail!=196 || a.viewing || (phase<13 && a.root!=scrollRoot))
            return fail("album tree layout or click-through");
        auto point=[&](const string& id,float x,bool select=false,core::PointerButton button=core::PointerButton::Left){
            auto row=ui.find(id);
            if(!row || row->y<0 || row->y+row->height.value>dirs->height.value) return false;
            movePointer(x,dirs->y+row->y+row->height.value/2,select,button);
            return true;
        };
        if(phase>0 && phase<12 && (a.scope.active() || a.library.photos().size()!=48 ||
           grid->x!=gridX || grid->width.value!=gridW || a.scroll!=photoY))
            return fail("tree disclosure or hover moved the photo grid");
        if(phase==0){
            if(a.scope.active() || a.library.photos().size()!=48 || a.trees.count(scrollRoot) ||
               !click(album.c_str())) return fail("first click should only open the album");
            gridX=grid->x;gridW=grid->width.value;photoY=a.scroll;
        }else if(phase==1){
            if(!ui.find(parent) && now()-stageStarted<2) return 0;
            auto year=ui.find(prefix+"2025/"),next=ui.find(prefix+"2026/");
            if(!year || !next || year->y>=next->y || !ui.find(parent) || ui.find(child) ||
               !click((parent+".toggle").c_str()) || !point(album,60))
                return fail("expand an indexed branch in natural order");
        }else if(phase==2){
            if(now()-stageStarted<.14) return 0;
            captureStage("tree-inline");
            auto name=ui.find(child+".name");
            if(dirs->width.value!=a.rail || !ui.find(album+".toggle") ||
               !name || name->text.find("…")==string::npos ||
               !a.trees.at(scrollRoot).expanded.count("海边") || !point(child,6))
                return fail("album hover must leave the tree inline");
        }else if(phase==3){
            if(now()-stageStarted<.14) return 0;
            captureStage("tree-float");
            auto name=ui.find(child+".name");
            if(!name || name->text!=treeName || a.treeHot!=child || dirs->width.value<=a.rail+40 ||
               dirs->width.value>=(axis?axis->x:a.width-16) || !point(child,a.rail+38))
                return fail("hover should reveal the whole folder name without filling the window");
        }else if(phase==4){
            if(a.treeHot!=child) return fail("pointer over the grid left the floating tree");
            core::queueScrollInput(glfwGetCurrentContext(),0,-1);
        }else if(phase==5){
            auto arrow=ui.find(child+".toggle");
            if(!arrow || !point(child+".toggle",arrow->x+8,true)) return fail("click nested disclosure");
        }else if(phase==6){
            if(now()-stageStarted<.14) return 0;
            captureStage("tree-wide");
            auto name=ui.find(leaf+".name");
            if(!name || name->text.find("…")==string::npos || name->text.find("海风")!=0 ||
               name->text.find("落日")==string::npos || dirs->width.value!=(axis?axis->x:a.width-16))
                return fail("wide tree should stop at the scrollbar and preserve both ends of a name");
            if(!click((prefix+"随拍/.toggle").c_str())) return fail("expand long tree");
            a.prefs.dark=true;
        }else if(phase==7){
            auto bar=ui.find("dirs.seek");
            if(!bar || dirs->width.value<=a.rail) return fail("long tree scrollbar");
            movePointer(bar->x+5,dirs->y+bar->height.value/2);
        }else if(phase==8){
            if(now()-stageStarted<.12) return 0;
            captureStage("tree-scroll");
            if(a.treeHot!="dirs.seek" || dirs->width.value<=a.rail)
                return fail("moving onto scrollbar collapsed the tree");
            core::queueScrollInput(glfwGetCurrentContext(),0,-3);
        }else if(phase==9){
            static int step=0;
            static float offset=0;
            if(now()-stageStarted<.1) return 0;
            const auto camera=prefix+"随拍/相机 6/";
            if(step==0){offset=a.folderScroll;panelW=dirs->width.value;}
            if(offset<=0 || a.folderScroll!=offset || panelW<=a.rail || dirs->width.value!=panelW ||
               !ui.find("tree.panel") || !ui.find(camera))
                return fail("keep the scrolled floating tree open through context clicks");
            // All three clicks are beyond the fixed rail. Each lies to the
            // left of the previous menu, over a distinct visible tree row.
            if(step==0){
                if(!point(camera,panelW*.6f,true,core::PointerButton::Right))
                    return fail("right-click a nested folder in the wide tree");
            }else if(step==1){
                if(!menuItems(false) || a.folderTarget.path!="随拍/相机 6" ||
                   !point(prefix+"随拍/",panelW*.4f,true,core::PointerButton::Right))
                    return fail("right-click another row in the wide tree");
            }else if(step==2){
                if(!menuItems(false) || a.managedFolder.id!=scrollRoot || a.folderTarget.path!="随拍")
                    return fail("one right-click must retarget the menu in the wide tree");
                captureStage("tree-retarget");
                if(!point(camera,a.rail+16,true)) return fail("cancel via a different tree row");
            }else if(a.modal!=Modal::None || ui.find("folder.menu"))
                return fail("left-clicking another tree row should dismiss its context menu only");
            if(++step<=3){stageStarted=now();return 0;}
            core::queueScrollInput(glfwGetCurrentContext(),0,24);
        }else if(phase==10){
            if(now()-stageStarted<.1) return 0;
            if(a.folderScroll!=0 || !click((prefix+"随拍/.toggle").c_str()))
                return fail("scroll back and fold long branch");
            a.prefs.dark=false;
            movePointer(10,10);
        }else if(phase==11){
            if(now()-stageStarted<.1) return 0;
            if(!a.treeHot.empty() || dirs->width.value!=a.rail || !point(leaf,6,true))
                return fail("leave tree and click in the deep indentation");
        }else if(phase==12){
            if(a.scope.path!="海边/"+treeName+"/"+deepName && now()-stageStarted<1) return 0;
            if(a.scope.path!="海边/"+treeName+"/"+deepName || a.library.photos().size()!=8 ||
               !click(other.c_str())) return fail("left edge of a nested row must open that folder");
            movePointer(10,10);
        }else if(phase==13){
            if(!a.library.tree(otherRoot) && now()-stageStarted<2) return 0;
            auto row=ui.find(other);
            if(a.root!=otherRoot || !ui.find(leaf) || !row || row->onClick || !row->onContextMenu || ui.find(other+".toggle") ||
               row->cursor!=eui::CursorShape::Arrow || !point(other,60,true))
                return fail("a selected leaf album must only offer management");
        }else if(phase==14){
            if(now()-stageStarted<.12) return 0;
            captureStage("tree-leaf");
            if(a.trees.size()!=1 || a.trees.count(otherRoot) || ui.find("tree."+to_string(otherRoot)+"/.empty") ||
               ui.find(other+".more") || !point(leaf,6,true))
                return fail("reselecting a leaf must not insert a placeholder");
        }else if(phase==15){
            if(a.root==otherRoot && now()-stageStarted<1) return 0;
            if(a.root!=scrollRoot || a.scope.path!="海边/"+treeName+"/"+deepName ||
               a.library.photos().size()!=8 || !point(parent,6))
                return fail("opening a nested row in another album");
        }else if(phase==16){
            auto row=ui.find(album);
            if(!row || a.treeHot!=parent || dirs->width.value<=a.rail) return fail("floating album list");
            panelW=dirs->width.value;
            // Cross the four-pixel gap on a separate frame before the album row.
            movePointer(panelW-31,dirs->y+row->y+row->height.value+2);
        }else if(phase==17){
            if(now()-stageStarted<.12) return 0;
            if(a.treeHot!="dirs" || dirs->width.value!=panelW || !point(album,panelW-31))
                return fail("popup closed in the gap below the album");
        }else if(phase==18){
            if(now()-stageStarted<.12) return 0;
            auto row=ui.find(album);
            if(!row || a.treeHot!=album+".toggle" || dirs->width.value!=panelW || ui.find(album+".more"))
                return fail("hover at the right edge must retain the tree panel");
            movePointer(panelW-31,dirs->y+row->y+20,true,core::PointerButton::Right);
        }else if(phase==19){
            static bool switched=false;
            if(now()-stageStarted<.16) return 0;
            if(!menuItems(true) || a.managedFolder.id!=(switched?otherRoot:scrollRoot) ||
               dirs->width.value!=panelW || a.root!=scrollRoot || a.scope.path!="海边/"+treeName+"/"+deepName)
                return fail("album menu from the floating panel must preserve the current folder");
            if(!switched){
                captureStage("tree-root");
                if(!point(other,84,true,core::PointerButton::Right)) return fail("switch root album menu");
                switched=true;
                stageStarted=now();
                return 0;
            }
            if(!click("menu.outside")) return fail("dismiss switched album menu");
            movePointer(10,10);
        }else if(phase==20){
            if(!point(album,60,true)) return fail("click the album from a deep folder");
        }else if(phase==21){
            if(a.scope.active() || a.library.photos().size()!=48 || !ui.find(leaf) || !point(album,60,true))
                return fail("returning to the album must keep the whole branch open");
        }else if(phase==22){
            if(a.trees.count(scrollRoot) || ui.find(parent) || !point(album,60,true))
                return fail("only a second click on the album should collapse it");
        }else if(phase==23){
            if(ui.find(child) || !point(parent,68,true)) return fail("click a closed branch by name");
        }else if(phase==24){
            if(now()-stageStarted<.14) return 0;
            captureStage("tree-select");
            revision=a.library.revision;
            if(a.scope.path!="海边" || a.library.photos().size()!=8 || ui.find(child) || !point(parent,68,true))
                return fail("selecting a closed branch should open its photos only");
        }else if(phase==25){
            if(now()-stageStarted<.14) return 0;
            captureStage("tree-expand");
            if(a.scope.path!="海边" || a.library.revision!=revision || !point(child,6,true))
                return fail("reselecting the folder should reveal its children without reloading");
        }else if(phase==26){
            revision=a.library.revision;
            if(a.scope.path!="海边/"+treeName || ui.find(leaf) || !point(child,6,true))
                return fail("a first click in the indentation must leave the nested branch closed");
        }else if(phase==27){
            if(a.scope.path!="海边/"+treeName || a.library.revision!=revision || !ui.find(leaf) || !point(parent,68,true))
                return fail("a second click in the indentation should expand the nested branch");
        }else if(phase==28){
            revision=a.library.revision;
            if(a.scope.path!="海边" || !ui.find(leaf) || !point(parent,68,true))
                return fail("returning to an expanded parent must not close it");
        }else if(phase==29){
            if(a.scope.path!="海边" || a.library.revision!=revision || ui.find(child) || !point(parent,6,true))
                return fail("reselecting a branch should fold it without reloading the photos");
        }else if(phase==30){
            if(a.library.revision!=revision || !ui.find(leaf) || !click("scope"))
                return fail("reopening a branch should restore nested expansion");
        }else if(phase==31){
            if(!a.scope.directOnly || !a.library.photos().empty() || !point(album,60,true))
                return fail("return to the album in direct mode");
        }else if(phase==32){
            if(!a.scope.path.empty() || !a.scope.directOnly || a.library.photos().size()!=8 ||
               !ui.find(leaf) || !point(album,60,true)) return fail("preserve direct mode on return");
        }else if(phase==33){
            if(a.trees.count(scrollRoot) || ui.find(parent) || dirs->width.value!=a.rail || !a.scope.directOnly ||
               !click(album.c_str())) return fail("collapse and reopen tree in direct mode");
        }else if(phase==34){
            static int step=0;
            if(step==0){
                auto row=ui.find(parent);
                if(!row || !row->onContextMenu) return fail("tree context target");
                movePointer(74,dirs->y+row->y+row->height.value/2,true,core::PointerButton::Right);
                ++step;
                stageStarted=now();
                return 0;
            }
            if(step==1){
                if(now()-stageStarted<.16) return 0;
                captureStage("menu-tree");
                if(!menuItems(false) || a.folderTarget.path!="海边" || !a.scope.path.empty() || ui.find(child))
                    return fail("tree right-click must target a subfolder without selecting or expanding it");
                press(Key::Escape);
                if(a.modal!=Modal::None) return fail("escape from tree context menu");
                movePointer(10,10);
                ++step;
                return 0;
            }
            if(!ui.find(parent) || !click(parent.c_str())) return fail("open a folder before hiding the tree");
        }else if(phase==35){
            if(a.scope.path!="海边" || !click("settings")) return fail("settings from a nested path");
        }else if(phase==36){
            if(!click("sidebar.tree") || a.prefs.sidebarTree || !a.trees.empty() || !a.treeHot.empty() ||
               !click("settings.back")) return fail("disable an expanded tree");
        }else{
            if(a.library.tree(scrollRoot) && now()-stageStarted<2) return 0;
            if(a.library.tree(scrollRoot) || ui.find(parent) || ui.find("tree.panel") || ui.find(album+".toggle") ||
               a.scope.path!="海边" || !a.scope.directOnly || !ui.find("folder.card.0"))
                return fail("hidden tree must preserve folder navigation");
            auto card=ui.find("folder.card.0");
            movePointer(grid->x+card->x+30,grid->y+card->y+30,true,core::PointerButton::Right);
        }
        if(++phase<=37){stageStarted=now();return 0;}
    }
    if(stage==114){
        static int step=0;
        static int promoted=0;
        static int parentTab=-1;
        const auto& excluded=a.library.excluded(scrollRoot);
        const auto album="dir"+to_string(scrollRoot);
        auto cardMenu=[&](int index=0){
            auto grid=ui.find("grid"),card=ui.find("folder.card."+to_string(index));
            if(!grid || !card || !card->onContextMenu) return false;
            movePointer(grid->x+card->x+30,grid->y+card->y+30,true,core::PointerButton::Right);
            return true;
        };
        if(step==0){
            if(now()-stageStarted<.16) return 0;
            captureStage("menu-card");
            auto action=ui.find("menu.exclude");
            if(!menuItems(false) || a.scope.path!="海边" || a.folderTarget.path!="海边/"+treeName ||
               !action) return fail("exclude a child from the folder card menu");
            movePointer(action->x+32,action->y+16,true);
        }else if(step==1){
            if(excluded.empty() && now()-stageStarted<2) return 0;
            if(excluded.size()!=1 || excluded.front()!="海边/"+treeName ||
               a.library.directories().count(excluded.front()) || !click("all"))
                return fail("excluded subtree still appears in the directory index");
        }else if(step==2){
            if(a.root || a.library.photos().size()<40) return fail("all photos after exclusion");
            for(const auto& photo:a.library.photos())
                if(photo.path.find(deepName)!=string::npos) return fail("excluded photos leaked into all photos");
            if(!albumMenu(scrollRoot)) return fail("manage exclusions from all photos");
        }else if(step==3){
            if(!menuItems(true) || !click("menu.excluded")) return fail("manage excluded paths");
        }else if(step==4){
            if(a.modal!=Modal::Excluded || !click("excluded.restore.0")) return fail("restore a single exclusion");
        }else if(step==5){
            if(!excluded.empty() && now()-stageStarted<2) return 0;
            int restored=0;
            for(const auto& photo:a.library.photos()) if(photo.path.find(deepName)!=string::npos) ++restored;
            if(!excluded.empty() || restored!=8 || !ui.find("excluded.empty") || !click("dismiss"))
                return fail("restore nested photos in all photos");
        }else if(step==6){
            if(!click(album.c_str())) return fail("return to album after restoring photos");
        }else if(step==7){
            const auto sequence=a.library.snapshot();
            if(sequence->size()!=48) return fail("restored photo sequence");
            int photo=0;
            while(photo<int(sequence->size()) && (*sequence)[photo].name!="sample-0.jpg") ++photo;
            if(photo==int(sequence->size())) return fail("top-level gallery fixture");
            a.open({(*sequence)[photo].path,sequence,photo});
            parentTab=a.active;
            a.backToAlbum();
            if(!click("scope")) return fail("browse restored folder cards");
        }else if(step==8){
            if(!a.scope.directOnly || !cardMenu()) return fail("right click a first-level folder card");
        }else if(step==9){
            if(!menuItems(false) || !click("menu.siblings")) return fail("exclude siblings command");
        }else if(step==10){
            if(now()-stageStarted<.16) return 0;
            captureStage("exclude-siblings");
            if(a.modal!=Modal::ExcludeSiblings || !excluded.empty() || !click("ok"))
                return fail("exclude siblings only after confirmation");
        }else if(step==11){
            if(excluded.size()!=4 && now()-stageStarted<2) return 0;
            const auto& t=a.tab();
            if(!t.list || t.list->size()!=8 || t.index<0 || t.index>=8 || (*t.list)[t.index].path!=t.path)
                return fail("existing gallery must keep the current photo and drop excluded neighbors");
            for(const auto& p:*t.list)
                if(fs::u8path(p.path).parent_path()!=scrollFolder) return fail("excluded photo in gallery");
            if(excluded.size()!=4 || !a.children("").empty() || ui.find("folder.card.0") ||
               a.library.photos().size()!=8 || !albumMenu(scrollRoot))
                return fail("exclude siblings including the selected folder while preserving direct photos");
        }else if(step==12){
            if(!click("menu.excluded")) return fail("reopen exclusion manager");
        }else if(step==13){
            if(now()-stageStarted<.16) return 0;
            captureStage("excluded-folders");
            if(!ui.find("excluded.restore.3") || !click("excluded.all")) return fail("restore every sibling");
        }else if(step==14){
            if(!excluded.empty() && now()-stageStarted<2) return 0;
            const auto& t=a.tab();
            if(!t.list || t.list->size()!=48 || t.originalList || t.index<0 || t.index>=48 ||
               (*t.list)[t.index].path!=t.path) return fail("restore the gallery and photo position");
            if(!excluded.empty() || !ui.find("folder.card.3") || !click("dismiss"))
                return fail("restore all folder cards");
        }else if(step==15){
            if(!cardMenu(1)) return fail("context menu after restoring a folder");
        }else if(step==16){
            static bool switched=false;
            if(!switched){
                if(!menuItems(false) || a.folderTarget.path!="2026" || !cardMenu(0))
                    return fail("switch between folder cards by right-clicking");
                switched=true;
                return 0;
            }
            if(a.folderTarget.path!="2025" || !click("menu.add")) return fail("promote child to album");
        }else if(step==17){
            if(a.root==scrollRoot && now()-stageStarted<3) return 0;
            promoted=a.root;
            if(!promoted || promoted==scrollRoot || a.library.photos().size()!=10)
                return fail("promoted album must open without duplicating its photos");
            const auto sequence=a.library.snapshot();
            a.open({sequence->front().path,sequence,0});
            a.backToAlbum();
            a.library.exclude(scrollRoot,"2025");
        }else if(step==18){
            if(excluded.empty() && now()-stageStarted<2) return 0;
            const auto& parent=a.tabs.at(parentTab);
            if(a.root!=promoted || a.library.photos().size()!=10 || !a.tab().list || a.tab().list->size()!=10 ||
               !parent.list || parent.list->size()!=38 || !albumMenu(promoted))
                return fail("parent exclusion must only trim the parent gallery");
        }else if(step==19){
            if(!click("folder.remove")) return fail("remove promoted album");
        }else if(step==20){
            if(!click("ok")) return fail("confirm removal of promoted album");
        }else{
            for(const auto& folder:a.library.folders()) if(folder.id==promoted) return 0;
            if(a.tab().list || excluded.size()!=1 || !a.library.isExcluded(a.tab().path))
                return fail("removed album no longer contributes its hidden subtree");
            if(!albumMenu(scrollRoot)) return fail("reopen original album menu");
        }
        if(++step<=21){stageStarted=now();return 0;}
    }else if(stage==115){
        if(!click("folder.remove")) return fail("remove test album");
    }else if(stage==116){
        if(!click("ok")) return fail("confirm removal of test album");
    }else if(stage==117){
        if(a.root || a.prefs.position(scrollRoot,false).index!=-1) return fail("removed album position retained");
        a.prefs.timeline=true;
        a.changeTile(198);
        fs::remove_all(scrollFolder);
        return 1;
    }
    stageStarted=now(); ++stage; requestUpdate(); return 0;
}
} // namespace app
