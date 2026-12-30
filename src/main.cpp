// SPDX-License-Identifier: MIT
#include "app.hpp"
#include "platform.hpp"
#include <GLFW/glfw3.h>

int eui_app_run();
namespace {
std::unique_ptr<sprig::Sprig> album;
sprig::Options opts;
int result=0;
}
namespace app {
const DslAppConfig& dslAppConfig(){
    static const auto config=DslAppConfig{}.title("枝头 Sprig").pageId("sprig").appId("org.janwrice.Sprig")
        .logicalWindowSize(1160,760).centerWindow().clearColor(sprig::white)
        .windowDarkMode([]{return album && album->prefs.dark;})
        .iconPath("").fps(60)
        .onStart([]{
            album=std::make_unique<sprig::Sprig>(opts);
            opts.legacy.reset();
        })
        .onKeyEvent([](const eui::KeyEvent& e){if(album) album->key(e);})
        .onFileDrop([](const eui::FileDropEvent& e){
            if(album) album->drop(e);
        }).onShutdown([]{album.reset();});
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
    extern int probe(sprig::Sprig&,eui::Ui&);
    static int progress=0;
    if(!progress) progress=probe(*album,ui);
    if(progress){result=progress<0?-progress:0; sprig::quit();}
    else ui.rect("test.clock").size(1,1).color(sprig::clear).onFrame([](float){}).build();
#endif
    if(!opts.snapshot.empty()){
        static double begun=sprig::now(), quiet=0;
        if(!album->library.ready || album->library.busy || album->images.busy()) quiet=0;
        else if(!quiet) quiet=sprig::now();
        if((quiet && sprig::now()-quiet>.35) || sprig::now()-begun>20) {
            if(!sprig::snapshot(opts.snapshot)) result=3;
            opts.snapshot.clear();
            sprig::quit();
        } else ui.rect("capture").size(1,1).color(sprig::clear).onFrame([](float){}).build();
    }
}
} // namespace app
int main(int argc,char** argv){
    auto args=sprig::arguments(argc,argv);
    for(size_t i=0;i<args.size();i++){
        auto& a=args[i];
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
        else if(a=="--snapshot" && i+1<args.size()) opts.snapshot=args[++i];
        else if(a=="--properties") opts.properties=true;
        else if(a=="--continuous") opts.continuous=true;
        else if(a=="--edit") opts.edit=true;
        else if(a.rfind("--",0)!=0) opts.files.push_back(a);
    }
    if(opts.profile.empty()){
        auto profile=sprig::defaultProfile();
        if(profile.folder.empty()){
            sprig::startupError("无法在程序旁创建 SprigData。请把程序移到可写的文件夹后重试。");
            return 2;
        }
        opts.profile=std::move(profile.folder);
        opts.legacy=std::move(profile.legacy);
    }
    int code=eui_app_run();
    return code?code:result;
}
namespace sprig {
double now(){
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}
Sprig::Sprig(const Options& o):options(o),library(o.profile,app::requestUpdate,o.legacy),images(o.profile){
    loadSettings();
    options.legacy.reset();
    if(prefs.sidebarTree) library.trackBranches(true);
    if(prefs.order.key!=SortKey::Modified || prefs.order.ascending) applyFilter();
    for(auto& path:o.folders) library.add(path);
    receive(o.files);
    if(active>=0) tab().info=o.properties;
}
void Sprig::loadSettings(){
    if(!prefs.load(fs::u8path(options.profile)) && options.legacy) prefs=options.legacy->prefs;
}
void Sprig::saveSettings(){
    if(!prefs.save(fs::u8path(options.profile))){
        notice("设置保存失败，请检查数据目录的写入权限。");
    }
}
void Sprig::toggleSide(){ prefs.collapsed=!prefs.collapsed; saveSettings(); }
void Sprig::changeTile(int size){prefs.tile=std::clamp(size,32,384);}
void Sprig::applyFilter(bool keepMenu){
    if(!keepMenu) pathMenu={};
    jump=-1; hovered.clear(); flash.clear(); searchPosition={};
    // Library::poll only accepts results for the newest filter. Until then
    // the current rows still belong to the previous album or query.
    filterRevision=library.revision+1;
    library.filter(root,favorites,query,prefs.order,scope);
}
void Sprig::enterFolder(string path,bool directOnly){
    pathMenu={};
    if(!root || (scope.path==path && scope.directOnly==directOnly)) return;
    scope={std::move(path),directOnly};
    folderPosition={};
    applyFilter();
}
void Sprig::changeOrder(Order value){
    prefs.order=value;
    applyFilter();
    saveSettings();
}
void Sprig::notice(string s){ message=std::move(s); expires=now()+3.5; app::requestUpdate(); }
void Sprig::browse(int id,bool fav,FolderScope target){
    setSettingsPage(false);
    pathMenu={};
    if(id==root && fav==favorites && query.empty() && scope.path==target.path && scope.directOnly==target.directOnly){
        if(viewing) backToAlbum();
        return;
    }
    const int previous=root;
    viewing=false; images.show({}); root=id; favorites=fav; query.clear();
    scope=std::move(target); folderPosition={};
    applyFilter();
    // Keep the selected album's unfiltered directory snapshot available
    // even when a search hides all of its children.
    if(prefs.sidebarTree && previous!=id){
        if(previous && !trees.count(previous)) library.showTree(previous,false);
        if(id && !trees.count(id)) library.showTree(id,true);
    }
}
void Sprig::backToAlbum(){
    // Highlight the last photo only if it is already in the viewport.
    if(active>=0 && tab().list){flash=tab().path;highlightEnd=now()+.85;}
    viewing=false;
    images.show({});
}
void Sprig::reveal(int i){jump=i;}
void Sprig::pick(bool folder){
    eui::platform::FileDialogOptions d;
    d.parent=glfwGetCurrentContext();
    d.prompt=folder?"添加照片文件夹":"选择图片";
    if(!folder){
        d.allowMultiple=true; d.filterName="图片";
        d.allowedExtensions={"jpg","jpeg","jpe","jfif","png","bmp","gif","webp","svg","tif","tiff","heic","heif","avif"};
    }
    auto r=folder?eui::platform::selectDirectoryDialog(d):eui::platform::openFileDialog(d);
    if(r.selected()) receive(std::move(r.paths));
    else if(r.status==eui::platform::FileDialogStatus::Failed) notice("系统选择器不可用，可以直接拖入文件或文件夹。");
}
void Sprig::receive(vector<string> paths){
    for(auto& path:paths){
        std::error_code ec;
        auto file=fs::absolute(fs::u8path(path),ec).lexically_normal();
        if(!ec && fs::is_directory(file,ec)) {
            if(inSettings){
                setSettingsPage(false);
                if(viewing) backToAlbum();
            }
            library.add(file.u8string());
            continue;
        }
        if(!ec && fs::is_regular_file(file,ec)) open({file.u8string()});
        else notice("无法访问所选路径");
    }
}
void Sprig::open(Tab item){
    if(item.list) item.galleryAlbum=root;
    // Reuse an existing navigation order after a favorite-only database update.
    // A folder or filter change keeps the previous tab's original sequence.
    if(item.list) for(auto& t:tabs){
        if(!t.list || t.list==item.list || t.galleryAlbum!=item.galleryAlbum) continue;
        if(t.list->size()==item.list->size() &&
           std::equal(t.list->begin(),t.list->end(),item.list->begin(),
                      [](const Photo& a,const Photo& b){return a.path==b.path;})){
            item.list=t.list;
            break;
        }
    }
    for(int i=0;i<int(tabs.size());i++) if(tabs[i].path==item.path){
        if(item.list){
            tabs[i].list=item.list;
            tabs[i].galleryAlbum=item.galleryAlbum;
            tabs[i].originalList.reset();
            tabs[i].index=item.index;
            tabs[i].galleryOffset=0;
        }
        activate(i); return;
    }
    tabs.push_back(std::move(item)); activate(int(tabs.size())-1);
}
void Sprig::activate(int n){
    setSettingsPage(false);
    viewing=true;
    active=tabs.empty()?-1:std::clamp(n,0,int(tabs.size())-1);
    infoScroll=0; gifFrame=0; gifTime=0; lastClick=0;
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
    if(enable && (inSettings || !viewing || active<0 || editing || modal!=Modal::None)) return;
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
    lastClick=0;
    app::requestUpdate();
}
bool Sprig::isFavorite()const{
    if(active<0) return false;
    const auto& t=tabs[active];
    if(auto it=starEdits.find(t.path);it!=starEdits.end()) return it->second;
    if(t.list && t.index>=0) return (*t.list)[t.index].favorite;
    return false;
}
void Sprig::favorite(){
    if(active<0 || !tab().list) return;
    starEdits[tab().path]=!isFavorite();
    library.favorite(tab().path);
}
void Sprig::check(Action next){
    if(dirty()){ after=std::move(next); modal=Modal::Unsaved; app::requestUpdate(); return; }
    fullscreen(false);
    if(editing) finish();
    next();
}
bool Sprig::closing(){
    if(!dirty()) return true;
    check(quit); return false;
}
void Sprig::key(const eui::KeyEvent& e){
    using K=eui::InputKey;
    if(!e.isDown()) return;
    auto k=e.key; bool ctrl=e.modifiers.shortcut(), shift=e.modifiers.shift;
    if((k==K::Escape || k==K::F11) && e.action==core::KeyAction::Repeat) return;
    if(modal!=Modal::None){
        if(k==K::Escape){modal=Modal::None; after={};}
        app::requestUpdate(); return;
    }
    if(inSettings){
        if(k==K::Escape) setSettingsPage(false);
        else if(ctrl && k==K::B) toggleSide();
        else if(ctrl && k==K::O) check([this]{pick(false);});
        app::requestUpdate(); return;
    }
    if(pathMenu.open && k==K::Escape){pathMenu={};app::requestUpdate();return;}
    if(!ctrl && k==K::F11){
        fullscreen(!frame.fullscreen());
    }else if(ctrl){
        if(k==K::B && !frame.fullscreen()) toggleSide();
        else if(k==K::O) check([this]{pick(false);});
        else if(k==K::F) check([this]{viewing=false; images.show({}); focusSearch=true;});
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
        if(k==K::Left || k==K::Right) selectPhoto(tab().index+(k==K::Left?-1:1));
        else if(k==K::I && !editing){
            if(frame.fullscreen()){fullscreen(false);tab().info=true;}
            else tab().info=!tab().info;
        }
        else if(k==K::F) favorite();
        else if(k==K::E && !editing) edit();
        else if(k==K::R) rotate(shift?-1:1);
        else if(k==K::Digit0 || k==K::Numpad0) tab().reset();
        else if(k==K::Digit1 || k==K::Numpad1){ tab().reset(); tab().zoom=1/(fit*dpi); }
        else if(k==K::Equal || k==K::NumpadAdd) zoom(1.18f);
        else if(k==K::Minus || k==K::NumpadSubtract) zoom(1/1.18f);
        else if(editing && k==K::Enter) applyCrop();
    } else if(!viewing){
        if(k==K::PageDown || k==K::PageUp) scrollTo(scroll+(k==K::PageDown?1:-1)*viewH*.92f);
        if(k==K::Home) scrollTo(0);
        if(k==K::End) scrollTo(grid.height);
    }
    app::requestUpdate();
}
} // namespace sprig
