// SPDX-License-Identifier: MIT
#include "app.hpp"
#include "formats.hpp"
#include "platform.hpp"
#include <GLFW/glfw3.h>
#include <cstdio>

int eui_app_run();
namespace {
std::unique_ptr<sprig::Sprig> album;
sprig::Options opts;
#ifdef SPRIG_WINDOW_TEST
bool interactive=false;
int result=1; // An interrupted window probe must not report success.
#else
int result=0;
#endif
}
namespace app {
const DslAppConfig& dslAppConfig(){
    static const auto config=DslAppConfig{}.title("枝头 Sprig").pageId("sprig").appId("org.janwrice.Sprig")
        .logicalWindowSize(1160,760).centerWindow().clearColor(sprig::white)
        .windowDarkMode([]{return album && album->prefs.dark;})
        .iconPath("").fps(60)
        .onStart([]{album=std::make_unique<sprig::Sprig>(std::move(opts));})
        .onKeyEvent([](const eui::KeyEvent& e){if(album) album->key(e);})
        .onFileDrop([](const eui::FileDropEvent& e){if(album) album->drop(e);})
        .onShutdown([]{album.reset();});
    return config;
}
void compose(eui::Ui& ui,const eui::Screen& screen){
    static bool init=false;
    if(!init) {
        sprig::setupWindow([]{return album->closing();});
        init=true;
    }
    album->compose(ui,screen);
#ifdef SPRIG_WINDOW_TEST
    extern int probe(sprig::Sprig&,eui::Ui&,bool interactive);
    static int progress=0;
    if(!progress) progress=probe(*album,ui,interactive);
    if(progress){result=progress<0?-progress:0; sprig::quit();}
    else ui.rect("test.clock").size(1,1).color(sprig::clear).onFrame([](float){}).build();
#endif
    auto& capture=album->options.snapshot;
    if(!capture.empty()){
        static double begun=sprig::now(), quiet=0;
        if(!album->library.ready || album->library.busy || album->images.busy()) quiet=0;
        else if(!quiet) quiet=sprig::now();
        if((quiet && sprig::now()-quiet>.35) || sprig::now()-begun>20) {
            if(!sprig::snapshot(capture)) result=3;
            capture.clear();
            sprig::quit();
        } else ui.rect("capture").size(1,1).color(sprig::clear).onFrame([](float){}).build();
    }
}
} // namespace app
int main(int argc,char** argv){
    auto args=sprig::arguments(argc,argv);
    for(size_t i=0;i<args.size();i++){
        auto& a=args[i];
#ifdef SPRIG_WINDOW_TEST
        if(a=="--interactive"){interactive=true;continue;}
#endif
        if(a=="--profile"){
#ifdef SPRIG_WINDOW_TEST
            if(i+1>=args.size()) return 2;
            opts.profile=args[++i];
#else
            sprig::startupError("本版将数据固定保存在程序旁的 SprigData 文件夹。请移除 --profile 参数后启动。");
            return 2;
#endif
        }
        else if(a=="--folder" && i+1<args.size()) opts.folders.push_back(args[++i]);
        else if(a=="--snapshot"){
            if(i+1>=args.size() || args[i+1].empty()) return 2;
            opts.snapshot=args[++i];
        }
        else if(a=="--properties") opts.properties=true;
        else if(a=="--continuous") opts.continuous=true;
        else if(a=="--edit") opts.edit=true;
        else if(a.rfind("--",0)!=0) opts.files.push_back(a);
    }
#ifdef SPRIG_WINDOW_TEST
    if(opts.profile.empty() || !opts.snapshot.empty()){
        std::fprintf(stderr,"window_test requires a dedicated --profile and uses SPRIG_TEST_SHOTS for captures.\n");
        return 2;
    }
    const bool hidden=!interactive;
#else
    const bool hidden=!opts.snapshot.empty();
    opts.profile=sprig::defaultProfile();
    if(opts.profile.empty()){
        if(hidden) return 2;
        sprig::startupError("无法在程序旁创建 SprigData。请把程序移到可写的文件夹后重试。");
        return 2;
    }
#endif
    opts.silentDevice=hidden;
    int code=hidden?sprig::runHidden():eui_app_run();
    return code?code:result;
}
namespace sprig {
double now(){
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}
Sprig::Sprig(Options o):options(std::move(o)),library(options.profile,app::requestUpdate),images(options.profile,options.silentDevice){
    loadSettings();
    images.video.volume(prefs.muted?0:prefs.volume/100.f);
    if(prefs.order.key!=SortKey::Modified || prefs.order.ascending) applyFilter();
    library.addBatch(std::move(options.folders));
    receive(options.files);
    options.files.clear();
    if(active>=0) tab().info=options.properties;
}
void Sprig::loadSettings(){
    prefs.load(fs::u8path(options.profile));
}
void Sprig::saveSettings(){
    if(!prefs.save(fs::u8path(options.profile)))
        notice("设置保存失败，请检查数据目录的写入权限。");
}
void Sprig::toggleSide(){ prefs.collapsed=!prefs.collapsed; saveSettings(); }
void Sprig::applyFilter(){
    jump=-1; hovered.clear(); flash.clear(); searchPosition={};
    // Library::poll only accepts results for the newest filter. Until then
    // the current rows still belong to the previous album or query.
    filterRevision=library.revision+1;
    library.filter(root,favorites,query,prefs.order);
}
void Sprig::changeOrder(Order value){
    prefs.order=value;
    applyFilter();
    saveSettings();
}
void Sprig::notice(string s){ message=std::move(s); expires=now()+3.5; app::requestUpdate(); }
void Sprig::browse(int id,bool fav,bool keepQuery){
    pathMenu={};
    if(id==root && fav==favorites && (keepQuery || query.empty())){
        if(viewing) backToAlbum();
        return;
    }
    if(viewing) backToAlbum();
    root=id;
    favorites=fav;
    if(!keepQuery) query.clear();
    ancestors.clear();
    for(auto f=library.folder(root); f && f->parent; f=library.folder(f->parent))
        ancestors.push_back(f->parent);
    if(prefs.sidebarTree && !ancestors.empty()) library.reveal(root);
    revealRoot=root!=0;
    applyFilter();
}
void Sprig::backToAlbum(){
    // Highlight the last photo only if it is already in the viewport.
    if(active>=0 && tab().list){flash=tab().path;highlightEnd=now()+.85;}
    viewing=false;
    images.show({});
}
void Sprig::pick(bool folder){
    eui::platform::FileDialogOptions d;
    d.parent=glfwGetCurrentContext();
    d.prompt=folder?"添加相册文件夹":"选择照片或视频";
    if(!folder){
        d.allowMultiple=true; d.filterName="照片和视频";
        d.allowedExtensions.assign(imageExtensions.begin(),imageExtensions.end());
        d.allowedExtensions.insert(d.allowedExtensions.end(),videoExtensions.begin(),videoExtensions.end());
    }
    auto r=folder?eui::platform::selectDirectoryDialog(d):eui::platform::openFileDialog(d);
    if(r.selected()) receive(r.paths);
    else if(r.status==eui::platform::FileDialogStatus::Failed) notice("系统选择器不可用，可以直接拖入文件或文件夹。");
}
void Sprig::receive(const vector<string>& paths){
    vector<string> folders;
    for(const auto& path:paths){
        std::error_code ec;
        auto file=fs::absolute(fs::u8path(path),ec).lexically_normal();
        if(!ec && fs::is_directory(file,ec)) {folders.push_back(file.u8string()); continue;}
        if(!ec && fs::is_regular_file(file,ec)) open({file.u8string()});
        else notice("无法访问所选路径");
    }
    library.addBatch(std::move(folders));
}
void Sprig::dismissDialog(){
    modal=Modal::None;
    after={};
}
void Sprig::syncExclusions(std::uint64_t previous){
    pathMenu={};
    flash.clear();
    // Detach the old strip immediately, keeping the current pixels and edits.
    // A distinct shared selection is queried only once on the index thread.
    vector<std::shared_ptr<const Library::View>> pending;
    for(auto& t:tabs){
        if(!t.origin) continue;
        const int id=t.origin->album;
        const auto* folder=library.folder(id);
        // A later exclusion may have superseded a queued reply. Only skip
        // unaffected tabs if they still have a usable list.
        if(t.list && folder && library.folder(folder->source)->exclusionRevision<=previous) continue;
        t.list.reset();
        t.index=-1;
        t.galleryOffset=0;
        if(id && !folder){
            if(std::find(library.forgotten.begin(),library.forgotten.end(),id)!=library.forgotten.end())
                t.origin.reset();
            continue;
        }
        if(std::find(pending.begin(),pending.end(),t.origin)!=pending.end()) continue;
        pending.push_back(t.origin);
        library.refreshGallery(*t.origin,[this,origin=t.origin](Library::PhotoList rows){
            if(!rows) return;
            for(auto& tab:tabs) if(tab.origin==origin){
                auto it=std::find_if(rows->begin(),rows->end(),[&](const Photo& p){return p.path==tab.path;});
                if(it==rows->end()) continue;
                tab.list=rows;
                tab.index=int(it-rows->begin());
            }
        });
    }
}
void Sprig::open(Tab item){
    if(item.list && item.list==library.snapshot()){
        const auto* folder=library.folder(root);
        for(auto& t:tabs) if(t.list==item.list && t.origin){item.origin=t.origin;break;}
        if(!item.origin) item.origin=std::make_shared<Library::View>(
            Library::View{root,favorites,folder && folder->aggregate(),query,prefs.order});
    }
    for(int i=0;i<int(tabs.size());i++) if(tabs[i].path==item.path){
        if(item.list){
            tabs[i].list=item.list;
            tabs[i].origin=item.origin;
            tabs[i].index=item.index;
            tabs[i].galleryOffset=0;
        }
        activate(i); return;
    }
    tabs.push_back(std::move(item)); activate(int(tabs.size())-1);
}
void Sprig::activate(int n){
    viewing=true;
    active=tabs.empty()?-1:std::clamp(n,0,int(tabs.size())-1);
    infoScroll=0; gifFrame=0; gifTime=0; lastClick=0; scrub=-1;
    images.show(active<0?string():tab().path);
}
void Sprig::closeTab(int n){
    if(n<0 || n>=int(tabs.size())) return;
    if(tabs.size()==1 && tabs[n].list){
        backToAlbum();
        tabs.clear(); active=-1;
        return;
    }
    tabs.erase(tabs.begin()+n);
    activate(active-(n<active));
}
void Sprig::selectPhoto(int index){
    if(active<0 || editing) return;
    auto& t=tab();
    if(!t.list || index<0 || index>=int(t.list->size())) return;
    t.galleryOffset=0;
    if(index==t.index) return;
    t.index=index; t.path=(*t.list)[index].path; t.turns=0; t.reset();
    windowedView={};
    activate(active);
}
void Sprig::fullscreen(bool enable){
    if(enable==frame.fullscreen()) return;
    if(enable && (!viewing || active<0 || editing || modal!=Modal::None)) return;
    if(!frame.setFullscreen(enable)){notice("无法切换全屏显示");return;}
    // Fit the whole photo on entry. Keep the regular viewer's pan and zoom
    // separate from fullscreen inspection, until the photo or rotation changes.
    if(active>=0){
        auto& t=tab();
        if(enable) windowedView={t.zoom,t.dx,t.dy};
        t.reset();
        if(!enable){t.zoom=windowedView.zoom;t.dx=windowedView.dx;t.dy=windowedView.dy;}
    }
    hovered.clear();
    scrub=-1;
    lastClick=0;
    app::requestUpdate();
}
bool Sprig::isFavorite()const{
    return active>=0 && library.isFavorite(tabs[active].path);
}
void Sprig::favorite(){
    if(active>=0 && tab().list) library.favorite(tab().path);
}
void Sprig::check(Action next){
    if(dirty()){ after=std::move(next); modal=Modal::Unsaved; app::requestUpdate(); return; }
    fullscreen(false);
    if(editing) finish();
    next();
}
bool Sprig::closing(){
    if(!dirty()) return true;
    check([]{quit();});
    return false;
}
void Sprig::key(const eui::KeyEvent& e){
    using K=eui::InputKey;
    if(!e.isDown()) return;
    auto k=e.key; bool ctrl=e.modifiers.shortcut(), shift=e.modifiers.shift;
    if((k==K::Escape || k==K::F11) && e.action==core::KeyAction::Repeat) return;
    if(modal!=Modal::None){
        if(k==K::Escape) dismissDialog();
        app::requestUpdate(); return;
    }
    if(k==K::Escape && pathMenu.target){
        pathMenu={};
    }else if(!ctrl && k==K::F11){
        fullscreen(!frame.fullscreen());
    }else if(ctrl){
        if(k==K::B && !frame.fullscreen()) toggleSide();
        else if(k==K::O) check([this]{pick(false);});
        else if(k==K::F) check([this]{pathMenu={};viewing=false; images.show({}); focusSearch=true;});
        else if(k==K::Tab && !tabs.empty()) check([this,shift]{activate((active+(shift?-1:1)+int(tabs.size()))%int(tabs.size()));});
        else if(k==K::W && viewing) check([this]{closeTab(active);});
        else if(k==K::S && editing) save();
        else if(editing && (k==K::Z || k==K::Y)) undo(k==K::Y || shift);
    } else if(k==K::F5){
        images.retryFailed();library.refresh();
        if(viewing && active>=0 && !editing) images.show(tab().path,true);
    } else if(k==K::Escape){
        if(frame.fullscreen()) fullscreen(false);
        else if(editing && selection) selection={};
        else if(editing) check([]{});
        else if(viewing && active>=0 && tab().info) tab().info=false;
        else if(viewing) backToAlbum();
        else if(!query.empty()){query.clear();applyFilter();}
    } else if(viewing && active>=0){
        auto& movie=images.video;
        if(movie.active() && shift && (k==K::Left || k==K::Right))
            movie.seek(movie.position+(k==K::Left?-5:5));
        else if(k==K::Left || k==K::Right) selectPhoto(tab().index+(k==K::Left?-1:1));
        else if(k==K::I && !editing){
            if(frame.fullscreen()){fullscreen(false);tab().info=true;}
            else tab().info=!tab().info;
        }
        else if(k==K::F) favorite();
        else if(movie.active()){
            if(k==K::Space && e.action!=core::KeyAction::Repeat) movie.toggle();
            if(k==K::M && e.action!=core::KeyAction::Repeat) setVolume(prefs.volume?prefs.volume:70,!prefs.muted && prefs.volume!=0);
        }
        else if(k==K::E && !editing) edit();
        else if(k==K::R) rotate(shift?-1:1);
        else if(k==K::Digit0 || k==K::Numpad0) tab().reset();
        else if(k==K::Digit1 || k==K::Numpad1) actualPixels();
        else if(k==K::Equal || k==K::NumpadAdd) zoom(Tab::zoomStep);
        else if(k==K::Minus || k==K::NumpadSubtract) zoom(1/Tab::zoomStep);
        else if(editing && k==K::Enter) applyCrop();
    } else if(!viewing){
        if(k==K::PageDown || k==K::PageUp) scrollTo(scroll+(k==K::PageDown?1:-1)*viewH*.92f);
        if(k==K::Home) scrollTo(0);
        if(k==K::End) scrollTo(grid.height);
    }
    app::requestUpdate();
}
} // namespace sprig
