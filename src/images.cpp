// SPDX-License-Identifier: MIT
#include "images.hpp"
#include "platform.hpp"
#include "eui/app.h"
#include <glad/glad.h>
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <cstdio>
#include <fstream>

namespace sprig {
namespace fs = std::filesystem;
namespace {
// Each requested tile has at least one texture pixel per displayed pixel,
// unless its source is smaller. Nearby zoom settings reuse the same textures.
constexpr int edges[] = {48, 72, 112, 160, 224, 320, 448, 640, 896, 1280, 1792};
const int* tileSize(int edge) {
    return std::lower_bound(std::begin(edges),std::end(edges),std::min(edge,edges[std::size(edges)-1]));
}
struct Owner {
    GLuint id = 0;
    ~Owner() { if (id) glDeleteTextures(1, &id); }
};
// Hash the path once even when trying nearby sizes during a zoom gesture.
constexpr std::uint64_t prime=1099511628211ull;
std::uint64_t sourceKey(const Photo& p) {
    const auto stamp=(p.pathKey()^std::uint64_t(p.modified))*prime;
    return (stamp^p.bytes)*prime;
}
std::uint64_t keyFor(std::uint64_t source,int edge) {
    // Filter revision makes pre-Lanczos thumbnails age out under the usual cap.
    const auto size=(source^std::uint64_t(edge))*prime;
    return (size^3)*prime;
}
Bitmap readThumbnail(Decoder& decoder,const fs::path& dir,std::uint64_t id,const std::string& path,int edge,bool* preview,
                     int& seconds,const std::atomic_bool* cancel) {
    // Format the stable on-disk name only for jobs that missed the memory cache.
    char digits[17];
    std::snprintf(digits,sizeof digits,"%016llx",static_cast<unsigned long long>(id));
    const std::string key=digits;
    std::error_code ec;
    auto shard=dir/key.substr(0,2);
    auto file=shard/(key+".png");
    if(fs::is_regular_file(file,ec)){
        // Our PNG copies already contain upright pixels and no metadata.
        Bitmap cached=decoder.decode(file.u8string(),edge,nullptr,false,1);
        if(cached && cached.width==cached.height){
            if(cancel) std::ifstream(shard/(key+".sec"))>>seconds;
            return cached;
        }
    }
    Bitmap result=cancel?videoPoster(path,edge,seconds,*cancel):decoder.thumbnail(path,edge,preview);
    if(preview && *preview) return result; // Never persist a reduced decode.
    if(result){
        fs::create_directories(shard,ec);
        if(!ec && savePngCopy(result,file.u8string())){
            if(cancel && seconds>0) std::ofstream(shard/(key+".sec"))<<seconds;
            // Amortize pruning, and only touch cache files with our own naming pattern.
            static std::atomic<unsigned> writes{0};
            if(++writes%8==0) {
                std::vector<std::pair<fs::file_time_type,fs::path>> old;
                std::uintmax_t bytes=0;
                for(fs::directory_iterator i(shard,ec),end; !ec && i!=end;i.increment(ec)){
                    auto name=i->path().filename().u8string();
                    if(name.size()!=20 || name.substr(16)!=".png" ||
                       name.find_first_not_of("0123456789abcdef")!=16 || !i->is_regular_file(ec)) continue;
                    auto size=i->file_size(ec);
                    auto time=i->last_write_time(ec);
                    if(!ec) { old.emplace_back(time,i->path()); bytes+=size; }
                }
                std::sort(old.begin(),old.end());
                for(auto& item:old){
                    if(bytes<3*1024*1024 || item.second==file) break;
                    auto size=fs::file_size(item.second,ec);
                    if(!ec && fs::remove(item.second,ec)){
                        bytes-=std::min(size,bytes);
                        fs::remove(item.second.replace_extension(".sec"),ec);
                    }
                }
            }
        }
    }
    return result;
}
}
Texture upload(const Bitmap& b,Texture reuse) {
    if(!b) return {};
    auto device=eui::image::gpuDevice();
    if(device.api!=eui::GpuApi::OpenGL) return {};
    bool update = reuse && reuse->descriptor().width==b.width && reuse->descriptor().height==b.height;
    std::shared_ptr<Owner> owner;
    if(!update) {
        owner=std::make_shared<Owner>();
        glGenTextures(1,&owner->id);
    }
    GLint old=0, row=0, pbo=0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D,&old);
    glGetIntegerv(GL_UNPACK_ROW_LENGTH,&row);
    glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING,&pbo);
    if(pbo) glBindBuffer(GL_PIXEL_UNPACK_BUFFER,0);
    if(row) glPixelStorei(GL_UNPACK_ROW_LENGTH,0);
    glBindTexture(GL_TEXTURE_2D,update?reuse->descriptor().texture:owner->id);
    if(update){
        glTexSubImage2D(GL_TEXTURE_2D,0,0,0,b.width,b.height,GL_RGBA,GL_UNSIGNED_BYTE,b.rgba.data());
    } else {
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
        glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,b.width,b.height,0,GL_RGBA,GL_UNSIGNED_BYTE,b.rgba.data());
    }
    glBindTexture(GL_TEXTURE_2D,old);
    if(pbo) glBindBuffer(GL_PIXEL_UNPACK_BUFFER,pbo);
    if(row) glPixelStorei(GL_UNPACK_ROW_LENGTH,row);
    if(update) return reuse;
    eui::GpuImageDescriptor d;
    d.device=device; d.width=b.width; d.height=b.height; d.texture=owner->id;
    return eui::image::importGpuImage(d,owner);
}
Bitmap readTexture(const Texture& texture){
    if(!texture) return {};
    const auto& d=texture->descriptor();
    const auto device=eui::image::gpuDevice();
    if(device.api!=eui::GpuApi::OpenGL || device.identity!=d.device.identity) return {};
    Bitmap b{d.width,d.height,std::vector<unsigned char>(std::size_t(d.width)*d.height*4)};
    // EUI validates level zero and its dimensions on import. Read in upload
    // order, independent of the viewport and the renderer's pixel pack state.
    while(glGetError()!=GL_NO_ERROR) {}
    GLint old=0,pbo=0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D,&old);
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING,&pbo);
    struct Setting { GLenum name; GLint value, saved; };
    Setting pack[]={{GL_PACK_ALIGNMENT,4},{GL_PACK_ROW_LENGTH,0},
                    {GL_PACK_SKIP_ROWS,0},{GL_PACK_SKIP_PIXELS,0}};
    for(auto& s:pack){
        glGetIntegerv(s.name,&s.saved);
        glPixelStorei(s.name,s.value);
    }
    if(pbo) glBindBuffer(GL_PIXEL_PACK_BUFFER,0);
    glBindTexture(GL_TEXTURE_2D,d.texture);
    glGetTexImage(GL_TEXTURE_2D,0,GL_RGBA,GL_UNSIGNED_BYTE,b.rgba.data());
    glBindTexture(GL_TEXTURE_2D,old);
    if(pbo) glBindBuffer(GL_PIXEL_PACK_BUFFER,pbo);
    for(auto& s:pack) glPixelStorei(s.name,s.saved);
    if(glGetError()!=GL_NO_ERROR) return {};
    return b;
}
Images::Images(const std::string& profile,bool silent):silentDevice(silent),dir(fs::u8path(profile)/"thumbs-v2"){
    const unsigned count=std::clamp(std::thread::hardware_concurrency()/2,2u,4u);
    for(unsigned n=0;n<count;n++) workers.emplace_back(&Images::run,this,n==0,false);
}
Images::~Images(){
    { std::lock_guard guard(mutex); stop=true; cancel=cancelPoster=true; }
    signal.notify_all();
    for(auto& worker:workers) worker.join();
}
void Images::show(std::string path,bool reload){
    if(path==current.path && !reload) return;
    sampler.clear();
    current={}; current.path=path;
    if(isVideo(path)){
        video.open(path,silentDevice);
        fileInfo(path,current.bytes,current.modified,current.created);
        path.clear();
    }else video.close();
    std::lock_guard guard(mutex);
    cancel=true;
    decoded.reset();
    requested=std::move(path);
    pending.clear(); posters.clear();
    if(!requested.empty()) signal.notify_all();
}
void Images::run(bool foreground,bool posterWorker){
    auto& queue=posterWorker?posters:pending;
    // MSVC runs thread_local destructors during DLL_THREAD_DETACH. Release
    // WIC and uninitialize COM here, before Windows starts detaching DLLs.
    Decoder decoder;
    for(;;){
        Job j{};
        {
            std::unique_lock guard(mutex);
            // Leave one worker available for a sudden jump or opening a photo
            // while the others are filtering large originals in the background.
            signal.wait(guard,[&]{return stop || (!posterWorker && !loading && !requested.empty()) ||
                (!queue.empty() && ready.size()<12 &&
                (!foreground || queue.front().priority==Visible));});
            if(stop) return;
            if(!posterWorker && !loading && !requested.empty()){
                j.path.swap(requested);
                loading=true;
                cancel=false;
            } else {
                j=std::move(queue.front()); queue.pop_front();
                if(posterWorker){posterKey=j.key;cancelPoster=false;}
                if(!activeTiles.insert(j.key).second) continue;
            }
        }
        if(!j.edge){
            Picture p;
            p.path=std::move(j.path);
            try {
                p.exif=readExif(p.path);
                if(!cancel) fileInfo(p.path,p.bytes,p.modified,p.created);
                for(int edge:{8192,4096}){
                    if(cancel) break;
                    p.bitmap=decoder.decode(p.path,edge,&p.info,true,p.exif.orientation,
                                            [this]{return cancel.load();});
                    if(p.bitmap) break;
                }
            } catch(...) { p.bitmap={}; }
            std::lock_guard guard(mutex);
            loading=false;
            if(cancel) continue;
            decoded=std::move(p);
        } else {
            bool preview=false;
            Bitmap tile;
            int seconds=0;
            try { tile=readThumbnail(decoder,dir,j.key,j.path,j.edge,j.priority==Refine?nullptr:&preview,
                                     seconds,posterWorker?&cancelPoster:nullptr); }
            catch(...) {}
            std::lock_guard guard(mutex);
            if(stop) return;
            if(posterWorker) posterKey=0;
            if(posterWorker && cancelPoster) activeTiles.erase(j.key);
            else ready.push_back({j.key,preview,std::move(tile),seconds});
        }
        app::requestUpdate();
    }
}
void Images::retryFailed(){
    for(auto it=cache.begin();it!=cache.end();){
        if(!it->second.texture) {memory-=it->second.bytes;it=cache.erase(it);}
        else ++it;
    }
}
void Images::poll(){
    ++frame;
    if(video.active()){
        video.poll();
        current.loaded=!video.waiting();
        current.info.width=video.info.width;
        current.info.height=video.info.height;
        if(video.info.angle%180) std::swap(current.info.width,current.info.height);
    }
    std::optional<Picture> pic;
    std::deque<Result> done;
    {
        std::lock_guard guard(mutex);
        pic.swap(decoded);
        done.swap(ready);
        for(const auto& r:done) activeTiles.erase(r.key);
    }
    if(!done.empty()) signal.notify_all();
    if(pic){
        pic->loaded=true;
        pic->texture=upload(pic->bitmap);
        if(pic->info.extraFrames.empty()) pic->bitmap={};
        current=std::move(*pic);
    }
    for(const auto& r:done){
        auto& entry=cache[r.key];
        auto texture=upload(r.bitmap);
        if(!texture && entry.texture){
            entry.preview=false;
            continue;
        }
        memory-=entry.bytes;
        entry={std::move(texture),frame,r.bitmap.rgba.size(),r.preview,r.seconds};
        memory+=entry.bytes;
    }
}
const Texture* Images::thumbnail(const Photo& p,int edge,int* seconds){
    auto chosen=tileSize(edge);
    edge=*chosen;
    const auto source=sourceKey(p);
    const auto key=keyFor(source,edge);
    auto i=cache.find(key);
    if(i!=cache.end()){
        i->second.used=frame;
        if(i->second.preview) next[Refine].push_back({p.path,key,edge,Refine});
        if(seconds) *seconds=i->second.seconds;
        return &i->second.texture;
    }
    next[Visible].push_back({p.path,key,edge});
    // Keep the old tile visible during a zoom gesture until its replacement
    // arrives. Do not reuse a texture if the source timestamp or size changed.
    for(int nearby : {1,-1,2,-2}) {
        int index=int(chosen-std::begin(edges))+nearby;
        if(index<0 || index>=int(std::size(edges))) continue;
        auto old=cache.find(keyFor(source,edges[index]));
        if(old!=cache.end() && old->second.texture) {
            old->second.used=frame;
            if(seconds) *seconds=old->second.seconds;
            return &old->second.texture;
        }
    }
    return nullptr;
}

void Images::prefetch(const std::vector<Photo>& photos,int first,int end,int edge,int columns){
    edge=*tileSize(edge);
    // Warm up to two rows on either side. Keep the extra texture footprint
    // bounded even at high DPI, and leave refinement until a tile is visible.
    const int count=std::min({2*columns,24,16*1024*1024/(edge*edge*4)});
    for(int n=0;n<count;++n){
        for(int i:{end+n,first-1-n}){
            if(i<0 || i>=int(photos.size())) continue;
            const auto key=keyFor(sourceKey(photos[i]),edge);
            auto it=cache.find(key);
            if(it!=cache.end()) it->second.used=frame;
            else next[Nearby].push_back({photos[i].path,key,edge,Nearby});
        }
    }
}

void Images::finishFrame(){
    if(memory>96*1024*1024 || cache.size()>2600){
        // Make room in batches without flushing every recently visited row
        // when the user reverses direction near the cache limit.
        std::vector<decltype(cache.begin())> old;
        for(auto it=cache.begin();it!=cache.end();++it)
            if(it->second.used+1<frame) old.push_back(it);
        std::sort(old.begin(),old.end(),[](auto a,auto b){return a->second.used<b->second.used;});
        for(auto it:old){
            if(memory<=80*1024*1024 && cache.size()<=2200) break;
            memory-=it->second.bytes;
            cache.erase(it);
        }
    }
    std::lock_guard guard(mutex);
    pending.clear(); posters.clear();
    bool needed=false;
    for(auto& batch:next){
        for(auto& j:batch){
            if(posterKey==j.key) needed=true;
            if(!activeTiles.count(j.key))
                (isVideo(j.path)?posters:pending).push_back(std::move(j));
        }
        batch.clear();
    }
    if(posterKey && !needed) cancelPoster=true;
    if(!posters.empty() && !startedPosters){
        workers.emplace_back(&Images::run,this,false,true);
        startedPosters=true;
    }
    if(!pending.empty() || !posters.empty()) signal.notify_all();
}
bool Images::busy(){
    std::lock_guard guard(mutex);
    return loading || video.waiting() || !requested.empty() || decoded || !pending.empty() || !posters.empty() || !activeTiles.empty();
}
} // namespace sprig
