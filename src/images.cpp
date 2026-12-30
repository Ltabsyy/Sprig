// SPDX-License-Identifier: MIT
#include "images.hpp"
#include "platform.hpp"
#include "eui/app.h"
#include <glad/glad.h>
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <cstdio>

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
std::string keyFor(const Photo& p,int edge) {
    // Stable across runs, keyed by both file identity and thumbnail resolution.
    auto n = p.pathKey();
    // Filter revision makes pre-Lanczos thumbnails age out under the usual cap.
    for (auto v : {std::uint64_t(p.modified), p.bytes, std::uint64_t(edge), std::uint64_t(3)})
        n=(n^v)*1099511628211ull;
    char s[24];
    std::snprintf(s,sizeof s,"%016llx",static_cast<unsigned long long>(n));
    return s;
}
Bitmap readThumbnail(Decoder& decoder,const fs::path& dir,const std::string& key,const std::string& path,int edge,bool* preview) {
    std::error_code ec;
    auto shard=dir/key.substr(0,2);
    auto file=shard/(key+".png");
    if(fs::is_regular_file(file,ec)){
        Bitmap cached=decoder.decode(file.u8string(),edge);
        if(cached && cached.width==cached.height) return cached;
    }
    Bitmap result=decoder.thumbnail(path,edge,preview);
    if(preview && *preview) return result; // Never persist a reduced decode.
    if(result && !dir.empty()){
        fs::create_directories(shard,ec);
        if(!ec && savePngCopy(result,file.u8string())){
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
                    if(!ec && fs::remove(item.second,ec)) bytes-=std::min(size,bytes);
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
Images::Images(const std::string& profile):dir((fs::u8path(profile)/"thumbs-v2").u8string()){
    const unsigned count=std::clamp(std::thread::hardware_concurrency()/2,2u,4u);
    for(unsigned n=0;n<count;n++) workers.emplace_back([this,n]{run(n==0);});
}
Images::~Images(){
    { std::lock_guard guard(mutex); stop=true; ++serial; }
    signal.notify_all();
    for(auto& worker:workers) worker.join();
}
void Images::show(std::string path,bool reload){
    if(path==current.path && !reload) return;
    sampler.clear();
    current={}; current.path=path;
    std::lock_guard guard(mutex);
    const auto request=++serial;
    pending.clear();
    if(!path.empty()) {
        pending.push_front({path,"!"+std::to_string(request),0,request});
        signal.notify_one();
    }
}
void Images::run(bool foreground){
    // MSVC runs thread_local destructors during DLL_THREAD_DETACH. Release
    // WIC and uninitialize COM here, before Windows starts detaching DLLs.
    Decoder decoder;
    for(;;){
        Job j;
        {
            std::unique_lock guard(mutex);
            // Leave one worker available for a sudden jump or opening a photo
            // while the others are filtering large originals in the background.
            signal.wait(guard,[&]{return stop||(!pending.empty() && ready.size()<12 &&
                (!foreground || pending.front().priority==Visible));});
            if(stop) return;
            j=std::move(pending.front()); pending.pop_front();
            active.insert(j.key);
        }
        Picture p;
        p.path=j.path;
        bool preview=false;
        try {
            if(j.edge) p.bitmap=readThumbnail(decoder,fs::u8path(dir),j.key,j.path,j.edge,
                                              j.priority==Refine?nullptr:&preview);
            else {
                p.exif=readExif(j.path);
                fileInfo(p.path,p.bytes,p.modified,p.created);
                const auto cancelled=[this,request=j.serial]{return serial.load(std::memory_order_relaxed)!=request;};
                DecodeInfo info;
                if(auto quick=decoder.quickView(j.path,info); quick && !cancelled()){
                    // Copy only the metadata. The normal decode keeps the same
                    // request id and runs on this worker while the preview is shown.
                    Picture first=p;
                    first.info=std::move(info);
                    first.bitmap=std::move(quick);
                    {
                        std::lock_guard guard(mutex);
                        if(stop) return;
                        ready.push_front({j,std::move(first),true});
                    }
                    app::requestUpdate();
                }
                if(!cancelled()) p.bitmap=decoder.decode(j.path,8192,&p.info,true,cancelled);
                if(!p.bitmap && !cancelled()) p.bitmap=decoder.decode(j.path,4096,&p.info,true,cancelled);
            }
        } catch(...) { p.bitmap={}; }
        p.loaded=true;
        {
            std::lock_guard guard(mutex);
            if(stop) return;
            if(!j.edge && j.serial!=serial){
                active.erase(j.key);
                continue;
            }
            ready.push_back({std::move(j),std::move(p),preview});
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
    std::deque<Result> done;
    {
        std::lock_guard guard(mutex);
        done.swap(ready);
        for(auto& r:done) if(r.job.edge || !r.preview) active.erase(r.job.key);
    }
    if(!done.empty()) signal.notify_all();
    for(auto& r:done){
        auto& pic=r.image;
        if(!r.job.edge){
            if(r.job.serial!=serial) continue;
            pic.texture=upload(pic.bitmap);
            if(!pic.texture && current.texture) current.loaded=true;
            else current=std::move(pic);
        } else {
            auto& entry=cache[r.job.key];
            auto texture=upload(pic.bitmap);
            if(!texture && entry.texture){
                entry.preview=false;
                continue;
            }
            memory-=entry.bytes;
            entry={std::move(texture),frame,pic.bitmap.rgba.size(),r.preview};
            memory+=entry.bytes;
        }
    }
}
const Texture* Images::thumbnail(const Photo& p,int edge){
    auto chosen=tileSize(edge);
    edge=*chosen;
    std::string key=keyFor(p,edge);
    auto i=cache.find(key);
    if(i!=cache.end()){
        i->second.used=frame;
        if(i->second.preview) next[Refine].push_back({p.path,key,edge,0,Refine});
        return &i->second.texture;
    }
    next[Visible].push_back({p.path,key,edge,0});
    // Keep the old tile visible during a zoom gesture until its replacement
    // arrives. Do not reuse a texture if the source timestamp or size changed.
    for(int nearby : {1,-1,2,-2}) {
        int index=int(chosen-std::begin(edges))+nearby;
        if(index<0 || index>=int(std::size(edges))) continue;
        auto old=cache.find(keyFor(p,edges[index]));
        if(old!=cache.end() && old->second.texture) {
            old->second.used=frame;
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
            auto key=keyFor(photos[i],edge);
            auto it=cache.find(key);
            if(it!=cache.end()) it->second.used=frame;
            else next[Nearby].push_back({photos[i].path,std::move(key),edge,0,Nearby});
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
    while(!pending.empty() && pending.back().edge) pending.pop_back();
    for(auto& batch:next){
        for(auto& j:batch)
            if(!active.count(j.key)) pending.push_back(std::move(j));
        batch.clear();
    }
    if(!pending.empty()) signal.notify_all();
}
bool Images::busy(){
    std::lock_guard guard(mutex);
    return !pending.empty() || !active.empty();
}
} // namespace sprig
