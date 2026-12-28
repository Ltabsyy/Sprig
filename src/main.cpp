// SPDX-License-Identifier: MIT
#include "app.hpp"
#include "branding.hpp"
#include "diagnostics.hpp"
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
            SPRIG_LOG("app.start files=%zu folders=%zu",opts.files.size(),opts.folders.size());
            album=std::make_unique<sprig::Sprig>(opts);
            opts.legacy.reset();
        })
        .onKeyEvent([](const eui::KeyEvent& e){if(album) album->key(e);})
        .onFileDrop([](const eui::FileDropEvent& e){
            if(album) album->drop(e);
        }).onShutdown([]{
            SPRIG_LOG("app.shutdown.begin");
            album.reset();
            SPRIG_LOG("app.shutdown.end");
        });
    return config;
}
void compose(eui::Ui& ui,const eui::Screen& screen){
    static bool init=false;
    if(!init) {
        sprig::setupWindow([]{return album->closing();});
        SPRIG_LOG("window.ready");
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
#ifdef SPRIG_ENABLE_LOGGING
    sprig::diagnostics::Session session(opts.profile,sprig::version);
#endif
    int code=eui_app_run();
    SPRIG_LOG("session.exit code=%d",code?code:result);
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
    if(prefs.order.key!=SortKey::Modified || prefs.order.ascending) applyFilter();
    // Snapshot automation cannot interact with the folder choice dialog.
    if(o.snapshot.empty()) library.inspect(o.folders);
    else library.addBatch(o.folders,Subfolders::Include);
    receive(o.files);
    if(active>=0) tab().info=o.properties;
}
void Sprig::loadSettings(){
    if(!prefs.load(fs::u8path(options.profile)) && options.legacy) prefs=options.legacy->prefs;
}
void Sprig::saveSettings(){
    if(!prefs.save(fs::u8path(options.profile))){
        SPRIG_LOG("settings.save.failed");
        notice("设置保存失败，请检查数据目录的写入权限。");
    }
}
void Sprig::toggleSide(){ prefs.collapsed=!prefs.collapsed; saveSettings(); }
void Sprig::changeTile(int size){prefs.tile=std::clamp(size,32,384);}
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
void Sprig::browse(int id,bool fav){
    if(id==root && fav==favorites && query.empty()){
        if(viewing) backToAlbum();
        return;
    }
    viewing=false; images.show({}); root=id; favorites=fav; query.clear();
    applyFilter();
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
    vector<string> folders;
    for(auto& path:paths){
        std::error_code ec;
        auto file=fs::absolute(fs::u8path(path),ec).lexically_normal();
        if(!ec && fs::is_directory(file,ec)) {folders.push_back(file.u8string()); continue;}
        if(!ec && fs::is_regular_file(file,ec)) open({file.u8string()});
        else notice("无法访问所选路径");
    }
    if(options.snapshot.empty()) library.inspect(std::move(folders));
    else library.addBatch(std::move(folders),Subfolders::Include);
}
void Sprig::finishImport(bool accept){
    if(modal!=Modal::AddAlbum || library.choices.empty()) return;
    auto& batch=library.choices.front();
    if(accept && applyRemaining){
        vector<string> selected;
        selected.swap(batch);
        if(importMode==Subfolders::Include){
            // Keep conflicting folders in the dialog for a different choice.
            auto conflict=std::stable_partition(selected.begin(),selected.end(),[this](const string& path){
                return !Folder{0,path}.hasAlbumBelow(library.folders());
            });
            batch.assign(conflict,selected.end());
            selected.erase(conflict,selected.end());
        }
        library.addBatch(std::move(selected),importMode);
    }else{
        if(accept) library.add(std::move(batch.front()),importMode);
        batch.erase(batch.begin());
    }
    if(batch.empty()) library.choices.pop_front();
    modal=Modal::None;
    app::requestUpdate();
}
void Sprig::dismissDialog(){
    if(modal==Modal::AddAlbum) finishImport(false);
    else {modal=Modal::None;after={};}
}
void Sprig::open(Tab item){
    SPRIG_LOG("viewer.open album=%d index=%d",int(bool(item.list)),item.index);
    // Reuse an existing navigation order after a favorite-only database update.
    // A folder or filter change keeps the previous tab's original sequence.
    if(item.list) for(auto& t:tabs){
        if(!t.list || t.list==item.list) continue;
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
    infoScroll=0; gifFrame=0; gifTime=0; lastClick=0;
    images.show(active<0?string():tab().path);
}
void Sprig::closeTab(int n){
    if(n<0 || n>=int(tabs.size())) return;
    SPRIG_LOG("viewer.close_tab index=%d",n);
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
    SPRIG_LOG("viewer.select index=%d",index);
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
    SPRIG_LOG("window.close.request dirty=%d tabs=%zu",int(dirty()),tabs.size());
    if(!dirty()) return true;
    check([]{SPRIG_LOG("window.close.confirmed"); quit();}); return false;
}
void Sprig::key(const eui::KeyEvent& e){
    using K=eui::InputKey;
    if(!e.isDown()) return;
    auto k=e.key; bool ctrl=e.modifiers.shortcut(), shift=e.modifiers.shift;
    if((k==K::Escape || k==K::F11) && e.action==core::KeyAction::Repeat) return;
    if(modal!=Modal::None){
        if(k==K::Escape) dismissDialog();
        else if(modal==Modal::AddAlbum && e.action==core::KeyAction::Press){
            if(k==K::Enter) finishImport(true);
            if(k==K::Up || k==K::Down){
                const int step=k==K::Up?2:1;
                importMode=Subfolders((int(importMode)+step)%3);
                if(importConflict && importMode==Subfolders::Include)
                    importMode=k==K::Up?Subfolders::Separate:Subfolders::Ignore;
            }
        }
        app::requestUpdate(); return;
    }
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
