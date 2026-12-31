// SPDX-License-Identifier: MIT
#include "video.hpp"
#include "formats.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <thread>

using namespace sprig;
namespace fs=std::filesystem;
using namespace std::chrono_literals;
void require(bool ok,const char* error){if(!ok) throw std::runtime_error(error);}
void inspect(const fs::path& file){
    auto name=file.filename().u8string();
    std::cout<<name<<" "<<std::flush;
    bool negative=name=="broken.mp4" || name=="av1.mkv";
    std::atomic_bool stop{false};
    VideoInfo info;
    int frames=0,samples=0,seconds=0;
    double last=-1,signal=0,first=-1;
    VideoSink sink;
    sink.open=[&](const VideoInfo& value){info=value;return true;};
    sink.frame=[&](eui::ImageFrame f,double pts){
        require(f.pixels && f.plane1 && f.width>0 && f.height>0 && f.width<=1920,"frame layout");
        require(pts>=last,"timestamps");
        if(!frames) first=pts;
        last=pts;
        ++frames;
    };
    sink.sound=[&](const float* data,int n,double){
        samples+=n;
        for(int i=0;i<n;++i) signal+=std::abs(data[2*i]);
    };
    try{
        decodeVideo(file.u8string(),0,stop,sink);
    }catch(const std::runtime_error& e){
        if(!negative) throw;
        std::cout<<"rejected "<<e.what()<<"\n";return;
    }
    require(!negative,"unsupported stream accepted");
    const int expected=name=="hd.mp4"?150:name=="main10.mp4" || name=="竖屏.mov" || name=="uhd.mp4"?90:
                       name=="vfr.mkv"?45:60;
    std::cout<<info.codec<<" "<<info.audio<<" frames="<<frames<<" pcm="<<samples<<" duration="<<info.duration<<std::flush;
    require(frames==expected && first<.1,"incomplete video");
    if(name=="muted.mp4") require(samples==0 && info.audio.empty(),"mute");
    else require(!info.silent && samples>0 && signal>1,"missing audio");
    if(name=="竖屏.mov") require(info.angle==90,"rotation");
    if(name=="pq.mp4") require(info.hdr,"HDR");
    auto cover=videoPoster(file.u8string(),112,seconds,stop);
    require(cover && cover.width==112 && cover.height==112 && seconds>=2,"cover");
    frames=0;
    last=first=-1;
    decodeVideo(file.u8string(),.74,stop,sink);
    std::cout<<" seek="<<first<<"\n";
    require(frames>0 && first>.63 && first<.84,"inaccurate seek");
    frames=0;
    last=first=-1;
    const double end=info.duration-(info.fps>0?1/info.fps:.05);
    decodeVideo(file.u8string(),end,stop,sink);
    require(frames>0 && std::abs(first-end)<.2,"end seek");
    stop=true;
    frames=0;
    decodeVideo(file.u8string(),0,stop,sink);
    require(frames==0,"cancel");
}
int main(int argc,char** argv){
    try{
        require(argc==2,"media path");
        require(isVideo("a.Mp4") && isVideo("b.WebM") && !isVideo("movie.mp4.jpg"),"extensions");
        require(videoTime(3723)=="1:02:03" && videoTime(7)=="0:07","clock");
        auto media=fs::u8path(argv[1]);
        int failures=0,total=0;
        for(auto& it:fs::directory_iterator(media)){
            if(!isVideo(it.path().u8string())) continue;
            ++total;
            try{inspect(it.path());}
            catch(const std::exception& e){std::cerr<<" error "<<e.what()<<"\n";++failures;}
        }
        require(total>=4 && !failures,"media checks failed");
        VideoPlayer p;
        auto play=[&](const char* name){p.open((media/name).u8string(),true);};
        auto wait=[&](auto ok){
            auto start=std::chrono::steady_clock::now();
            do{
                p.poll();
                if(!p.error.empty()) throw std::runtime_error(p.error);
                require(std::chrono::steady_clock::now()-start<6s,"timeout");
                std::this_thread::sleep_for(5ms);
            }while(!ok());
        };
        play("vp8.webm");
        wait([&]{return p.ready && p.position>.12;});
        require(!p.info.silent && p.stream->hasPendingFrame(),"null audio or image stream");
        p.toggle();
        auto pos=p.position;
        std::this_thread::sleep_for(100ms);
        p.poll();
        require(p.position==pos && !p.playing(),"pause");
        for(int i=0;i<16;++i) p.seek(i*.1);
        wait([&]{return p.ready;});
        require(p.paused && p.position==1.5,"paused seek");
        p.toggle();
        wait([&]{return p.ended;});
        p.toggle();
        wait([&]{return p.position>.05;});
        require(p.position<1,"restart");
        play("muted.mp4");
        wait([&]{return p.position>.08;});
        p.seek(100);
        wait([&]{return p.ended;});
        for(int i=0;i<32;++i) play(i%2?"vp8.webm":"muted.mp4");
        p.close();
        require(!p.active() && !p.stream,"close");
        return 0;
    } catch(const std::exception& e){std::cerr<<e.what()<<"\n"; return 1;}
}
